#include "sys.h"
#include "devices.h"
#include "gpio.h"
#include "mbox.h"
#include "irq.h"

#include "emmc.h"
#include <string.h>

#include <wifi_ioctl.h>

/* BCM43438 SDIO CCCR & Backplane-register */
#define SDIO_CCCR_IOEx          0x02
#define SDIO_CCCR_IORx          0x03
#define SDIO_CCCR_IF            0x07
#define SBSDIO_WATERMARK	 0x10008
#define SBSDIO_FUNC1_SBADDRLOW   0x1000A
#define SBSDIO_FUNC1_SBADDRMID   0x1000B
#define SBSDIO_FUNC1_SBADDRHIGH  0x1000C
#define SBSDIO_FUNC1_SDIOPULLUP  0x1000F
#define SBSDIO_FUNC1_MESBUSYCTRL 0x1001D
#define SBSDIO_SB_OFT_ADDR_MASK 0x07FFF
#define SBSDIO_SB_ACCESS_2_4B   0x08000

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

/* Function 2 FBR & Function 1-register */
#define SDIO_CCCR_IENx              0x04
#define SDIO_CCCR_INTx              0x05
#define SDIO_FBR2_BLKSIZE_LOW       0x210
#define SDIO_FBR2_BLKSIZE_HIGH      0x211
#define SDIO_F2_BLOCKSIZE           64

#define SBSDIO_FUNC1_RFRAMEBCLO     0x1001B
#define SBSDIO_FUNC1_RFRAMEBCHI     0x1001C

/* SDIO Device Core (0x18002000) interrupt-register på backplane */
#define BCM43438_SDIO_CORE_BASE     0x18002000
#define SDIO_CORE_INTSTATUS         (BCM43438_SDIO_CORE_BASE + 0x20)
#define SDIO_CORE_INTMASK           (BCM43438_SDIO_CORE_BASE + 0x24)
#define SDIO_CORE_TOSBMAILBOX       (BCM43438_SDIO_CORE_BASE + 0x40)
#define SDIO_CORE_TOHOSTMAILBOXDATA (BCM43438_SDIO_CORE_BASE + 0x48)

#define I_HMB_SW_MASK               0x000000F0
#define I_HMB_FRAME_IND             (1 << 6)

/* SDPCM & BCDC protokollkonstanter */
#define SDPCM_CONTROL_CHANNEL		0
#define SDPCM_EVENT_CHANNEL		1
#define SDPCM_DATA_CHANNEL		2
#define SDPCM_TEST_CHANNEL		3

#define BCDC_DCMD_GET               0x00
#define BCDC_DCMD_SET               0x02
#define BCDC_PROTO_VER              2
#define WLC_GET_VAR                 262
#define WLC_SET_VAR                 263

/* IOCTL-kommandon för management-processen */
#define WIFI_IOCTL_LOAD_FW          0x5701
#define WIFI_IOCTL_LOAD_NVRAM       0x5702
#define WIFI_IOCTL_BOOT_CORE        0x5703
#define WIFI_IOCTL_GET_MAC          0x5704

struct sdpcm_hdr {
        uint16_t len;           /* Total ramlängd inkl. 12-bytes header */
        uint16_t len_inv;       /* ~len (1-komplement) */
        uint8_t  seq;           /* TX-sekvensnummer */
        uint8_t  chan_flags;    /* Kanal i bit [3:0] */
        uint8_t  next_len;      /* Längd på nästa väntande ram */
        uint8_t  hdr_len;       /* Offset till BCDC/data-payload */
        uint8_t  flow_ctrl;     /* Flödeskontroll */
        uint8_t  tx_max;        /* Max tillåtet TX-sekvensnummer från chip */
        uint16_t reserved;
} __attribute__((packed));

struct bcdc_dcmd {
        uint32_t cmd;           /* t.ex. WLC_GET_VAR (262) */
        uint32_t len;           /* Payload-längd */
        uint32_t flags;         /* BCDC_DCMD_GET/SET | (proto << 12) | (reqid << 16) */
        uint32_t status;        /* Svarsstatus (0 = OK) */
} __attribute__((packed));

struct wifi_fw_blob {
        const void *data;
        unsigned int len;
};

struct wifi_data {
        uint32_t wifi_probed;
        uint32_t cur_sb_win;
        uint8_t  tx_seq;
        uint8_t  tx_max;
        uint16_t req_id;
        struct blocker_list blocker_list;
};

// Standard driver user management
struct user_data {
        struct device_handle    dh;
        struct wifi_data        *wifi_data;
        void                    *user_cbdata;

        int                     busy;
};

static struct wifi_data wifi_data1;

#define MAX_USERS 4
static struct user_data ud[MAX_USERS];

static struct user_data *get_userdata(void) {
        int i;
        for(i=0;i<MAX_USERS;i++) {
                if (!ud[i].busy) {
                        ud[i].busy=1;
                        return &ud[i];
                }
        }
        return 0;
}

static void put_userdata(struct user_data *uud) {
        int i;
        for(i=0;i<MAX_USERS;i++) {
                if (&ud[i]==uud) {
                        uud->busy=0;
                        return;
                }
        }
}

static int sb_set_window(struct wifi_data *wd, uint32_t addr) {
        uint32_t win = addr & ~0x7FFFU;
        if (win == wd->cur_sb_win) return 0;

        if (emmc_cmd52_write(1, SBSDIO_FUNC1_SBADDRLOW,  (win >> 8)  & 0xFF) < 0) return -1;
        if (emmc_cmd52_write(1, SBSDIO_FUNC1_SBADDRMID,  (win >> 16) & 0xFF) < 0) return -1;
        if (emmc_cmd52_write(1, SBSDIO_FUNC1_SBADDRHIGH, (win >> 24) & 0xFF) < 0) return -1;

        wd->cur_sb_win = win;
        return 0;
}

static int sb_read32(struct wifi_data *wd, uint32_t addr, uint32_t *val) {
        if (sb_set_window(wd, addr) < 0) return -1;
        return emmc_cmd53_rw(0, 1, (addr & 0x7FFFU) | SBSDIO_SB_ACCESS_2_4B, 1, val, 4);
}

static int sb_write32(struct wifi_data *wd, uint32_t addr, uint32_t val) {
        if (sb_set_window(wd, addr) < 0) return -1;
        return emmc_cmd53_rw(1, 1, (addr & 0x7FFFU) | SBSDIO_SB_ACCESS_2_4B, 1, &val, 4);
}

static int sb_write_mem(struct wifi_data *wd, uint32_t dst_addr, const void *src, uint32_t len) {
        const uint8_t *p = (const uint8_t *)src;
        while (len > 0) {
                if (sb_set_window(wd, dst_addr) < 0) return -1;
                uint32_t ofs = dst_addr & 0x7FFFU;
                uint32_t chunk = 0x8000U - ofs;
                if (chunk > len) chunk = len;
                if (chunk > 4096) chunk = 4096;

                if (chunk > 64 && (chunk % 64) != 0) {
                        chunk = (chunk / 64) * 64;
                }

                if (emmc_cmd53_rw(1, 1, ofs | SBSDIO_SB_ACCESS_2_4B, 1, (void *)p, chunk) < 0) {
                        return -1;
                }
                dst_addr += chunk;
                p += chunk;
                len -= chunk;
        }
        return 0;
}

/* Sätter en AI-core i reset eller tar ut den ur reset */
static int bcm43438_core_reset(struct wifi_data *wd, uint32_t wrapper_base, uint32_t pre_bits, uint32_t post_bits) {
        uint32_t val = 0;

        /* 1. Se till att core är i reset och slå på klocka med FGC */
        sb_write32(wd, wrapper_base + AI_IOCTRL, pre_bits | SICF_FGC | SICF_CLOCK_EN);
        sb_read32(wd, wrapper_base + AI_IOCTRL, &val);
        sys_udelay(10);

        sb_write32(wd, wrapper_base + AI_RESETCTRL, AIRC_RESET);
        sys_udelay(10);

        /* 2. Släpp reset med FGC fortfarande på */
        sb_write32(wd, wrapper_base + AI_RESETCTRL, 0);
        sb_read32(wd, wrapper_base + AI_RESETCTRL, &val);
        sys_udelay(10);

        /* 3. Stäng av FGC, behåll vanlig klocka */
        sb_write32(wd, wrapper_base + AI_IOCTRL, post_bits | SICF_CLOCK_EN);
        sb_read32(wd, wrapper_base + AI_IOCTRL, &val);
        sys_udelay(10);
        return 0;
}

static int bcm43438_core_disable(struct wifi_data *wd, uint32_t wrapper_base, uint32_t bits) {
        uint32_t val = 0;
        sb_read32(wd, wrapper_base + AI_RESETCTRL, &val);
        if (val & AIRC_RESET) return 0;

        sb_write32(wd, wrapper_base + AI_IOCTRL, bits | SICF_FGC | SICF_CLOCK_EN);
        sb_read32(wd, wrapper_base + AI_IOCTRL, &val);
        sys_udelay(10);

        sb_write32(wd, wrapper_base + AI_RESETCTRL, AIRC_RESET);
        sys_udelay(10);

        sb_write32(wd, wrapper_base + AI_IOCTRL, bits);
        sb_read32(wd, wrapper_base + AI_IOCTRL, &val);
        return 0;
}

static int sdpcm_send_frame(struct wifi_data *wd, uint8_t chan, const void *payload, uint32_t payload_len) {
        static uint8_t tx_buf[1536] __attribute__((aligned(4)));
	uint32_t hdr_len = sizeof(struct sdpcm_hdr);
        uint32_t frame_len = hdr_len + payload_len;
        uint32_t xfer_len = (frame_len + (SDIO_F2_BLOCKSIZE - 1)) & ~(SDIO_F2_BLOCKSIZE - 1);

        if (xfer_len > sizeof(tx_buf)) return -1;

        memset(tx_buf, 0, xfer_len);

        struct sdpcm_hdr *hdr = (struct sdpcm_hdr *)tx_buf;
        hdr->len        = (uint16_t)frame_len;
        hdr->len_inv    = (uint16_t)~frame_len;
        hdr->seq        = wd->tx_seq++;
        hdr->chan_flags = chan & 0x0F;
	hdr->hdr_len	= (uint8_t)hdr_len;
        memcpy(tx_buf + hdr_len, payload, payload_len);

        /* Function 2 FIFO: fn=2, addr=0x0000, incr_addr=1 (sdio_memcpy_toio) */
	int rc=emmc_cmd53_rw(1, 2, 0x0000, 1, tx_buf, xfer_len);
	if (rc==0) {
		sb_write32(wd, SDIO_CORE_TOSBMAILBOX, 0x08); /* SMB_DEV_INT: väck firmwaren */
	}
        return rc;
}

static int sdpcm_recv_frame(struct wifi_data *wd, void *out_buf, uint32_t max_len,
                            uint8_t *out_chan, uint32_t *out_payload_len) {
	static uint8_t rx_buf[1536] __attribute__((aligned(4)));
	uint32_t intstat = 0;

	/* 1. Kontrollera intstatus på SDIO Device Core (0x18002020) */
	if (sb_read32(wd, SDIO_CORE_INTSTATUS, &intstat) < 0) return -1;
	if (!(intstat & I_HMB_FRAME_IND)) {
		return 0; /* Ingen ram redo i Function 2 RX-FIFO */
	}

	/* 2. Kvittera avbrottet på backplane */
	sb_write32(wd, SDIO_CORE_INTSTATUS, intstat);

	/* 3. Läs ramlängden från Function 1 RFRAMEBCLO / RFRAMEBCHI (0x1001B / 0x1001C) */
	unsigned char rlo = 0, rhi = 0;
	emmc_cmd52_read(1, SBSDIO_FUNC1_RFRAMEBCLO, &rlo);
	emmc_cmd52_read(1, SBSDIO_FUNC1_RFRAMEBCHI, &rhi);
	uint32_t rlen = (uint32_t)rlo | ((uint32_t)rhi << 8);

	/* Om rframe är 0, läs minst ett 64-bytes block */
	uint32_t xfer_len = rlen ? rlen : SDIO_F2_BLOCKSIZE;
	xfer_len = (xfer_len + (SDIO_F2_BLOCKSIZE - 1)) & ~(SDIO_F2_BLOCKSIZE - 1);
	if (xfer_len > sizeof(rx_buf)) return -1;

	memset(rx_buf, 0, xfer_len);

	/* 4. Hämta hela SDPCM-ramen från Function 2 FIFO: fn=2, addr=0x0000, incr_addr=1 */
	if (emmc_cmd53_rw(0, 2, 0x0000, 1, rx_buf, xfer_len) < 0) {
		return -1;
	}

	struct sdpcm_hdr *hdr = (struct sdpcm_hdr *)rx_buf;
	if (hdr->len < sizeof(struct sdpcm_hdr) || (uint16_t)(hdr->len ^ hdr->len_inv) != 0xFFFF) {
		return 0;
	}

	wd->tx_max = hdr->tx_max;

	if (hdr->len <= hdr->hdr_len) {
		return 0;
	}

	uint32_t plen = hdr->len - hdr->hdr_len;
	if (plen > max_len) plen = max_len;

	memcpy(out_buf, rx_buf + hdr->hdr_len, plen);
	if (out_chan) *out_chan = hdr->chan_flags & 0x0F;
	if (out_payload_len) *out_payload_len = plen;

	return 1;
}

static int bcdc_ioctl(struct wifi_data *wd, uint32_t cmd, int set, void *buf, uint32_t len) {
	static uint8_t bcdc_tx[512] __attribute__((aligned(4)));
	static uint8_t bcdc_rx[512] __attribute__((aligned(4)));

	uint32_t msg_len = sizeof(struct bcdc_dcmd) + len;
	if (msg_len > sizeof(bcdc_tx)) return -1;

	memset(bcdc_tx, 0, msg_len);

	uint16_t reqid = ++wd->req_id;
	struct bcdc_dcmd *dcmd = (struct bcdc_dcmd *)bcdc_tx;
	dcmd->cmd    = cmd;
	dcmd->len    = len;
	dcmd->flags  = (set ? BCDC_DCMD_SET : BCDC_DCMD_GET) | ((uint32_t)reqid << 16);
	dcmd->status = 0;

	if (buf && len > 0 && set) {
		memcpy(bcdc_tx + sizeof(struct bcdc_dcmd), buf, len);
	}

	if (sdpcm_send_frame(wd, SDPCM_CONTROL_CHANNEL, bcdc_tx, msg_len) < 0) {
		return -1;
	}

	for (int tries = 0; tries < 50; tries++) {
		sys_sleep(11);

		uint8_t chan = 0;
		uint32_t rx_len = 0;
		int rc = sdpcm_recv_frame(wd, bcdc_rx, sizeof(bcdc_rx), &chan, &rx_len);
		if (rc <= 0) continue;
		if (chan != SDPCM_CONTROL_CHANNEL || rx_len < sizeof(struct bcdc_dcmd)) continue;

		struct bcdc_dcmd *rx_dcmd = (struct bcdc_dcmd *)bcdc_rx;
		if (((rx_dcmd->flags >> 16) & 0xFFFF) != reqid) continue;

		if (rx_dcmd->status != 0) {
			sys_printf("sdio: BCDC cmd %d error status=%d\n", cmd, rx_dcmd->status);
			return -1;
		}

		if (buf && len > 0 && !set) {
			uint32_t avail = rx_len - sizeof(struct bcdc_dcmd);
			memcpy(buf, bcdc_rx + sizeof(struct bcdc_dcmd), (len < avail) ? len : avail);
		}
		return 0;
	}

	sys_printf("sdio: BCDC cmd %d timeout\n", cmd);
	return -1;
}


static int bcdc_get_var(struct wifi_data *wd, const char *name, void *out_buf, uint32_t out_len) {
        static uint8_t bcdc_tx[512] __attribute__((aligned(4)));
        static uint8_t bcdc_rx[512] __attribute__((aligned(4)));

        uint32_t name_len = (uint32_t)strlen(name) + 1;
        uint32_t payload_len = (out_len > name_len) ? out_len : name_len;
        uint32_t msg_len = sizeof(struct bcdc_dcmd) + payload_len;
        if (msg_len > sizeof(bcdc_tx)) return -1;

        memset(bcdc_tx, 0, msg_len);

        uint16_t reqid = ++wd->req_id;
        struct bcdc_dcmd *dcmd = (struct bcdc_dcmd *)bcdc_tx;
        dcmd->cmd    = WLC_GET_VAR;
        dcmd->len    = payload_len;
        dcmd->flags  = BCDC_DCMD_GET | ((uint32_t)reqid << 16);
        dcmd->status = 0;

        memcpy(bcdc_tx + sizeof(struct bcdc_dcmd), name, name_len);

        if (sdpcm_send_frame(wd, SDPCM_CONTROL_CHANNEL, bcdc_tx, msg_len) < 0) {
                sys_printf("sdio: bcdc tx failed for '%s'\n", name);
                return -1;
        }

        for (int tries = 0; tries < 30; tries++) {
                uint8_t chan = 0;
                uint32_t rx_len = 0;

                sys_sleep(11);

                int rc = sdpcm_recv_frame(wd, bcdc_rx, sizeof(bcdc_rx), &chan, &rx_len);
                if (rc <= 0) continue;

                /* Hoppa över asynkrona firmware-events (chan 1) medan vi väntar på BCDC-svar (chan 2) */
                if (chan != SDPCM_CONTROL_CHANNEL || rx_len < sizeof(struct bcdc_dcmd)) {
                        continue;
                }

                struct bcdc_dcmd *rx_dcmd = (struct bcdc_dcmd *)bcdc_rx;
                uint16_t rx_reqid = (rx_dcmd->flags >> 16) & 0xFFFF;
                if (rx_reqid != reqid) continue;

                if (rx_dcmd->status != 0) {
                        sys_printf("sdio: BCDC '%s' error status=%d\n", name, rx_dcmd->status);
                        return -1;
                }

                uint32_t avail = rx_len - sizeof(struct bcdc_dcmd);
                uint32_t copy_len = (out_len < avail) ? out_len : avail;
                memcpy(out_buf, bcdc_rx + sizeof(struct bcdc_dcmd), copy_len);
                return 0;
        }

        sys_printf("sdio: BCDC '%s' response timeout\n", name);
        return -1;
}



static void bcm43438_card_irq(void *ctx) {
	struct wifi_data *wd = (struct wifi_data *)ctx;
	if (wd->blocker_list.first) {
		sys_wakeup_from_list(&wd->blocker_list);
	}
}

static int bcm43438_probe(struct wifi_data *wd) {
	unsigned char bus_if = 0, id0 = 0, id1 = 0, rdy = 0;
	uint32_t cc_id_reg = 0;

	wd->cur_sb_win = 0xffffffff;
	wd->wifi_probed = 0;

	/* 1. Slå på WL_ON (BCM43438-specifikt) */
	mbox_set_exp_gpio(EXP_GPIO_WL_ON, 0);
	sys_sleep(20);
	mbox_set_exp_gpio(EXP_GPIO_WL_ON, 1);
	sys_sleep(150);

	/* 2. Initiera Arasan SDIO-bussen och bind kortet (CMD0/5/3/7 + IRQ 62) */
	if (emmc_sdio_init(bcm43438_card_irq, wd) < 0) {
		return -1;
	}

	/* 3. Aktivera SDIO Function 1 */
	emmc_cmd52_write(0, SDIO_CCCR_IOEx, 0x02);
	for (int i = 0; i < 50; i++) {
		emmc_cmd52_read(0, SDIO_CCCR_IORx, &rdy);
		if (rdy & 0x02) break;
		sys_sleep(11);
	}

	/* 4. Läs ChipCommon ID (0x18000000) */
	emmc_cmd52_write(1, SBSDIO_FUNC1_SBADDRLOW,  0x00);
	emmc_cmd52_write(1, SBSDIO_FUNC1_SBADDRMID,  0x00);
	emmc_cmd52_write(1, SBSDIO_FUNC1_SBADDRHIGH, 0x18);
	emmc_cmd52_read(1, 0x00000, &id0);
	emmc_cmd52_read(1, 0x00001, &id1);
	sys_printf("wifi: BCM43438 Chip ID = 0x%04x\n", id0 | (id1 << 8));

	/* 5. Byt till 4-bitars buss, 25 MHz och 64-bytes blockstorlek på F1 */
	emmc_cmd52_read(0, SDIO_CCCR_IF, &bus_if);
	emmc_cmd52_write(0, SDIO_CCCR_IF, (bus_if & ~0x03) | 0x82);
	emmc_set_4bit_bus();
	emmc_set_clock(25000000);

	emmc_cmd52_write(0, SDIO_FBR1_BLKSIZE_LOW,  SDIO_F1_BLOCKSIZE & 0xFF);
	emmc_cmd52_write(0, SDIO_FBR1_BLKSIZE_HIGH, (SDIO_F1_BLOCKSIZE >> 8) & 0xFF);

	/* 6. Verifiera 32-bitars CMD53 mot ChipCommon */
	if (emmc_cmd53_rw(0, 1, 0x00000 | SBSDIO_SB_ACCESS_2_4B, 1, &cc_id_reg, 4) == 0) {
		sys_printf("wifi: ChipCommon ID = 0x%08x\n", cc_id_reg);
	}

	wd->wifi_probed = 1;
	return 0;
}

// bcm43438 driver <-> os integration


static int bcm43438_close(struct device_handle *dh) {
        put_userdata((struct user_data *)dh);
        return 0;
}

static void bcm43438_dump_log(struct wifi_data *wd) {
	uint32_t ptr_addr = BCM43438_RAM_SIZE - 4;
	uint32_t shared_ptr = 0;

	if (sb_read32(wd, ptr_addr, &shared_ptr) < 0) {
		sys_printf("m3-log: failed to read shared_ptr at 0x%08x\n", ptr_addr);
		return;
	}
	if (shared_ptr == 0 || shared_ptr >= BCM43438_RAM_SIZE || (shared_ptr & 3)) {
		sys_printf("m3-log: invalid shared_ptr=0x%08x (at 0x%08x)\n", shared_ptr, ptr_addr);
		return;
	}

	uint32_t flags = 0, trap_addr = 0, assert_exp = 0, assert_file = 0, assert_line = 0, cons_addr = 0;
	sb_read32(wd, shared_ptr + 0x00, &flags);
	sb_read32(wd, shared_ptr + 0x04, &trap_addr);
	sb_read32(wd, shared_ptr + 0x08, &assert_exp);
	sb_read32(wd, shared_ptr + 0x0C, &assert_file);
	sb_read32(wd, shared_ptr + 0x10, &assert_line);
	sb_read32(wd, shared_ptr + 0x14, &cons_addr);

	sys_printf("m3-log: shared=0x%08x flags=0x%08x trap=0x%08x assert=0x%08x line=%d cons=0x%08x\n",
	           shared_ptr, flags, trap_addr, assert_exp, assert_line, cons_addr);

	if (cons_addr == 0 || cons_addr >= BCM43438_RAM_SIZE || (cons_addr & 3)) {
		return;
	}

	/* Läs konsolstrukturen (vcons_in, vcons_out, log_buf, buf_size, idx) */
	uint32_t buf_addr = 0, buf_size = 0, idx = 0;
	sb_read32(wd, cons_addr + 0x08, &buf_addr);
	sb_read32(wd, cons_addr + 0x0C, &buf_size);
	sb_read32(wd, cons_addr + 0x10, &idx);

	if (buf_addr == 0 || buf_addr >= BCM43438_RAM_SIZE || buf_size == 0 || buf_size > 4096) {
		sys_printf("m3-log: invalid console buf=0x%08x size=%d idx=%d\n", buf_addr, buf_size, idx);
		return;
	}

	sys_printf("--- BCM43438 M3 Console (buf=0x%08x size=%d idx=%d) ---\n", buf_addr, buf_size, idx);
	uint32_t read_len = (idx < buf_size) ? idx : buf_size;
	for (uint32_t ofs = 0; ofs < read_len; ofs += 4) {
		uint32_t word = 0;
		if (sb_read32(wd, buf_addr + ofs, &word) < 0) break;
		for (int b = 0; b < 4; b++) {
			char ch = (char)((word >> (b * 8)) & 0xFF);
			if (ch != '\0') sys_printf("%c", ch);
		}
	}
	sys_printf("\n--- End M3 Console ---\n");
}


static int bcm43438_control(struct device_handle *dh,
                        int cmd,
                        void *arg1,
                        int arg2) {

        struct wifi_fw_blob *blob = (struct wifi_fw_blob *)arg1;
        struct user_data        *u=(struct user_data *)dh;
        struct wifi_data        *wd;

        if (!u) return -1;
        wd=u->wifi_data;

        switch(cmd) {
                case WIFI_IOCTL_RESET:
                        sys_printf("sdio: resetting BCM43438 hardware...\n");
                        return bcm43438_probe(wd);

                case WIFI_IOCTL_LOAD_FW: {
                        if (!blob || !blob->data || blob->len == 0) return -1;
                        if (!wd->wifi_probed) return -1;

                        unsigned char cccr = 0, ioex = 0, iorx = 0, csr = 0;
                        uint32_t test_id = 0;

                        emmc_cmd52_read(0, 0x00, &cccr);
                        emmc_cmd52_read(0, SDIO_CCCR_IOEx, &ioex);
                        emmc_cmd52_read(0, SDIO_CCCR_IORx, &iorx);
                        int rc_pre = sb_read32(wd,0x18000000, &test_id);

                        /* Begär ALP-klocka på backplane */
                        emmc_cmd52_read(1, SBSDIO_FUNC1_CHIPCLKCSR, &csr);

                        int rc_w = emmc_cmd52_write(1, SBSDIO_FUNC1_CHIPCLKCSR, SBSDIO_ALP_AVAIL_REQ);
                        for (int i = 0; i < 50; i++) {
                               emmc_cmd52_read(1, SBSDIO_FUNC1_CHIPCLKCSR, &csr);
                                if (csr & SBSDIO_ALP_AVAIL) break;
                                sys_sleep(12);
                        }
                        test_id = 0;
                        int rc_post = sb_read32(wd, 0x18000000, &test_id);

                        /* Håll ARM CM3 i reset och ta ut SOCRAM ur reset */
                        bcm43438_core_disable(wd, BCM43438_ARM_WRAPPER, 0);
                        bcm43438_core_reset(wd, BCM43438_SRAM_WRAPPER, 0, 0);

                        test_id = 0;
                        int rc_cores = sb_read32(wd, 0x18000000, &test_id);

                        sys_printf("sdio: uploading firmware (%d bytes) to 0x00000000...\n", blob->len);
                        if (sb_write_mem(wd, BCM43438_RAM_BASE, blob->data, blob->len) < 0) {
                                sys_printf("sdio: firmware upload failed!\n");
                                return -1;
                        }
                        sys_printf("sdio: firmware upload OK\n");
                        return 0;
                }

                case WIFI_IOCTL_LOAD_NVRAM: {
			if (!blob || !blob->data || blob->len == 0 || (blob->len & 3)) return -1;
			if (!wd->wifi_probed) return -1;

			uint32_t nvram_addr = BCM43438_RAM_BASE + BCM43438_RAM_SIZE - blob->len;
			sys_printf("sdio: loading NVRAM (%d bytes) at 0x%08x\n", blob->len, nvram_addr);
			uint32_t rc=sb_write_mem(wd,nvram_addr, blob->data, blob->len);

			if (!rc) {
				sys_printf("sdio: NVRAM upload OK\n");
			} else {
				sys_printf("sdio: NVRAM upload Failed\n");
			}
			return rc;
                }

		case WIFI_IOCTL_BOOT_CORE: {
			if (!wd->wifi_probed) return -1;
			sys_printf("sdio: BOOT core\n");

			bcm43438_core_reset(wd, BCM43438_ARM_WRAPPER, 0, 0);
			sys_sleep(50);

                        /* Begär HT-klocka (High Throughput) och aktivera Function 2 (data-kanal) */
			emmc_cmd52_write(1, SBSDIO_FUNC1_CHIPCLKCSR, SBSDIO_HT_AVAIL_REQ);
			for (int i = 0; i < 100; i++) {
                                unsigned char csr = 0;
                                emmc_cmd52_read(1, SBSDIO_FUNC1_CHIPCLKCSR, &csr);
                                if (csr & SBSDIO_HT_AVAIL) {
					emmc_cmd52_write(1, SBSDIO_FUNC1_SDIOPULLUP, 0x00);
                                        sys_printf("sdio: HT clock ready (csr=0x%02x)!\n", csr);
                                        break;
                                }
                                sys_sleep(15);
                        }

			/* Konfigurera Function 2 blocksize (64 B) & watermark INNAN Function 2 aktiveras */
			emmc_cmd52_write(0, SDIO_FBR2_BLKSIZE_LOW,  SDIO_F2_BLOCKSIZE & 0xFF);
			emmc_cmd52_write(0, SDIO_FBR2_BLKSIZE_HIGH, (SDIO_F2_BLOCKSIZE >> 8) & 0xFF);
			emmc_cmd52_write(1, SBSDIO_WATERMARK, 0x08);
			emmc_cmd52_write(1, SBSDIO_FUNC1_MESBUSYCTRL, 0x88);

                       /* Aktivera både Function 1 (0x02)och Function 2 (0x04)*/
			emmc_cmd52_write( 0, SDIO_CCCR_IOEx, 0x06);
			for (int i = 0; i < 100; i++) {
				unsigned char rdy = 0;
				emmc_cmd52_read(0, SDIO_CCCR_IORx, &rdy);
				if ((rdy & 0x06) == 0x06) {
					emmc_cmd52_write(0, SDIO_CCCR_IENx, 0x07);
					sb_write32(wd, SDIO_CORE_INTMASK, I_HMB_SW_MASK | I_HMB_FRAME_IND);

					uint8_t dummy[128];
					sdpcm_recv_frame(wd, dummy, sizeof(dummy), 0, 0);

					sys_printf("sdio: Function 1 & Function 2 READY! Firmware running.\n");
					return 0;
				}

                                sys_sleep(11);
                        }
                        sys_printf("sdio: Function 2 never became ready\n");
                        bcm43438_dump_log(wd);
                        return -1;
                }
                case WIFI_IOCTL_GET_MAC: {
                        uint8_t mac[6] = {0};
                        if (!wd->wifi_probed) return -1;

#if 0
                        if (bcdc_get_var(wd, "ver", ver, 32) == 0) {
                                sys_printf("wifi: firmware version: %s\n", ver);
                        }
#endif
                        if (bcdc_get_var(wd, "cur_etheraddr", mac, 6) < 0) {
				bcm43438_dump_log(wd);
                                return -1;
                        }
#if 0
                        sys_printf("wifi: MAC address = %02x:%02x:%02x:%02x:%02x:%02x\n",
                                   mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
#endif
                        if (arg1) {
                                uint8_t *u_mac = (uint8_t *)arg1;
                                for (int i = 0; i < 6; i++) u_mac[i] = mac[i];
                        }
                        return 0;
                }

                default:
                        return -1;
        }
        return -1;
}

static struct device_handle *bcm43438_open(void *driver_instance, DRV_CBH cb_handler, void *dum) {
        struct user_data *u = get_userdata();
        if (!u) return 0;

        u->wifi_data=driver_instance;
        return &u->dh;
}


static int bcm43438_start(void *inst) {
        return 0;
}

static int fnc_not_ready() {
        return 0;
}

static int bcm43438_init(void *inst) {
        struct wifi_data *wd=(struct wifi_data *)inst;
        sys_printf("bcm43438_init: wifi_data = %x\n",wd);
        wd->blocker_list.is_ready=fnc_not_ready;
        bcm43438_probe(wd);
        return 0;
}

static struct driver_ops bcm43438_drv_ops = {
        bcm43438_open,
        bcm43438_close,
        bcm43438_control,
        bcm43438_init,
        bcm43438_start,
};

static struct driver bcm43438_drv0 = {
        "sdio_wifi",
        &wifi_data1,
        &bcm43438_drv_ops,
};

void init_bcm43438() {
        driver_publish(&bcm43438_drv0);
}

INIT_FUNC(init_bcm43438);

