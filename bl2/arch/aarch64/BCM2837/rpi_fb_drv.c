#include "io.h"
#include "sys.h"
#include <devices.h>
#include <fb.h>
#include <stdint.h>
#include <string.h>
#include <malloc.h>

#define FBIOSETBACKLIGHT        0x4688 /* set back light level */
#define FBIODISPON              0x4689 /* display on */
#define FBIODISPOFF             0x468a


// ============================================================================
// 1. RASPBERRY PI 3 MAILBOX DEFINITIONER (AArch64)
// ============================================================================
#define MMIO_BASE       (VA_START + 0x3F000000UL)
#define MBOX_BASE	(MMIO_BASE + 0xB880UL)
#define MBOX_READ           ((volatile uint32_t*)(MBOX_BASE + 0x00))
#define MBOX_STATUS         ((volatile uint32_t*)(MBOX_BASE + 0x18))
#define MBOX_WRITE          ((volatile uint32_t*)(MBOX_BASE + 0x20))

#define MBOX_FULL           0x80000000
#define MBOX_EMPTY          0x40000000
#define MBOX_CH_PROP        8

#define MBOX_TAG_SETPHYWH   0x00048003
#define MBOX_TAG_SETVIRTWH  0x00048004
#define MBOX_TAG_SETVIRTOFF 0x00048009
#define MBOX_TAG_SETDEPTH   0x00048005
#define MBOX_TAG_SETPXLORDR 0x00048006
#define MBOX_TAG_GETFB      0x00040001
#define MBOX_TAG_GETPITCH   0x00040008
#define MBOX_TAG_LAST       0x00000000

#define MBOX_REQUEST        0x00000000
#define MBOX_RESPONSE       0x80000000

// Buffert för Mailbox (16-byte aligned)
static volatile uint32_t __attribute__((aligned(16))) mbox[36];

struct rpi_cfb_info {
    struct fb_info fb;
    int currcon;
};

static struct rpi_cfb_info *rpifb_info;


static inline void mbox_cache_sync(void) {
    uintptr_t start = (uintptr_t)&mbox & ~63UL;
    uintptr_t end   = ((uintptr_t)&mbox + sizeof(mbox) + 63UL) & ~63UL;
    for (uintptr_t addr = start; addr < end; addr += 64) {
        asm volatile("dc civac, %0" :: "r"(addr) : "memory");
    }
    asm volatile("dsb sy" ::: "memory");
}

// ============================================================================
// 2. MAILBOX KOMMUNIKATION
// ============================================================================

static int mbox_call(uint8_t channel) {
	// Översätt fysisk adress till GPU Bus-adress (uncached alias 0xC0000000)
	uint32_t phys = (uint32_t)KV2P(&mbox[0]);
	uint32_t msg = ((phys & ~0xF) | 0xC0000000) | (channel & 0xF);

	mbox_cache_sync();

	while (*MBOX_STATUS & MBOX_FULL) {
		asm volatile("nop");
	}

	*MBOX_WRITE = msg;

	while (1) {
		while (*MBOX_STATUS & MBOX_EMPTY) {
			asm volatile("nop");
		}
		uint32_t resp = *MBOX_READ;
		if (resp == msg) {
			mbox_cache_sync();
			return (mbox[1] == MBOX_RESPONSE);
		}
	}
	return 0;
}

// ============================================================================
// 3. FB_OPS (BEHÅLLER DITT USER-API)
// ============================================================================
static int rpifb_setcolreg(unsigned int regno, unsigned int red,
                           unsigned int green, unsigned int blue,
                           unsigned int transp, struct fb_info *info) {
	if (regno >= 16) return 1;

	// 32-bit ARGB pseudo_palette för konsol/text-rendering (cfb_imageblit)
	if (info->var.bits_per_pixel == 32) {
		((uint32_t *)info->pseudo_palette)[regno] =
			(0xFF << 24) | ((blue & 0xFF) << 16) | ((green & 0xFF) << 8) | (red & 0xFF);
	}
	return 0;
}

static int rpifb_check_var(struct fb_var_screeninfo *var, struct fb_info *info) {
	return 0;
}

static int rpifb_set_par(struct fb_info *info) {
	return 0;
}

static int rpifb_blank(int blank_mode, struct fb_info *info) {
	// Kan utökas med MBOX_TAG_BLANK_SCREEN (0x00040002) vid behov
	return 0;
}

// Stöd för dubbelbuffring / panning via Mailbox!
static int rpifb_pan_display(struct fb_var_screeninfo *var, struct fb_info *info) {
	mbox[0] = 8 * 4;
	mbox[1] = MBOX_REQUEST;
	mbox[2] = MBOX_TAG_SETVIRTOFF;
	mbox[3] = 8;
	mbox[4] = 8;
	mbox[5] = var->xoffset;
	mbox[6] = var->yoffset;
	mbox[7] = MBOX_TAG_LAST;

	return mbox_call(MBOX_CH_PROP) ? 0 : -EINVAL;
}

static int rpifb_ioctl(struct fb_info *info, unsigned int cmd, unsigned long arg) {
	// Behåll kompatibilitet med dina gamla ioctl-anrop om user-space kallar på dem
	switch (cmd) {
		case FBIODISPON:
		case FBIODISPOFF:
		case FBIOSETBACKLIGHT:
			return 0;
		default:
			sys_printf("rpifb: ioctl(%x) not supported\n", cmd);
			return 0;
	}
}

static struct fb_ops rpifb_ops = {
	.fb_setcolreg   = rpifb_setcolreg,
	.fb_check_var   = rpifb_check_var,
	.fb_set_par     = rpifb_set_par,
	.fb_blank       = rpifb_blank,
	.fb_pan_display = rpifb_pan_display,
	.fb_fillrect    = cfb_fillrect,     // Ditt befintliga mjukvaru-API fungerar rakt av!
	.fb_copyarea    = cfb_copyarea,
	.fb_imageblit   = cfb_imageblit,
	.fb_ioctl       = rpifb_ioctl,
};

// ============================================================================
// 4. INITIERING AV FRAMEBUFFER VIA VIDEOCORE
// ============================================================================
static int rpi_fb_hw_init(struct rpi_cfb_info *cfb, uint32_t width, uint32_t height, uint32_t depth) {
	mbox[0] = 35 * 4;
	mbox[1] = MBOX_REQUEST;

	mbox[2] = MBOX_TAG_SETPHYWH;
	mbox[3] = 8;
	mbox[4] = 8;
	mbox[5] = width;
	mbox[6] = height;

	mbox[7] = MBOX_TAG_SETVIRTWH;
	mbox[8] = 8;
	mbox[9] = 8;
	mbox[10] = width;
	mbox[11] = height; // Sätt till height * 2 om du vill ha dubbelbuffring för pan_display

	mbox[12] = MBOX_TAG_SETVIRTOFF;
	mbox[13] = 8;
	mbox[14] = 8;
	mbox[15] = 0;
	mbox[16] = 0;

	mbox[17] = MBOX_TAG_SETDEPTH;
	mbox[18] = 4;
	mbox[19] = 4;
	mbox[20] = depth;

	mbox[21] = MBOX_TAG_SETPXLORDR;
	mbox[22] = 4;
	mbox[23] = 4;
	mbox[24] = 1; // 1 = RGB

	mbox[25] = MBOX_TAG_GETFB;
	mbox[26] = 8;
	mbox[27] = 8;
	mbox[28] = 4096; // Alignment
	mbox[29] = 0;    // Size returneras här

	mbox[30] = MBOX_TAG_GETPITCH;
	mbox[31] = 4;
	mbox[32] = 4;
	mbox[33] = 0;    // Pitch returneras här

	mbox[34] = MBOX_TAG_LAST;

	if (!mbox_call(MBOX_CH_PROP) || mbox[28] == 0) {
		sys_printf("rpifb: Mailbox GPU init failed!\n");
		return -1;
	}

	// Maskera bort GPU bus-bitar (0xC0000000) för att få fysisk ARM-adress
	uint32_t phys_fb_addr = mbox[28] & 0x3FFFFFFF;
	uint32_t fb_size      = mbox[29];
	uint32_t pitch        = mbox[33];

	// Fyll i fb_fix_screeninfo (ersätter fb_map_smem i din gamla kod)
	strcpy(cfb->fb.fix.id, "rpi-fb");
	cfb->fb.fix.type        = FB_TYPE_PACKED_PIXELS;
	cfb->fb.fix.visual      = FB_VISUAL_TRUECOLOR;
	cfb->fb.fix.xpanstep    = 1;
	cfb->fb.fix.ypanstep    = 1;
	cfb->fb.fix.accel       = FB_ACCEL_NONE;
	cfb->fb.fix.smem_start  = phys_fb_addr;
	cfb->fb.fix.smem_len    = fb_size;
	cfb->fb.fix.line_length = pitch;

	// Mappa fysisk adress till kärnans virtuella minne (eller direkt om 1:1 mappat)
	cfb->fb.screen_base = (unsigned char *)P2KV(phys_fb_addr);

	// Fyll i fb_var_screeninfo (ersätter jzfb_set_var)
	cfb->fb.var.xres           = mbox[5];
	cfb->fb.var.yres           = mbox[6];
	cfb->fb.var.xres_virtual   = mbox[10];
	cfb->fb.var.yres_virtual   = mbox[11];
	cfb->fb.var.bits_per_pixel = mbox[20];
	cfb->fb.var.vmode          = FB_VMODE_NONINTERLACED;
	cfb->fb.var.activate       = FB_ACTIVATE_NOW;

	// 32-bit ARGB bit-offsets (matchar din gamla 32-bitars konfiguration)
	cfb->fb.var.red.offset     = 0; cfb->fb.var.red.length    = 8;
	cfb->fb.var.green.offset   = 8;  cfb->fb.var.green.length  = 8;
	cfb->fb.var.blue.offset    = 16;  cfb->fb.var.blue.length   = 8;
	cfb->fb.var.transp.offset  = 24; cfb->fb.var.transp.length = 8;

	return 0;
}

// ============================================================================
// 5. TSOS DRIVRUTINS-GRÄNSSNITT
// ============================================================================
static struct device_handle *rpi_lcd_open(void *instance, DRV_CBH cb_h, void *dum) { return 0; }
static int rpi_lcd_close(struct device_handle *dh) { return 0; }
static int rpi_lcd_control(struct device_handle *dh, int cmd, void *arg1, int arg2) { return 0; }
static int rpi_lcd_init(void *inst) { return 0; }

static int rpi_lcd_start(void *inst) {
	struct rpi_cfb_info *cfb;
	int rc;

	cfb = get_page();
	if (!cfb) return -ENOMEM;

	rpifb_info = cfb;
	memset(cfb, 0, sizeof(struct rpi_cfb_info));

	cfb->currcon = -1;
	cfb->fb.fbops = &rpifb_ops;
	cfb->fb.flags = FBINFO_FLAG_DEFAULT;
	cfb->fb.pseudo_palette = (void *)(cfb + 1);

	fb_alloc_cmap(&cfb->fb.cmap, 256, 0);

	// Begär t.ex. 800x480 eller 1024x768 i 32-bitars färg
	// Tips: Om du sätter 0x0 i width/height väljer GPU:n skärmens nativa upplösning!
//	rc = rpi_fb_hw_init(cfb, 800, 480, 32);
	rc = rpi_fb_hw_init(cfb, 480, 272, 32);
	if (rc < 0) {
		free(cfb);
		return rc;
	}

#if 0
// Test
uint32_t *pixel_ptr = (uint32_t *)cfb->fb.screen_base;
for (uint32_t y = 0; y < 100; y++) {
    for (uint32_t x = 0; x < 100; x++) {
        // Använd line_length / 4 för att stega rader med korrekt pitch
        pixel_ptr[y * (cfb->fb.fix.line_length / 4) + x] = 0xFFFF0000; // Röd kvadrat
    }
}
// Done
#endif


	fb_set_cmap(&cfb->fb.cmap, &cfb->fb);

	// Registrera mot ditt befintliga user-API!
	rc = register_framebuffer(&cfb->fb);
	if (rc < 0) {
		sys_printf("rpi_lcd_start: register_framebuffer err %d\n", rc);
		free(cfb);
		return rc;
	}

	sys_printf("fb%d: %s (%dx%d, pitch %d) at 0x%lx\n",
               cfb->fb.node, cfb->fb.fix.id,
               cfb->fb.var.xres, cfb->fb.var.yres,
               cfb->fb.fix.line_length, (unsigned long)cfb->fb.screen_base);

	return 0;
}

static struct driver_ops rpi_lcd_drv_ops = {
	rpi_lcd_open,
	rpi_lcd_close,
	rpi_lcd_control,
	rpi_lcd_init,
	rpi_lcd_start,
};

static struct driver rpi_lcd_drv = {
	"rpi_lcd",
	0,
	&rpi_lcd_drv_ops,
};

void init_rpi_lcd_drv(void) {
	driver_publish(&rpi_lcd_drv);
}

INIT_FUNC(init_rpi_lcd_drv);

