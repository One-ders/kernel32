

all: $(OBJ)/lib $(OBJ)/lib/BCM2837.o


$(OBJ)/lib:
	mkdir $@

$(OBJ)/lib/BCM2837.o: BCM2837.o
	cp $^ $@

BCM2837.o: exc.o uart1.o arch_start.o irq.o sys_timer.o ramnand.o sdhost.o gpio.o rpi_fb_drv.o mbox.o emmc.o bcm43438.o
	$(CC) $(LDFLAGS) -r -nostdlib -o $@ $^

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: %.s
	$(CC) $(CFLAGS) -c -o $@ $<
