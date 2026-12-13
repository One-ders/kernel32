#include "sys.h"
#include "devices.h"
#include "gpio.h"
#include "emmc_dev.h"
#include "mbox.h"
#include "irq.h"
#include "emmc.h"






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

/* CMDTM transfer mode-bitar för Arasan SDHCI (0x0C) */
#define TM_MULTI_BLOCK          (1 << 5)
#define TM_DAT_DIR_READ         (1 << 4)
#define TM_BLKCNT_EN            (1 << 1)

#define SD_CMD53_IO_RW_EXTENDED (CMD_INDEX(53) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN | CMD_ISDATA)

struct emmc_inst {
	struct EMMC_DEV *regs;
	unsigned int base_clk;
	void *irq_handle;
	emmc_card_irq_cb irq_cb;
	void *cb_ctx;
};

static struct emmc_inst ei;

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

int emmc_set_clock(unsigned int target_hz) {
        unsigned int div = 1;
        int timeout = 100000;
        unsigned int c1;

        /* Stäng av SDCLK innan delaren ändras */
        ei.regs->control1 &= ~C1_CLK_EN;
        sys_udelay(10);

        if (target_hz < ei.base_clk) {
                div = ei.base_clk / (2 * target_hz);
                if (ei.base_clk / (2 * div) > target_hz) div++;
        }
        if (div > 0x3FF) div = 0x3FF;

        c1 = ei.regs->control1;
        c1 &= ~((0xFF << 8) | (0x3 << 6) | C1_CLK_GENSEL);
        c1 |= ((div & 0xFF) << 8) | (((div >> 8) & 0x3) << 6) | C1_CLK_INTLEN;
        ei.regs->control1 = c1;

        while (!(ei.regs->control1 & C1_CLK_STABLE) && --timeout > 0) {
                sys_udelay(1);
        }
        if (timeout <= 0) {
                sys_printf("sdio: clock never stabilized!\n");
                return -1;
        }

        ei.regs->control1 |= C1_CLK_EN;
        sys_udelay(10);
        return 0;
}

static int emmc_send_cmd(unsigned int cmdtm, unsigned int arg, unsigned int *resp) {
        int timeout = 100000;
        unsigned int irq;

        while ((ei.regs->status & SR_CMD_INHIBIT) && --timeout > 0) {
                sys_udelay(1);
        }
        if (timeout <= 0) {
                sys_printf("sdio: CMD_INHIBIT timeout\n");
                return -1;
        }

        /* Rensa gamla interruptflaggor */
        ei.regs->irq = 0xFFFFFFFF;

        ei.regs->arg1 = arg;
        ei.regs->cmdtm = cmdtm;

        timeout = 100000;
        while (!(ei.regs->irq & (INT_CMD_DONE | INT_ERR)) && --timeout > 0) {
                sys_udelay(1);
        }

        irq = ei.regs->irq;
        ei.regs->irq = irq;

        if (timeout <= 0 || (irq & INT_ERR)) {
                sys_printf("sdio: cmd 0x%08x failed (irq=0x%08x)\n", cmdtm, irq);
                ei.regs->control1 |= C1_SRST_CMD;
                while (ei.regs->control1 & C1_SRST_CMD);
                return -1;
        }

        if (resp) *resp = ei.regs->resp0;
        return 0;
}

int emmc_cmd52_read(uint8_t fn, uint32_t addr, uint8_t *val) {
        unsigned int resp = 0;
        unsigned int arg = ((fn & 0x7) << 28) | ((addr & 0x1FFFF) << 9);
        if (emmc_send_cmd(SD_CMD52_IO_RW_DIRECT, arg, &resp) < 0) return -1;
        *val = resp & 0xFF;
        return 0;
}

int emmc_cmd52_write(uint8_t fn, uint32_t addr, uint8_t val) {
        unsigned int resp = 0;
        unsigned int arg = (1U << 31) | ((fn & 0x7) << 28) | ((addr & 0x1FFFF) << 9) | val;
        return emmc_send_cmd(SD_CMD52_IO_RW_DIRECT, arg, &resp);
}

int emmc_cmd53_rw(int write, uint8_t fn, uint32_t addr,
                         int incr_addr, void *buf, unsigned int len) {
        unsigned int blocks = 0;
        unsigned int blksize = 0;
        unsigned int count_arg = 0;
        int block_mode = 0;
        int timeout = 200000;
        unsigned int arg;
        unsigned int cmdtm = SD_CMD53_IO_RW_EXTENDED;
        unsigned int irq;
        uint32_t *p32;
        unsigned int words_per_blk;
        unsigned int ready_bit = write ? INT_WRITE_RDY : INT_READ_RDY;
        unsigned int b;
        unsigned int w;

        if (len == 0 || !buf) return -1;

        /* Vänta tills både CMD och DAT-linjerna är lediga */
        while ((ei.regs->status & (SR_CMD_INHIBIT | SR_DAT_INHIBIT)) && --timeout > 0) {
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
        ei.regs->bsize_cnt = (blocks << 16) | (blksize & 0xFFFF);

        arg = ((write ? 1U : 0U) << 31) |
                   ((fn & 0x7) << 28) |
                   ((block_mode ? 1U : 0U) << 27) |
                   ((incr_addr ? 1U : 0U) << 26) |
                   ((addr & 0x1FFFF) << 9) |
                   count_arg;

        cmdtm = SD_CMD53_IO_RW_EXTENDED;
        if (!write) cmdtm |= TM_DAT_DIR_READ;
        if (block_mode && blocks>1) {
                cmdtm |= TM_MULTI_BLOCK | TM_BLKCNT_EN;
        }

        ei.regs->irq = 0xFFFFFFFF;
        ei.regs->arg1 = arg;
        ei.regs->cmdtm = cmdtm;

        /* Vänta på CMD_DONE */
        timeout = 100000;
        while (!(ei.regs->irq & (INT_CMD_DONE | INT_ERR)) && --timeout > 0) {
                sys_udelay(1);
        }
        irq = ei.regs->irq;
        ei.regs->irq = INT_CMD_DONE;
        if (timeout <= 0 || (irq & INT_ERR)) {
                sys_printf("sdio: CMD53 cmd err (irq=0x%08x)\n", irq);
                goto err_reset;
        }

        /* PIO-dataöverföring via 32-bitars DATA-porten (offset 0x20) */
        p32 = (uint32_t *)buf;
        words_per_blk = (blksize + 3) / 4;
        ready_bit = write ? INT_WRITE_RDY : INT_READ_RDY;

        for (b = 0; b < blocks; b++) {
                timeout = 200000;
                while (!(ei.regs->irq & (ready_bit | INT_ERR)) && --timeout > 0) {
                        sys_udelay(1);
                }
                irq = ei.regs->irq;
                ei.regs->irq = ready_bit;
                if (timeout <= 0 || (irq & INT_ERR)) {
                        sys_printf("sdio: CMD53 data rdy err (blk=%d irq=0x%08x)\n", b, irq);
                        goto err_reset;
                }

                for (w = 0; w < words_per_blk; w++) {
                        if (write) {
                                ei.regs->data = *p32++;
                        } else {
                                *p32++ = ei.regs->data;
                        }
                }
        }

        /* Vänta på DATA_DONE */
        timeout = 200000;
        while (!(ei.regs->irq & (INT_DATA_DONE | INT_ERR)) && --timeout > 0) {
                sys_udelay(1);
        }
        irq = ei.regs->irq;
        ei.regs->irq = irq;
        if (timeout <= 0 || (irq & INT_ERR)) {
                sys_printf("sdio: CMD53 data done err (irq=0x%08x)\n", irq);
                goto err_reset;
        }

        return 0;

err_reset:
        ei.regs->control1 |= (C1_SRST_CMD | C1_SRST_DATA);
        while (ei.regs->control1 & (C1_SRST_CMD | C1_SRST_DATA));
        ei.regs->irq = 0xFFFFFFFF;
        return -1;
}

int emmc_set_4bit_bus() {
	unsigned char bus_if = 0;

	/* 1. Läs CCCR_IF (0x07), sätt 4-bitars bussbredd (0x02) + koppla ur DAT3 pull-up (0x80) */
        if (emmc_cmd52_read(0, SDIO_CCCR_IF, &bus_if) < 0) return -1;
        bus_if = (bus_if & ~0x03) | 0x82;
        if (emmc_cmd52_write(0, SDIO_CCCR_IF, bus_if) < 0) return -1;

        /* 2. Aktivera 4-bitars dataläge i Arasan CONTROL0 */
        ei.regs->control0 |= C0_HCTL_DWIDTH;

	return 0;
}

static int emmc_irq_handler(int irq_num, void *ctx_v) {
        struct emmc_inst       *eip=(struct emmc_inst *)ctx_v;
        unsigned int            irq=eip->regs->irq;
        int i;
        unsigned int edge;

        /* Om inga aktiverade EMMC-flaggor är satta tillhör avbrottet en annan enhet (t.ex. sdhost) */
        if (!(irq & eip->regs->irpt_en)) {
                return 0;
        }

        if (irq & INT_CARD_INT) {
                /* Maskera nivåtriggat SDIO-avbrott tills trådhalvan har läst/rensat BCM43438 */
                eip->regs->irpt_en &= ~INT_CARD_INT;
		if (eip->irq_cb) {
                        eip->irq_cb(eip->cb_ctx);
                }
        }

        edge = irq & ~INT_CARD_INT;
        if (edge) {
                eip->regs->irq = edge;
        }

        return 0;
}

int emmc_sdio_init(emmc_card_irq_cb irq_cb, void *cb_ctx) {
	int tries=50;
	unsigned int resp=0;
	unsigned int rca=0;

	ei.regs=(struct EMMC_DEV *)EMMC_DEV_BASE;

	emmc_init_gpio();

	ei.regs->control0 = (0x7 << 9) | (1 << 8);
	ei.regs->control1 = C1_DATA_TOUNIT_MAX;
	ei.regs->irpt_mask = INT_ALL_MASK;
	ei.regs->irpt_en = 0;

	ei.base_clk=mbox_get_clock_rate(MBOX_CLOCK_ID_EMMC);
	if (!ei.base_clk) ei.base_clk=250000000;

	if (emmc_set_clock(400000) < 0) return -1;

	ei.irq_cb=irq_cb;
	ei.cb_ctx=cb_ctx;

	ei.irq_handle=install_irq_handler(EMMC,emmc_irq_handler,&ei);

	/* 1. CMD0 -> CMD5 (IO_SEND_OP_COND) -> CMD3 -> CMD7 */
        emmc_send_cmd(SD_CMD0_GO_IDLE, 0, 0);
        sys_sleep(10);

        volatile uint32_t *gpfsel = (volatile uint32_t *)(VA_START + 0x3F200000UL);
        volatile uint32_t *gpclk2 = (volatile uint32_t *)(VA_START + 0x3F101080UL);
        sys_printf("sdio: GPFSEL3=0x%08x GPFSEL4=0x%08x GPFSEL5=0x%08x GPCLK2=0x%08x\n",
                        gpfsel[3], gpfsel[4], gpfsel[5], gpclk2[0]);


        if (emmc_send_cmd(SD_CMD5_IO_SEND_OP_COND, 0, &resp) < 0) {
                sys_printf("sdio: CMD5 probe failed (no WiFi chip response)\n");
                return -1;
        }
        sys_printf("sdio: CMD5 OCR = 0x%08x (funcs=%d)\n", resp, (resp >> 28) & 0x7);
	while (--tries > 0) {
                if (emmc_send_cmd(SD_CMD5_IO_SEND_OP_COND, 0x00300000, &resp) == 0) {
                        if (resp & (1U << 31)) break;
                }
                sys_sleep(10);
        }
        if (tries <= 0) {
                sys_printf("sdio: CMD5 card never became ready!\n");
                return -1;
        }
        if (emmc_send_cmd(SD_CMD3_SEND_REL_ADDR, 0, &resp) < 0) return -1;
        rca = resp & 0xFFFF0000;
        sys_printf("sdio: RCA = 0x%04x\n", rca >> 16);

        if (emmc_send_cmd(SD_CMD7_SELECT_CARD, rca, &resp) < 0) return -1;
	return 0;
}

