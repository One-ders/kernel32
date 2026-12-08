
USR_LIB=$(OBJ)/usr/syslib

all: $(USR_LIB) $(USR_LIB)/start.o $(USR_LIB)/c_start.o $(USR_LIB)/syscall_lib.o $(USR_LIB)/mem.o

$(USR_LIB):
	mkdir -p $@

$(USR_LIB)/syscall_lib.o: $(USR_LIB)/aarch64/syscall_lib.o
	cp $^ $@

$(USR_LIB)/start.o: $(USR_LIB)/aarch64/start.o
	cp $^ $@

$(USR_LIB)/c_start.o: $(USR_LIB)/aarch64/c_start.o
	cp $^ $@

$(USR_LIB)/mem.o: $(USR_LIB)/aarch64/mem.o
	cp $^ $@

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: %.S
	$(CC) $(CFLAGS) -c -o $@ $<


clean:
	rm -rf *.o
