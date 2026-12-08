

all: $(OBJ)/usr/load_wifi $(OBJ)/usr/load_wifi/load_wifi

$(OBJ)/usr/load_wifi:
	mkdir $@

$(OBJ)/usr/load_wifi/load_wifi: $(OBJ)/usr/load_wifi/load_wifi.o
	$(LD) -o $@ $(LDFLAGS) $^ $(LDLIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: %.S
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -rf ls *.o



test: load_wifi.o
	gcc -o $@ $^
