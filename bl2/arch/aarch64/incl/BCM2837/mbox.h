#ifndef _BCM2837_MBOX_H
#define _BCM2837_MBOX_H

#include <stdint.h>

#define MBOX_CH_PROP            8
#define MBOX_REQUEST            0x00000000
#define MBOX_RESPONSE           0x80000000
#define MBOX_TAG_LAST           0x00000000

/* Klock- och GPIO-expander-taggar för SDHCI / WiFi */
#define MBOX_TAG_GET_CLOCK_RATE 0x00030002
#define MBOX_TAG_SET_CLOCK_RATE 0x00038002
#define MBOX_TAG_SET_GPIO_STATE 0x00038041

#define MBOX_CLOCK_ID_EMMC      1
#define MBOX_CLOCK_ID_UART      2
#define MBOX_CLOCK_ID_ARM       3
#define MBOX_CLOCK_ID_CORE      4

#define EXP_GPIO_BT_ON          128
#define EXP_GPIO_WL_ON          130

extern volatile uint32_t __attribute__((aligned(16))) mbox[36];

int mbox_call(uint8_t channel);
uint32_t mbox_get_clock_rate(uint32_t clock_id);
int mbox_set_exp_gpio(uint32_t pin, uint32_t state);

#endif

