
#include <sys.h>
#include <string.h>
#include <devices.h>
#include "sys_const.h"

#include "dtb.h"
#include "yaffs_guts.h"
#include "yaffs_osglue.h"

#include <elf.h>

//#include "mm_A53.h"

extern void switch_user_asp(struct address_space  *);
extern void serial_puts(char *s);
extern void sync_icache_range(unsigned long start, unsigned long end);
extern void flush_tlb_asid(unsigned long asid);

//extern unsigned long *curr_pgd;

void _exit(int status) {
}

extern unsigned long __bss_start__;
extern unsigned long __bss_end__;

//void set_asid(unsigned int asid);

static unsigned long idle_stack[PAGE_SIZE / sizeof(unsigned long)] __attribute__((aligned(16)));

struct address_space kernel_asp = {
.pgd	= 0,
.id	= 0,
.brk	= 0
};

struct task idle_task = {
        .name       = "idle:000",
        .sp         = (void *)((unsigned long)idle_stack + sizeof(idle_stack)),
        .id         = 256,
        .next       = 0,
        .next2      = 0,
        .state      = 1,
        .prio_flags = 4,
        .estack     = (void *)((unsigned long)idle_stack + sizeof(idle_stack) - 0x800),
        .asp        = &kernel_asp
};

//extern int __usr_main(int argc, char **argv);
//void *usr_init=(void *)0xffff000000400000;
//void *usr_init=(void *)0x400000;

void build_free_page_list(void);

//#define SDRAM_START 0x000000000000000UL



void init_sys_arch(void) {
//	unsigned long int psize;
	parse_dtb(VA_START);
	build_free_page_list();
//	psize=(SDRAM_SIZE+SDRAM_START)-__bss_end__;
//	sys_printf("psize=%x\n",psize);
}

void *sys_sbrk(struct task *t, long int incr) {
	unsigned long int cur=t->asp->brk;
	if (incr<0) {
                sys_printf("sbrk reduce: check for page free\n");
                return 0;
        }
        t->asp->brk+=incr;
        return (void *)cur;
}

int sys_brk(struct task *t, void *nbrk) {
//        if (((unsigned long int)nbrk)<0x01000000) return -1;

        if (t->asp->brk>((unsigned long int)nbrk)) {
                sys_printf("brk reduce: check for page free\n");
                return 0;
        }
        t->asp->brk=((unsigned long int)nbrk);
        return 0;
}

int load_init(struct task *t,unsigned long int *entry_vaddr) {
	unsigned long brk_save;
	unsigned long int brk=0;
	struct address_space *asp_save;

	struct elf_phdr phdr;

	int rc=elf_get_first_phdr("/init",&phdr,entry_vaddr);
	if (rc<0) {
		sys_printf("could not open init\n");
		return -1;
	}

	t->asp->brk=0x0;
	t->asp->mmap_vaddr=USER_MMAP_BASE;
	asp_save=current->asp;
	current->asp=t->asp; 	/* repoint page table directory while loading */
	switch_user_asp(t->asp);

	while(1) {
		if (brk<phdr.p64.p_vaddr+phdr.p64.p_memsz) {
			brk=phdr.p64.p_vaddr+phdr.p64.p_memsz;
			sys_brk(current,(void *)brk);
		}
		if (phdr.p64.p_memsz) {
			sys_lseek(phdr.fd,phdr.p64.p_offset,SEEK_SET);
			DEBUGP(DSYS_LOAD,DLEV_INFO, "load: at %x size %x\n", phdr.p64.p_vaddr, phdr.p64.p_memsz);
			sys_read(phdr.fd,(void *)phdr.p64.p_vaddr,phdr.p64.p_filesz);
		}
		if (phdr.p64.p_memsz-phdr.p64.p_filesz) {
			DEBUGP(DSYS_LOAD,DLEV_INFO, "zero out %d bytes at %x\n",
					phdr.p64.p_memsz-phdr.p64.p_filesz,
					phdr.p64.p_vaddr+phdr.p64.p_memsz);
			memset((void *)phdr.p64.p_vaddr+phdr.p64.p_filesz,0,phdr.p64.p_memsz-phdr.p64.p_filesz);
		}

		rc=elf_get_next_phdr(&phdr);
		if (rc!=1) break;
	}

	elf_close(&phdr);

	current->asp=asp_save; 	/* restore page table direcotry */
	switch_user_asp(current->asp);

	return 0;
}

int load_binary(char *path, unsigned long int *entry_vaddr) {
	struct elf_phdr phdr;
	struct address_space *asp_save;
	unsigned long int *t_pgd;
	unsigned long int brk=0;

	int rc=elf_get_first_phdr(path,&phdr,entry_vaddr);
	if (rc<0) {
		return -1;
	}
	asp_save=get_page();
	t_pgd=(unsigned long int *)get_page();
	memset(t_pgd,0,P_SIZE);

	memcpy(asp_save,current->asp,sizeof(*asp_save));

	current->asp->brk=0x0;
	current->asp->mmap_vaddr=USER_MMAP_BASE;
	current->asp->pgd=t_pgd;

	switch_user_asp(current->asp);
	flush_tlb_asid(current->asp->id); // we are reusing asid from fork

	while(1) {
		if (brk<phdr.p64.p_vaddr+phdr.p64.p_memsz) {
			brk=phdr.p64.p_vaddr+phdr.p64.p_memsz;
			sys_brk(current,(void *)brk);
		}
		if (phdr.p64.p_memsz) {
			int rc;
			rc=sys_lseek(phdr.fd,phdr.p64.p_offset,SEEK_SET);
			if (rc!=phdr.p64.p_offset) {
				sys_printf("load_binary: lseek failed: rc=%d\n",
					rc);
				goto failed;
			}
			DEBUGP(DSYS_LOAD,DLEV_INFO, "load: at %x size %x\n", phdr.p64.p_vaddr, phdr.p64.p_memsz);
	 		rc=sys_read(phdr.fd,(void *)phdr.p64.p_vaddr,phdr.p64.p_filesz);
			if (rc!=phdr.p64.p_filesz) {
				sys_printf("load_binary: read bin failed: rc=%d, wanted=%d\n",
						rc,  phdr.p64.p_filesz);
				goto failed;
			}
			sync_icache_range(phdr.p64.p_vaddr,phdr.p64.p_vaddr+phdr.p64.p_filesz);
		}
		if (phdr.p64.p_memsz-phdr.p64.p_filesz) {
			DEBUGP(DSYS_LOAD,DLEV_INFO, "zero out %d bytes at %x\n",
				phdr.p64.p_memsz-phdr.p64.p_filesz,
				phdr.p64.p_vaddr+phdr.p64.p_memsz);
				memset((void *)phdr.p64.p_vaddr+phdr.p64.p_filesz,0,phdr.p64.p_memsz-phdr.p64.p_filesz);
		}

		rc=elf_get_next_phdr(&phdr);
		if (rc!=1) break;
	}

	elf_close(&phdr);

	free_asp_pages(asp_save);
	put_page(asp_save->pgd);
	put_page(asp_save);

	return 0;

failed:
	free_asp_pages(current->asp);
	flush_tlb_asid(current->asp->id);
	memcpy(current->asp,asp_save,sizeof(*current->asp));
	switch_user_asp(current->asp);
	return -1;

}

void board_reboot(void) {
}
