#ifndef _WIFI_IOCTL_H
#define _WIFI_IOCTL_H

#define WIFI_IOCTL_RESET        0x5700
#define WIFI_IOCTL_LOAD_FW      0x5701
#define WIFI_IOCTL_LOAD_NVRAM   0x5702
#define WIFI_IOCTL_BOOT_CORE    0x5703
#define WIFI_IOCTL_GET_MAC 	0x5704

struct wifi_fw_blob {
	const void *data;
	unsigned int len;
};

#endif
