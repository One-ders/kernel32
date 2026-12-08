#include "sys.h"
#include "devices.h"
#include "gpio.h"
#include "mbox.h"
#include "emmc_dev.h"

#include <wifi_ioctl.h>

// GPIO pins used for Arasan SDHCI / BCM43438 WiFi (ALT3)
#define GPIO_CLK   34
#define GPIO_CMD   35
#define GPIO_DAT0  36
#define GPIO_DAT1  37
#define GPIO_DAT2  38
#define GPIO_DAT3  39

/* Arasan SDHCI STATUS (0x24) */
#define SR_CMD_INHIBIT          (1 << 0)
#define SR_DAT_INHIBIT          (1 << 1)

/* Arasan SDHCI CONTROL0 (0x28) */
#define C0_HCTL_DWIDTH          (1 << 1)
#define C0_HCTL_HS_EN           (1 << 2)

/* Arasan SDHCI CONTROL1 (0x2C) */
#define C1_CLK_INTLEN           (1 << 0)
#define C1_CLK_STABLE           (1 << 1)
#define C1_CLK_EN               (1 << 2)
#define C1_CLK_GENSEL           (1 << 5)
#define C1_DATA_TOUNIT_MAX      (0xE << 16)
#define C1_SRST_HC              (1 << 24)
#define C1_SRST_CMD             (1 << 25)
#define C1_SRST_DATA            (1 << 26)

/* Arasan SDHCI INTERRUPT / IRPT_MASK (0x30 / 0x34) */
#define INT_CMD_DONE            (1 << 0)
#define INT_DATA_DONE           (1 << 1)
#define INT_WRITE_RDY           (1 << 4)
#define INT_READ_RDY            (1 << 5)
#define INT_CARD_INT            (1 << 8)
#define INT_ERR                 (1 << 15)
#define INT_ALL_MASK            0x017F7137

/* Arasan SDHCI CMDTM (0x0C) */
#define CMD_RSPNS_NONE          (0 << 16)
#define CMD_RSPNS_136           (1 << 16)
#define CMD_RSPNS_48            (2 << 16)
#define CMD_RSPNS_48_BUSY       (3 << 16)
#define CMD_CRCCHK_EN           (1 << 19)
#define CMD_IXCHK_EN            (1 << 20)
#define CMD_ISDATA              (1 << 21)
#define CMD_INDEX(n)            ((n) << 24)

/* SDIO-kommandon */
#define SD_CMD0_GO_IDLE         (CMD_INDEX(0)  | CMD_RSPNS_NONE)
#define SD_CMD3_SEND_REL_ADDR   (CMD_INDEX(3)  | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN)
#define SD_CMD5_IO_SEND_OP_COND (CMD_INDEX(5)  | CMD_RSPNS_48)
#define SD_CMD7_SELECT_CARD     (CMD_INDEX(7)  | CMD_RSPNS_48_BUSY | CMD_CRCCHK_EN | CMD_IXCHK_EN)
#define SD_CMD52_IO_RW_DIRECT   (CMD_INDEX(52) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN)


/* BCM43438 SDIO CCCR & Backplane-register */
#define SDIO_CCCR_IOEx          0x02
#define SDIO_CCCR_IORx          0x03
#define SDIO_CCCR_IF            0x07
#define SBSDIO_FUNC1_SBADDRLOW  0x1000A
#define SBSDIO_FUNC1_SBADDRMID  0x1000B
#define SBSDIO_FUNC1_SBADDRHIGH 0x1000C
#define SBSDIO_SB_OFT_ADDR_MASK 0x07FFF
#define SBSDIO_SB_ACCESS_2_4B   0x08000

/* CMDTM transfer mode-bitar för Arasan SDHCI (0x0C) */
#define TM_MULTI_BLOCK          (1 << 5)
#define TM_DAT_DIR_READ         (1 << 4)
#define TM_BLKCNT_EN            (1 << 1)

#define SD_CMD53_IO_RW_EXTENDED (CMD_INDEX(53) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN | CMD_ISDATA)

/* SDIO Function Basic Registers (FBR) för Function 1 (0x100 + offset) */
#define SDIO_FBR1_BLKSIZE_LOW   0x110
#define SDIO_FBR1_BLKSIZE_HIGH  0x111
#define SDIO_F1_BLOCKSIZE       64

/* Backplane clock & chip control (Function 1) */
#define SBSDIO_FUNC1_CHIPCLKCSR     0x1000E
#define SBSDIO_ALP_AVAIL_REQ        0x08
#define SBSDIO_HT_AVAIL_REQ         0x10
#define SBSDIO_ALP_AVAIL            0x40
#define SBSDIO_HT_AVAIL             0x80

/* AI/AXI Core Wrapper-basadresser för BCM43438 */
#define BCM43438_ARM_WRAPPER        0x18103000
#define BCM43438_SRAM_WRAPPER       0x18104000
#define BCM43438_RAM_BASE           0x00000000
#define BCM43438_RAM_SIZE           0x00080000  /* 512 KB */

/* Core Wrapper-registeroffsets */
#define AI_IOCTRL                   0x408
#define AI_RESETCTRL                0x800
#define SICF_FGC                    0x0002      /* Force Gated Clocks On */
#define SICF_CLOCK_EN               0x0001
#define AIRC_RESET                  0x0001

/* IOCTL-kommandon för management-processen */
#define WIFI_IOCTL_LOAD_FW          0x5701
#define WIFI_IOCTL_LOAD_NVRAM       0x5702
#define WIFI_IOCTL_BOOT_CORE        0x5703

struct wifi_fw_blob {
	const void *data;
	unsigned int len;
};

static uint32_t cur_sb_win=0xFFFFFFFF;
static uint32_t wifi_probed=0;

static volatile struct EMMC_DEV *emmc = (volatile struct EMMC_DEV *)EMMC_DEV_BASE;

extern int wait_cycles(unsigned long int t);

// Standard driver user management
struct userdata {
	struct device_handle dh;
	int busy;
};

static struct userdata ud[16];

static struct userdata *get_userdata(void) {
	int i;
	for(i=0;i<16;i++) {
		if (!ud[i].busy) {
			ud[i].busy=1;
			return &ud[i];
		}
	}
	return 0;
}

static void put_userdata(struct userdata *uud) {
	int i;
	for(i=0;i<16;i++) {
		if (&ud[i]==uud) {
			uud->busy=0;
			return;
		}
	}
}


// support funcs
static void emmc_init_gpio() {

	/* Släpp start.elf:s ALT3-koppling på GPIO 48-53 så de inte krockar med GPIO 34-39 */
	for (int p = 48; p <= 53; p++) {
		gpio_set_function(p, GPIO_PIN_INPUT);
	}

	// clk & cmd pin 34 and 35
	gpio_set_function(GPIO_CLK, GPIO_PIN_ALT3);
	gpio_set_function(GPIO_CMD, GPIO_PIN_ALT3);

	// gpio data0 to data3 --> pin 36-39
	gpio_set_function(GPIO_DAT0, GPIO_PIN_ALT3);
	gpio_set_function(GPIO_DAT1, GPIO_PIN_ALT3);
	gpio_set_function(GPIO_DAT2, GPIO_PIN_ALT3);
	gpio_set_function(GPIO_DAT3, GPIO_PIN_ALT3);

	gpio_set_pull(GPIO_CLK, GPPUD_PULL_DISABLE);
	gpio_set_pull(GPIO_CMD, GPPUD_PULL_UP);
	gpio_set_pull(GPIO_DAT0, GPPUD_PULL_UP);
	gpio_set_pull(GPIO_DAT1, GPPUD_PULL_UP);
	gpio_set_pull(GPIO_DAT2, GPPUD_PULL_UP);
	gpio_set_pull(GPIO_DAT3, GPPUD_PULL_UP);


}

static int sdio_set_clock(unsigned int base_clk, unsigned int target_hz) {
	unsigned int div = 1;
	int timeout = 100000;

	/* Stäng av SDCLK innan delaren ändras */
	emmc->control1 &= ~C1_CLK_EN;
	sys_udelay(10);

	if (target_hz < base_clk) {
		div = base_clk / (2 * target_hz);
		if (base_clk / (2 * div) > target_hz) div++;
	}
	if (div > 0x3FF) div = 0x3FF;

	unsigned int c1 = emmc->control1;
	c1 &= ~((0xFF << 8) | (0x3 << 6) | C1_CLK_GENSEL);
	c1 |= ((div & 0xFF) << 8) | (((div >> 8) & 0x3) << 6) | C1_CLK_INTLEN;
	emmc->control1 = c1;

	while (!(emmc->control1 & C1_CLK_STABLE) && --timeout > 0) {
		sys_udelay(1);
	}
	if (timeout <= 0) {
		sys_printf("sdio: clock never stabilized!\n");
		return -1;
	}

	emmc->control1 |= C1_CLK_EN;
	sys_udelay(10);
	return 0;
}

static int sdio_send_cmd(unsigned int cmdtm, unsigned int arg, unsigned int *resp) {
	int timeout = 100000;

	while ((emmc->status & SR_CMD_INHIBIT) && --timeout > 0) {
		sys_udelay(1);
	}
	if (timeout <= 0) {
		sys_printf("sdio: CMD_INHIBIT timeout\n");
		return -1;
	}

	/* Rensa gamla interruptflaggor */
	emmc->irq = 0xFFFFFFFF;

	emmc->arg1 = arg;
	emmc->cmdtm = cmdtm;

	timeout = 100000;
	while (!(emmc->irq & (INT_CMD_DONE | INT_ERR)) && --timeout > 0) {
		sys_udelay(1);
	}

	unsigned int irq = emmc->irq;
	emmc->irq = irq;

	if (timeout <= 0 || (irq & INT_ERR)) {
		sys_printf("sdio: cmd 0x%08x failed (irq=0x%08x)\n", cmdtm, irq);
		emmc->control1 |= C1_SRST_CMD;
		while (emmc->control1 & C1_SRST_CMD);
		return -1;
	}

	if (resp) *resp = emmc->resp0;
	return 0;
}

static int sdio_cmd52_read(unsigned int fn, unsigned int addr, unsigned char *val) {
	unsigned int resp = 0;
	unsigned int arg = ((fn & 0x7) << 28) | ((addr & 0x1FFFF) << 9);
	if (sdio_send_cmd(SD_CMD52_IO_RW_DIRECT, arg, &resp) < 0) return -1;
	*val = resp & 0xFF;
	return 0;
}

static int sdio_cmd52_write(unsigned int fn, unsigned int addr, unsigned char val) {
	unsigned int resp = 0;
	unsigned int arg = (1U << 31) | ((fn & 0x7) << 28) | ((addr & 0x1FFFF) << 9) | val;
	return sdio_send_cmd(SD_CMD52_IO_RW_DIRECT, arg, &resp);
}

static int sdio_cmd53_rw(int write, unsigned int fn, unsigned int addr,
                         int incr_addr, void *buf, unsigned int len) {
	unsigned int blocks = 0;
	unsigned int blksize = 0;
	unsigned int count_arg = 0;
	int block_mode = 0;
	int timeout = 200000;

	if (len == 0 || !buf) return -1;

	/* Vänta tills både CMD och DAT-linjerna är lediga */
	while ((emmc->status & (SR_CMD_INHIBIT | SR_DAT_INHIBIT)) && --timeout > 0) {
		sys_udelay(1);
	}
	if (timeout <= 0) {
		sys_printf("sdio: CMD53 inhibit timeout\n");
		return -1;
	}

	if (len >= SDIO_F1_BLOCKSIZE && (len % SDIO_F1_BLOCKSIZE) == 0) {
		block_mode = 1;
		blksize = SDIO_F1_BLOCKSIZE;
		blocks = len / SDIO_F1_BLOCKSIZE;
		count_arg = blocks & 0x1FF;
	} else {
		if (len > 512) return -1;
		block_mode = 0;
		blksize = len;
		blocks = 1;
		count_arg = (len == 512) ? 0 : (len & 0x1FF);
	}

	/* Konfigurera BLKSIZECNT (offset 0x04): [31:16] = blocks, [15:0] = blksize */
	emmc->bsize_cnt = (blocks << 16) | (blksize & 0xFFFF);

	unsigned int arg = ((write ? 1U : 0U) << 31) |
	                   ((fn & 0x7) << 28) |
	                   ((block_mode ? 1U : 0U) << 27) |
	                   ((incr_addr ? 1U : 0U) << 26) |
	                   ((addr & 0x1FFFF) << 9) |
	                   count_arg;

	unsigned int cmdtm = SD_CMD53_IO_RW_EXTENDED;
	if (!write) cmdtm |= TM_DAT_DIR_READ;
	if (block_mode) {
		cmdtm |= TM_MULTI_BLOCK;
		if (blocks > 1) cmdtm |= TM_BLKCNT_EN;
	}

	emmc->irq = 0xFFFFFFFF;
	emmc->arg1 = arg;
	emmc->cmdtm = cmdtm;

	/* Vänta på CMD_DONE */
	timeout = 100000;
	while (!(emmc->irq & (INT_CMD_DONE | INT_ERR)) && --timeout > 0) {
		sys_udelay(1);
	}
	unsigned int irq = emmc->irq;
	emmc->irq = INT_CMD_DONE;
	if (timeout <= 0 || (irq & INT_ERR)) {
		sys_printf("sdio: CMD53 cmd err (irq=0x%08x)\n", irq);
		goto err_reset;
	}

	/* PIO-dataöverföring via 32-bitars DATA-porten (offset 0x20) */
	uint32_t *p32 = (uint32_t *)buf;
	unsigned int words_per_blk = (blksize + 3) / 4;
	unsigned int ready_bit = write ? INT_WRITE_RDY : INT_READ_RDY;

	for (unsigned int b = 0; b < blocks; b++) {
		timeout = 200000;
		while (!(emmc->irq & (ready_bit | INT_ERR)) && --timeout > 0) {
			sys_udelay(1);
		}
		irq = emmc->irq;
		emmc->irq = ready_bit;
		if (timeout <= 0 || (irq & INT_ERR)) {
			sys_printf("sdio: CMD53 data rdy err (blk=%u irq=0x%08x)\n", b, irq);
			goto err_reset;
		}

		for (unsigned int w = 0; w < words_per_blk; w++) {
			if (write) {
				emmc->data = *p32++;
			} else {
				*p32++ = emmc->data;
			}
		}
	}

	/* Vänta på DATA_DONE */
	timeout = 200000;
	while (!(emmc->irq & (INT_DATA_DONE | INT_ERR)) && --timeout > 0) {
		sys_udelay(1);
	}
	irq = emmc->irq;
	emmc->irq = irq;
	if (timeout <= 0 || (irq & INT_ERR)) {
		sys_printf("sdio: CMD53 data done err (irq=0x%08x)\n", irq);
		goto err_reset;
	}

	return 0;

err_reset:
	emmc->control1 |= (C1_SRST_CMD | C1_SRST_DATA);
	while (emmc->control1 & (C1_SRST_CMD | C1_SRST_DATA));
	return -1;
}

static int sb_set_window(uint32_t addr) {
	uint32_t win = addr & ~0x7FFFU;
	if (win == cur_sb_win) return 0;

	if (sdio_cmd52_write(1, SBSDIO_FUNC1_SBADDRLOW,  (win >> 8)  & 0xFF) < 0) return -1;
	if (sdio_cmd52_write(1, SBSDIO_FUNC1_SBADDRMID,  (win >> 16) & 0xFF) < 0) return -1;
	if (sdio_cmd52_write(1, SBSDIO_FUNC1_SBADDRHIGH, (win >> 24) & 0xFF) < 0) return -1;

	cur_sb_win = win;
	return 0;
}

static int sb_read32(uint32_t addr, uint32_t *val) {
	if (sb_set_window(addr) < 0) return -1;
	return sdio_cmd53_rw(0, 1, (addr & 0x7FFFU) | SBSDIO_SB_ACCESS_2_4B, 1, val, 4);
}

static int sb_write32(uint32_t addr, uint32_t val) {
	if (sb_set_window(addr) < 0) return -1;
	return sdio_cmd53_rw(1, 1, (addr & 0x7FFFU) | SBSDIO_SB_ACCESS_2_4B, 1, &val, 4);
}

#if 0
static int sb_write_mem(uint32_t dst_addr, const void *src, uint32_t len) {
	const uint8_t *p = (const uint8_t *)src;
	while (len > 0) {
		if (sb_set_window(dst_addr) < 0) return -1;
		uint32_t ofs = dst_addr & 0x7FFFU;
		uint32_t chunk = 0x8000U - ofs;
		if (chunk > len) chunk = len;

		if (chunk > 64 && (chunk % 64) != 0) {
			chunk = (chunk / 64) * 64;
		} else if (chunk < 64 && chunk > 512) {
			chunk = 512;
		}

		if (sdio_cmd53_rw(1, 1, ofs | SBSDIO_SB_ACCESS_2_4B, 1, (void *)p, chunk) < 0) {
			return -1;
		}
		dst_addr += chunk;
		p += chunk;
		len -= chunk;
	}
	return 0;
}

static int sb_write_mem(uint32_t dst_addr, const void *src, uint32_t len) {
	const uint8_t *p = (const uint8_t *)src;
	while (len > 0) {
		if (sb_set_window(dst_addr) < 0) return -1;
		uint32_t ofs = dst_addr & 0x7FFFU;
		uint32_t chunk = 0x8000U - ofs;
		if (chunk > 16384U) chunk = 16384U; /* Max 256 block (< 512-gränsen!) */
		if (chunk > len) chunk = len;

		if (chunk > 64 && (chunk % 64) != 0) {
			chunk = (chunk / 64) * 64;
		} else if (chunk < 64 && chunk > 512) {
			chunk = 512;
		}

		if (sdio_cmd53_rw(1, 1, ofs | SBSDIO_SB_ACCESS_2_4B, 1, (void *)p, chunk) < 0) {
			return -1;
		}
		dst_addr += chunk;
		p += chunk;
		len -= chunk;
	}
	return 0;
}
#endif

static int sb_write_mem(uint32_t dst_addr, const void *src, uint32_t len) {
	const uint8_t *p = (const uint8_t *)src;
	while (len > 0) {
		if (sb_set_window(dst_addr) < 0) return -1;
		uint32_t ofs = dst_addr & 0x7FFFU;
		uint32_t chunk = 0x8000U - ofs;
		if (chunk > len) chunk = len;
		if (chunk > 4096) chunk = 4096;

		if (chunk > 64 && (chunk % 64) != 0) {
			chunk = (chunk / 64) * 64;
		} else if (chunk < 64 && chunk > 512) {
			chunk = 512;
		}

		if (sdio_cmd53_rw(1, 1, ofs | SBSDIO_SB_ACCESS_2_4B, 1, (void *)p, chunk) < 0) {
			return -1;
		}
		dst_addr += chunk;
		p += chunk;
		len -= chunk;
	}
	return 0;
}



/* Sätter en AI-core i reset eller tar ut den ur reset */
static int bcm43438_core_reset(uint32_t wrapper_base, uint32_t pre_bits, uint32_t post_bits) {
	uint32_t val = 0;

	/* 1. Se till att core är i reset och slå på klocka med FGC */
	sb_write32(wrapper_base + AI_IOCTRL, pre_bits | SICF_FGC | SICF_CLOCK_EN);
	sb_read32(wrapper_base + AI_IOCTRL, &val);
	sys_udelay(10);

	sb_write32(wrapper_base + AI_RESETCTRL, AIRC_RESET);
	sys_udelay(10);

	/* 2. Släpp reset med FGC fortfarande på */
	sb_write32(wrapper_base + AI_RESETCTRL, 0);
	sb_read32(wrapper_base + AI_RESETCTRL, &val);
	sys_udelay(10);

	/* 3. Stäng av FGC, behåll vanlig klocka */
	sb_write32(wrapper_base + AI_IOCTRL, post_bits | SICF_CLOCK_EN);
	sb_read32(wrapper_base + AI_IOCTRL, &val);
	sys_udelay(10);
	return 0;
}

static int bcm43438_core_disable(uint32_t wrapper_base, uint32_t bits) {
	uint32_t val = 0;
	sb_read32(wrapper_base + AI_RESETCTRL, &val);
	if (val & AIRC_RESET) return 0;

	sb_write32(wrapper_base + AI_IOCTRL, bits | SICF_FGC | SICF_CLOCK_EN);
	sb_read32(wrapper_base + AI_IOCTRL, &val);
	sys_udelay(10);

	sb_write32(wrapper_base + AI_RESETCTRL, AIRC_RESET);
	sys_udelay(10);

	sb_write32(wrapper_base + AI_IOCTRL, bits);
	sb_read32(wrapper_base + AI_IOCTRL, &val);
	return 0;
}



static int sdio_set_4bit_and_25mhz(unsigned int base_clk) {
	unsigned char bus_if = 0;

	/* 1. Läs CCCR_IF (0x07), sätt 4-bitars bussbredd (0x02) + koppla ur DAT3 pull-up (0x80) */
	if (sdio_cmd52_read(0, SDIO_CCCR_IF, &bus_if) < 0) return -1;
	bus_if = (bus_if & ~0x03) | 0x82;
	if (sdio_cmd52_write(0, SDIO_CCCR_IF, bus_if) < 0) return -1;

	/* 2. Aktivera 4-bitars dataläge i Arasan CONTROL0 */
	emmc->control0 |= C0_HCTL_DWIDTH;

	/* 3. Höj SDIO-klockan till 25 MHz (standard High-Speed/Default SDIO-gräns) */
	if (sdio_set_clock(base_clk, 25000000) < 0) return -1;

	/* 4. Konfigurera Function 1 blockstorlek till 64 byte i FBR */
	if (sdio_cmd52_write(0, SDIO_FBR1_BLKSIZE_LOW,  SDIO_F1_BLOCKSIZE & 0xFF) < 0) return -1;
	if (sdio_cmd52_write(0, SDIO_FBR1_BLKSIZE_HIGH, (SDIO_F1_BLOCKSIZE >> 8) & 0xFF) < 0) return -1;

	sys_printf("sdio: 4-bit bus, 25 MHz clock, F1 blocksize=%d ready\n", SDIO_F1_BLOCKSIZE);
	return 0;
}

static int bcm43438_probe(void) {
	unsigned int base_clk, resp = 0, rca = 0;
	int tries = 50;

	cur_sb_win=0xffffffff;
	wifi_probed=0;

	/* 1. Slå på WL_ON (pin 130 på RPi 3 GPIO-expander) */
	int rc1=mbox_set_exp_gpio(EXP_GPIO_WL_ON, 0);
	sys_sleep(20);
	int rc2=mbox_set_exp_gpio(EXP_GPIO_WL_ON, 1);
	sys_sleep(150);
	sys_printf("sdio: WL_ON(130) rc1=%d rc2=%d\n", rc1, rc2);

	/* 2. Koppla GPIO 34-39 till Arasan SDHCI */
	emmc_init_gpio();

	/* 3. Reset Arasan SDHCI */
	emmc->control0 = 0;
	emmc->control1 = C1_SRST_HC;
	while (emmc->control1 & C1_SRST_HC) {
		sys_udelay(10);
	}
	/* Slå på SD1 bus power (3.3V) i CONTROL0 */
	emmc->control0 = (0x7 << 9) | (1 << 8);
	emmc->control1 = C1_DATA_TOUNIT_MAX;
	emmc->irpt_mask = INT_ALL_MASK;
	emmc->irpt_en = 0;

	base_clk = mbox_get_clock_rate(MBOX_CLOCK_ID_EMMC);
	if (!base_clk) base_clk = 250000000;
	sys_printf("sdio: EMMC base clock = %d Hz\n", base_clk);

	if (sdio_set_clock(base_clk, 400000) < 0) return -1;

	/* 4. CMD0 -> CMD5 (IO_SEND_OP_COND) -> CMD3 -> CMD7 */
	sdio_send_cmd(SD_CMD0_GO_IDLE, 0, 0);
	sys_sleep(10);

	volatile uint32_t *gpfsel = (volatile uint32_t *)(VA_START + 0x3F200000UL);
	volatile uint32_t *gpclk2 = (volatile uint32_t *)(VA_START + 0x3F101080UL);
	sys_printf("sdio: GPFSEL3=0x%08x GPFSEL4=0x%08x GPFSEL5=0x%08x GPCLK2=0x%08x\n",
			gpfsel[3], gpfsel[4], gpfsel[5], gpclk2[0]);


	if (sdio_send_cmd(SD_CMD5_IO_SEND_OP_COND, 0, &resp) < 0) {
		sys_printf("sdio: CMD5 probe failed (no WiFi chip response)\n");
		return -1;
	}
	sys_printf("sdio: CMD5 OCR = 0x%08x (funcs=%d)\n", resp, (resp >> 28) & 0x7);

	while (--tries > 0) {
		if (sdio_send_cmd(SD_CMD5_IO_SEND_OP_COND, 0x00300000, &resp) == 0) {
			if (resp & (1U << 31)) break;
		}
		sys_sleep(10);
	}
	if (tries <= 0) {
		sys_printf("sdio: CMD5 card never became ready!\n");
		return -1;
	}
	if (sdio_send_cmd(SD_CMD3_SEND_REL_ADDR, 0, &resp) < 0) return -1;
	rca = resp & 0xFFFF0000;
	sys_printf("sdio: RCA = 0x%04x\n", rca >> 16);

	if (sdio_send_cmd(SD_CMD7_SELECT_CARD, rca, &resp) < 0) return -1;

	/* 5. Aktivera SDIO Function 1 och läs BCM43438 ChipCommon ID på 0x18000000 */
	sdio_cmd52_write(0, SDIO_CCCR_IOEx, 0x02); /* Enable Function 1 */
	for (int i = 0; i < 50; i++) {
		unsigned char rdy = 0;
		sdio_cmd52_read(0, SDIO_CCCR_IORx, &rdy);
		if (rdy & 0x02) break;
		sys_sleep(5);
	}

	/* Peka Func1 backplane window till 0x18000000 */
	sdio_cmd52_write(1, SBSDIO_FUNC1_SBADDRLOW,  0x00);
	sdio_cmd52_write(1, SBSDIO_FUNC1_SBADDRMID,  0x00);
	sdio_cmd52_write(1, SBSDIO_FUNC1_SBADDRHIGH, 0x18);

	unsigned char id0 = 0, id1 = 0;
	sdio_cmd52_read(1, 0x00000, &id0);
	sdio_cmd52_read(1, 0x00001, &id1);
	unsigned int chip_id = id0 | (id1 << 8);
	sys_printf("sdio: BCM43438 Chip ID = 0x%04x (expected 0x43430 / 43430)\n", chip_id);

	if (sdio_set_4bit_and_25mhz(base_clk)<0) return -1;

	/* Testa 32-bitars CMD53-läsning på ChipCommon 0x18000000 */
	uint32_t cc_id_reg = 0;
	if (sdio_cmd53_rw(0, 1, 0x00000 | SBSDIO_SB_ACCESS_2_4B, 1, &cc_id_reg, 4) == 0) {
		sys_printf("sdio: CMD53 ChipCommon ID reg = 0x%08x (chip=0x%04x rev=%u)\n",
		           cc_id_reg, cc_id_reg & 0xFFFF, (cc_id_reg >> 16) & 0xF);
	}

	wifi_probed=1;

	return 0;
}



// emmc driver <-> os integration


static int emmc_close(struct device_handle *dh) {
	put_userdata((struct userdata *)dh);
	return 0;
}

static int emmc_control(struct device_handle *dh,
			int cmd,
			void *arg1,
			int arg2) {

	struct wifi_fw_blob *blob = (struct wifi_fw_blob *)arg1;

	switch(cmd) {
		case WIFI_IOCTL_RESET:
			sys_printf("sdio: resetting BCM43438 hardware...\n");
			return bcm43438_probe();

#if 0
		case WIFI_IOCTL_LOAD_FW: {
			if (!blob || !blob->data || blob->len == 0) return -1;
			if (!wifi_probed) return -1;
			unsigned char cccr = 0;
int rc52 = sdio_cmd52_read(0, 0x00, &cccr);
sys_printf("sdio dbg: GPFSEL3=0x%08x GPFSEL4=0x%08x CTRL1=0x%08x cmd52_rc=%d cccr=0x%02x\n",
           GPIO_DEV_BASE->gpfsel[3], GPIO_DEV_BASE->gpfsel[4],
           EMMC_DEV_BASE->control1, rc52, cccr);


			/* Begär ALP-klocka på backplane */
			sdio_cmd52_write(1, SBSDIO_FUNC1_CHIPCLKCSR, SBSDIO_ALP_AVAIL_REQ);
			for (int i = 0; i < 50; i++) {
				unsigned char csr = 0;
				sdio_cmd52_read(1, SBSDIO_FUNC1_CHIPCLKCSR, &csr);
				if (csr & SBSDIO_ALP_AVAIL) break;
				sys_sleep(2);
			}

			/* Håll ARM CM3 i reset och ta ut SOCRAM ur reset */
			bcm43438_core_disable(BCM43438_ARM_WRAPPER, 0);
			bcm43438_core_reset(BCM43438_SRAM_WRAPPER, 0, 0);

			sys_printf("sdio: uploading firmware (%u bytes) to 0x00000000...\n", blob->len);
			if (sb_write_mem(BCM43438_RAM_BASE, blob->data, blob->len) < 0) {
				sys_printf("sdio: firmware upload failed!\n");
				return -1;
			}
			sys_printf("sdio: firmware upload OK\n");
			return 0;
		}
#endif
		case WIFI_IOCTL_LOAD_FW: {
			if (!blob || !blob->data || blob->len == 0) return -1;
			if (!wifi_probed) return -1;

			unsigned char cccr = 0, ioex = 0, iorx = 0, csr = 0;
			uint32_t test_id = 0;

			sdio_cmd52_read(0, 0x00, &cccr);
			sdio_cmd52_read(0, SDIO_CCCR_IOEx, &ioex);
			sdio_cmd52_read(0, SDIO_CCCR_IORx, &iorx);
			int rc_pre = sb_read32(0x18000000, &test_id);

			/* Begär ALP-klocka på backplane */
			sdio_cmd52_read(1, SBSDIO_FUNC1_CHIPCLKCSR, &csr);

			int rc_w = sdio_cmd52_write(1, SBSDIO_FUNC1_CHIPCLKCSR, SBSDIO_ALP_AVAIL_REQ);
			for (int i = 0; i < 50; i++) {
				sdio_cmd52_read(1, SBSDIO_FUNC1_CHIPCLKCSR, &csr);
				if (csr & SBSDIO_ALP_AVAIL) break;
				sys_sleep(2);
			}
			test_id = 0;
			int rc_post = sb_read32(0x18000000, &test_id);

			/* Håll ARM CM3 i reset och ta ut SOCRAM ur reset */
			bcm43438_core_disable(BCM43438_ARM_WRAPPER, 0);
			bcm43438_core_reset(BCM43438_SRAM_WRAPPER, 0, 0);

			test_id = 0;
			int rc_cores = sb_read32(0x18000000, &test_id);

			sys_printf("sdio: uploading firmware (%d bytes) to 0x00000000...\n", blob->len);
			if (sb_write_mem(BCM43438_RAM_BASE, blob->data, blob->len) < 0) {
				sys_printf("sdio: firmware upload failed!\n");
				return -1;
			}
			sys_printf("sdio: firmware upload OK\n");
			return 0;
		}


		case WIFI_IOCTL_LOAD_NVRAM: {
			if (!blob || !blob->data || blob->len == 0 || (blob->len & 3)) return -1;
			if (!wifi_probed) return -1;

			uint32_t nvram_addr = BCM43438_RAM_BASE + BCM43438_RAM_SIZE - blob->len;
			sys_printf("sdio: loading NVRAM (%d bytes) at 0x%08x\n", blob->len, nvram_addr);
			return sb_write_mem(nvram_addr, blob->data, blob->len);
		}

		case WIFI_IOCTL_BOOT_CORE: {
			if (!wifi_probed) return -1;
			/* Släpp ARM CM3 ur reset så firmware startar */
			bcm43438_core_reset(BCM43438_ARM_WRAPPER, 0, 0);
			sys_sleep(50);

			/* Begär HT-klocka (High Throughput) och aktivera Function 2 (data-kanal) */
			sdio_cmd52_write(1, SBSDIO_FUNC1_CHIPCLKCSR, SBSDIO_HT_AVAIL_REQ);
			for (int i = 0; i < 100; i++) {
				unsigned char csr = 0;
				sdio_cmd52_read(1, SBSDIO_FUNC1_CHIPCLKCSR, &csr);
				if (csr & SBSDIO_HT_AVAIL) {
					sys_printf("sdio: HT clock ready (csr=0x%02x)!\n", csr);
					break;
				}
				sys_sleep(5);
			}

			/* Aktivera både Function 1 (0x02) och Function 2 (0x04) */
			sdio_cmd52_write(0, SDIO_CCCR_IOEx, 0x06);
			for (int i = 0; i < 50; i++) {
				unsigned char rdy = 0;
				sdio_cmd52_read(0, SDIO_CCCR_IORx, &rdy);
				if ((rdy & 0x06) == 0x06) {
					sys_printf("sdio: Function 1 & Function 2 READY! Firmware running.\n");
					return 0;
				}
				sys_sleep(5);
			}
			sys_printf("sdio: Function 2 never became ready\n");
			return -1;
		}

		default:
			return -1;
	}
	return -1;
}

static struct device_handle *emmc_open(void *driver_instance, DRV_CBH cb_handler, void *dum) {
	struct userdata *u = get_userdata();
	if (!u) return 0;
	return &u->dh;
}


static int emmc_start(void *inst) {
	return 0;
}

static int init_done=0;
static int emmc_init(void *inst) {
	if (!init_done) {
		init_done=1;
		bcm43438_probe();
	}
	return 0;
}

static struct driver_ops emmc_drv_ops = {
	emmc_open,
	emmc_close,
	emmc_control,
	emmc_init,
	emmc_start,
};

static struct driver emmc_drv0 = {
	"sdio_wifi",
	(void *)0,
	&emmc_drv_ops,
};

void init_emmc() {
	driver_publish(&emmc_drv0);
}

INIT_FUNC(init_emmc);
