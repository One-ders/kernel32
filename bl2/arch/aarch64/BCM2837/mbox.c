#include "io.h"
#include "sys.h"
#include "mbox.h"

#define MMIO_BASE       (VA_START + 0x3F000000UL)
#define MBOX_BASE       (MMIO_BASE + 0xB880UL)
#define MBOX_READ       ((volatile uint32_t *)(MBOX_BASE + 0x00))
#define MBOX_STATUS     ((volatile uint32_t *)(MBOX_BASE + 0x18))
#define MBOX_WRITE      ((volatile uint32_t *)(MBOX_BASE + 0x20))

#define MBOX_FULL       0x80000000
#define MBOX_EMPTY      0x40000000

volatile uint32_t __attribute__((aligned(16))) mbox[36];

static inline void mbox_cache_sync(void) {
	uintptr_t start = (uintptr_t)&mbox & ~63UL;
	uintptr_t end   = ((uintptr_t)&mbox + sizeof(mbox) + 63UL) & ~63UL;
	for (uintptr_t addr = start; addr < end; addr += 64) {
		asm volatile("dc civac, %0" :: "r"(addr) : "memory");
	}
	asm volatile("dsb sy" ::: "memory");
}

int mbox_call(uint8_t channel) {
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

uint32_t mbox_get_clock_rate(uint32_t clock_id) {
	mbox[0] = 8 * 4;
	mbox[1] = MBOX_REQUEST;
	mbox[2] = MBOX_TAG_GET_CLOCK_RATE;
	mbox[3] = 8;
	mbox[4] = 4;
	mbox[5] = clock_id;
	mbox[6] = 0;
	mbox[7] = MBOX_TAG_LAST;

	if (!mbox_call(MBOX_CH_PROP)) return 0;
	return mbox[6];
}

int mbox_set_exp_gpio(uint32_t pin, uint32_t state) {
	mbox[0] = 8 * 4;
	mbox[1] = MBOX_REQUEST;
	mbox[2] = MBOX_TAG_SET_GPIO_STATE;
	mbox[3] = 8;
	mbox[4] = 8;
	mbox[5] = pin;
	mbox[6] = state;
	mbox[7] = MBOX_TAG_LAST;

	return mbox_call(MBOX_CH_PROP) ? 0 : -1;
}

