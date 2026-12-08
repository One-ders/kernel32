#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>

struct blk_hdr {
	size_t	size;
	struct blk_hdr *next;
	int	free;
	int 	pad0;
	size_t	pad1
};

static struct blk_hdr *head = NULL;

static void *sys_sbrk_inc(size_t inc) {
    unsigned long cur = (unsigned long int)sbrk(0);
    if (inc == 0) return (void *)cur;
    unsigned long next = (cur + inc + 15UL) & ~15UL; /* 16-byte aligned för AArch64 */
    if (brk((void *)next) < 0) return (void *)-1;
    return (void *)cur;
}

void *malloc(size_t size) {
    if (size == 0) return NULL;
    size = (size + 15UL) & ~15UL; /* 16-byte alignment */

    struct blk_hdr *curr = head, *last = NULL;
    while (curr) {
        if (curr->free && curr->size >= size) {
            curr->free = 0;
            return (void *)(curr + 1);
        }
        last = curr;
        curr = curr->next;
    }

    size_t total = sizeof(struct blk_hdr) + size;
    struct blk_hdr *blk = (struct blk_hdr *)sys_sbrk_inc(total);
    if (blk == (void *)-1) return NULL;

    blk->size = size;
    blk->free = 0;
    blk->next = NULL;
    if (last) last->next = blk;
    else head = blk;

    return (void *)(blk + 1);
}

void free(void *ptr) {
    if (!ptr) return;
    struct blk_hdr *blk = ((struct blk_hdr *)ptr) - 1;
    blk->free = 1;
}

void *calloc(size_t nmemb, size_t size) {
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }
    struct blk_hdr *blk = ((struct blk_hdr *)ptr) - 1;
    if (blk->size >= size) return ptr;
    void *newp = malloc(size);
    if (newp) {
        memcpy(newp, ptr, blk->size);
        free(ptr);
    }
    return newp;
}

