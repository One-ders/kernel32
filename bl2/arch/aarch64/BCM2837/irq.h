
extern unsigned int irq_lev;

#define VALID_IRQS      0xffffffff

typedef int (*IRQ_HANDLER)(int irq_num, void *hdata);

void *install_irq_handler(int irq_num, IRQ_HANDLER irq_handler, void *handler_data); // return a handle
int uninstall_irq_handler(void *handle);
