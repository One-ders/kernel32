#ifndef EMMC_H
#define EMMC_H

#include <stdint.h>

/* SDIO Function Basic Registers (FBR) för Function 1 (0x100 + offset) */
#define SDIO_FBR1_BLKSIZE_LOW   0x110
#define SDIO_FBR1_BLKSIZE_HIGH  0x111
#define SDIO_F1_BLOCKSIZE       64

#define SDIO_CCCR_IOEx          0x02
#define SDIO_CCCR_IORx          0x03
#define SDIO_CCCR_IF            0x07


typedef void (*emmc_card_irq_cb)(void *ctx);

/* Initierar GPIO 34-39, EMMC-kontrollern och SDIO-kortet (CMD0/5/3/7) */
int emmc_sdio_init(emmc_card_irq_cb irq_cb, void *cb_ctx);

/* Busskonfiguration (t.ex. 4-bitars bredd & 25 MHz) */
int emmc_set_clock(uint32_t target_hz);
int emmc_set_4bit_bus(void);
void emmc_enable_card_irq(int enable);

/* SDIO dataöverföring */
int emmc_cmd52_read(uint8_t fn, uint32_t addr, uint8_t *val);
int emmc_cmd52_write(uint8_t fn, uint32_t addr, uint8_t val);
int emmc_cmd53_rw(int write, uint8_t fn, uint32_t addr,
                  int incr_addr, void *buf, uint32_t len);

#endif

