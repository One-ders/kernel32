//#include <regdef.h>
//#include <frame.h>
#include <irq.h>
#include <devices.h>
#include <io.h>
#include <sys.h>

int ffs(int i);

struct IH_DATA {
	int		irq;
	IRQ_HANDLER handler;
	void		*h_data;
	struct IH_DATA	*next;
};

struct IH_DATA *free_list;

struct IH_DATA *irq_list[64];

static struct IH_DATA handlers[64];

static unsigned int installed_mask;

static const unsigned int p1vmask=0x2000020a;
static const unsigned int p2vmask=0x42ff6800;

void irq_vector_init();

void init_irq(void) {
	int i;
	free_list=&handlers[0];
	for(i=1;i<64;i++) {
		handlers[i].next=free_list;
		free_list=&handlers[i];
	}

	irq_vector_init();
}

struct IH_DATA *get_ih() {
	struct IH_DATA *tmp=free_list;
	free_list=free_list->next;
	tmp->next=0;
	return tmp;
}

void put_ih(struct IH_DATA *ih) {
	ih->next=free_list;
	free_list=ih;
}

void *install_irq_handler(int irq_num,
			IRQ_HANDLER irq_handler,
			void *handler_data) {
	struct IRQ_CTRL *irq_ctrl=IRQ_CTRL_BASE;

	if (irq_num<32) {
		if (!((1<<irq_num)&p1vmask)) {
			sys_printf("someone installing invalid irq handler\n");
			return NULL;
		}
	} else if (irq_num<64) {
		if (!((1<<(irq_num-32))&p2vmask)) {
			sys_printf("someone installing invalid irq handler\n");
			return NULL;
		}
	} else {
		sys_printf("someone installing invalid irq handler\n");
		return NULL;
	}

	if (irq_handler) {
		struct IH_DATA *ih=get_ih();
		ih->irq=irq_num;
		ih->handler=irq_handler;
		ih->h_data=handler_data;
		ih->next=irq_list[irq_num];
		irq_list[irq_num]=ih;
		if (irq_num<32) {
			irq_ctrl->enable_1|=(1<<irq_num);
		} else {
			irq_ctrl->enable_2|=(1<<(irq_num-32));
		}
		return ih;
	}
	return NULL;
}

int uninstall_irq_handler(void *ih_v) {
	struct IRQ_CTRL *irq_ctrl=IRQ_CTRL_BASE;
	struct IH_DATA *ih=(struct IH_DATA *)ih_v;
	unsigned int irq=ih->irq;
	struct IH_DATA *ih_iterator=irq_list[irq];
	struct IH_DATA **ih_prev=&irq_list[irq];

	while(ih_iterator) {
		ih_iterator=ih_iterator->next;
		if (ih_iterator->irq==irq) {
			*ih_prev=ih_iterator->next;
			ih_iterator->next=0;
			put_ih(ih_iterator);
			break;
		}
		ih_prev=&ih_iterator->next;
		ih_iterator=ih_iterator->next;
	}

	if (!irq_list[irq]) {
		if (irq<32) {
			irq_ctrl->disable_1|=(1<<irq);
		} else {
			irq_ctrl->disable_2|=(1<<(irq-32));
		}
	}

	return 0;
}

void irq_dispatch(void *sp) {
	struct IRQ_CTRL *irq_ctrl=IRQ_CTRL_BASE;
	struct fullframe *ff=(struct fullframe *)sp;
	unsigned int p1=irq_ctrl->pending_1&p1vmask;
	unsigned int p2=irq_ctrl->pending_2&p2vmask;
	unsigned int pos;

#if 0
	if (irq_ctrl->pending_basic) {
		sys_printf("pending basic=%x\n",irq_ctrl->pending_basic);
	}
#endif
	while(pos=ffs(p1)) {
		unsigned int irq=pos-1;
		struct IH_DATA *ihp=irq_list[irq];
		p1&=~(1<<(pos-1));
		while(ihp) {
			if (ihp->handler) {
				ihp->handler(irq,ihp->h_data);
			} else {
				sys_printf("unhandled irq: %d\n",irq);
			}
			ihp=ihp->next;
		}
	}
	while(pos=ffs(p2)) {
		unsigned int irq=pos-1+32;
		struct IH_DATA *ihp=irq_list[irq];
		p2&=~(1<<(pos-1));
		while(ihp) {
			if (ihp->handler) {
				ihp->handler(irq,ihp->h_data);
			} else {
				sys_printf("unhandled irq: %d\n",irq);
			}
			ihp=ihp->next;
		}
	}
	disable_interrupts();
}

void wait_irq(void) {
	asm volatile ("wfi\t\n\t"
			: : );
}

