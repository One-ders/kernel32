
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "mycore/sys.h"
#include "mycore/io.h"
#include <mycore/wifi_ioctl.h>

#define C_START 0
#define C_COPY 1
#define C_SKIP 2

int cleanup_data(char *indata, char *outdata, int indata_size) {
	int ix=0;
	int ox=0;
	int state=C_START;
	for(ix=0;ix<indata_size;ix++) {
		char c=indata[ix];
		if (state==C_START) {
			if (c=='#') {
				state=C_SKIP;
			} else if (c=='\n') {
			} else if (c=='\r') {
			} else if (isspace(c)) {
			} else {
				state=C_COPY;
				outdata[ox++]=c;
			}
		} else if (state==C_COPY) {
			if (c=='#') {
				state=C_SKIP;
				outdata[ox++]=0;
			} else if (c=='\n') {
				state=C_START;
				outdata[ox++]=0;
			} else if (c=='\r') {
				state=C_START;
			} else if (isspace(c)) {
			} else {
				outdata[ox++]=c;
			}
		} else {
			if (c=='\n') {
				state=C_START;
			} else if (c=='\r') {
				state=C_START;
			}
		}
	}

	return ox;
}

static char *format_macstr(unsigned char *macaddr, char *buf) {
	sprintf(buf,"%02x:%02x:%02x:%02x:%02x:%02x",
		macaddr[0],macaddr[1],macaddr[2],
		macaddr[3],macaddr[4],macaddr[5]);
	return buf;
}

int main(int argc, char **argv) {
	char	*path;
	int	fd1,fd2,fd3;
	int	rc;
	size_t	bin_file_sz;
	size_t  nvram_file_sz;
	struct stat sb;
	struct wifi_fw_blob fw_blb;
	unsigned char *dataptr;
	unsigned char *cleandataptr;
	int	len;
	int	i;
	int	words;
	unsigned char mac_addr[6];

	if (argc!=3) {
		fprintf(stderr,"load_wifi needs 2 arguments, bin file and nvram file\n");
		return -1;
	}


	fd1=open(argv[1], O_RDONLY);
	if(!fd1) {
		fprintf(stderr,"\ncould not open %s\n",argv[1]);
		return -1;
	}

	rc=fstat(fd1,&sb);
	if (rc<0) {
		fprintf(stderr,"\ncould not stat %s\n",argv[1]);
		return -1;
	}

	bin_file_sz=sb.st_size;

	fd2=open(argv[2], O_RDONLY);
	if(!fd2) {
		fprintf(stderr,"\ncould not open %s\n",argv[2]);
		return -1;
	}

	rc=fstat(fd2,&sb);
	if (rc<0) {
		fprintf(stderr,"\ncould not stat %s\n",argv[2]);
		return -1;
	}
	nvram_file_sz=sb.st_size;

	fd3=io_open("sdio_wifi");
	if(!fd3) {
		fprintf(stderr,"\ncould not sdio_wifi driver\n");
		return -1;
	}

#if 0
	rc=io_control(fd3, WIFI_IOCTL_RESET,0,0);
	if (rc<0) {
		fprintf(stderr,"\nFailed to reset chip\n");
		return -1;
	}
#endif

	fw_blb.len=(bin_file_sz+3)&(~3U);
	dataptr=malloc(fw_blb.len);
	memset(dataptr,0,fw_blb.len);
	rc=read(fd1,dataptr,bin_file_sz);
	if (rc!=bin_file_sz) {
		fprintf(stderr,"\nFailed to read fw bin\n");
		return -1;
	}

	fw_blb.data=dataptr;
	rc=io_control(fd3, WIFI_IOCTL_LOAD_FW, &fw_blb, sizeof(fw_blb));
	if (rc<0) {
		fprintf(stderr, "\nFailed to load fw\n");
		free(dataptr);
		return -1;
	}
	free(dataptr);

	/* send up nvram data */
	len=((nvram_file_sz+3)&(~3U))+4;
        dataptr=malloc(len);
        cleandataptr=malloc(len);
        memset(dataptr,0,len);
	memset(cleandataptr,0,len);
	rc=read(fd2,dataptr,nvram_file_sz);
	if (rc!=nvram_file_sz) {
		fprintf(stderr,"\nFailed to read nvram, rc=%d\n",rc);
		return -1;
	}

	rc=cleanup_data(dataptr,cleandataptr,nvram_file_sz);

	if (rc<0) {
		return -1;
	}

	rc=(rc+3)&(~3U);
	words=rc/4;
	*(uint32_t *)&cleandataptr[rc]=words|(~words<<16);
	fw_blb.data=cleandataptr;
	fw_blb.len=rc+4;

	rc=io_control(fd3, WIFI_IOCTL_LOAD_NVRAM, &fw_blb, sizeof(fw_blb));
	if (rc<0) {
		fprintf(stderr, "\nFailed to load nvram\n");
		return -1;
	}

	rc = io_control(fd3, WIFI_IOCTL_BOOT_CORE, 0, 0);
	if (rc < 0) {
		fprintf(stderr, "\nFailed to boot WiFi core\n");
		return -1;
	}

	fprintf(stderr,"All files opened, sizeof bin_file %d bytes, size of nvram_file %d bytes\n",
					bin_file_sz, nvram_file_sz);

	rc = io_control(fd3, WIFI_IOCTL_GET_MAC, mac_addr, sizeof(mac_addr));
	if (rc==0) {
		char buf[24];
		printf("mac addr is: %s\n", format_macstr(mac_addr,buf));
	} else {
		fprintf(stderr, "failed to get mac address\n");
	}

	return 0;
}
