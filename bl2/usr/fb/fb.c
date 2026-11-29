#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "mycore/sys.h"
#include "mycore/io.h"
#include <mycore/fb.h>

static struct fb_fix_screeninfo finfo;
static struct fb_var_screeninfo vinfo;
static unsigned char *fbp;

static int clearScreen() {
	int x=0,y=0;
	int location=0;
        x = 0; y = 0;
	for (y = 0; y < 272; y++) {
		for (x = 0; x < 480; x++) {
			location =
			(x+0) * (vinfo.bits_per_pixel/8) +
			(y+0) * finfo.line_length;

			fbp[location]=0;
			fbp[location+1]=0;
			fbp[location+2]=0;
			fbp[location+3]=0;
                }
        }

	return 0;
}

int main(int argc, char **argv) {
	int opt;
	int i=0;
	int cs=0;
	char *fname;

	int fb_fd;
	int fd;
	unsigned int screensize;

	setlinebuf(stdout);

#if 0
	printf("in main, got %d args, address of argv is %x\n", argc, argv);

	while(i<argc) {
		printf("%d: %s\n", i, argv[i]);
		i++;
	}
#endif

	while((opt=getopt(argc,argv, "c"))!=-1) {
		switch(opt) {
		case 'c':
			cs=1;
			break;
		default:
			fflush(stdout);
			printf("bad opt %x\n",opt);
			exit(-1);
		}
	}

	if ((argc-optind)>1) {
		printf("usage: fb [-c] [fname]\n");
		fflush(stdout);
		exit(-1);
	}

	fname=argv[optind];

	if (fname) {
		printf("filename is %s\n",fname);
	}

	fb_fd=io_open("fb0");

	if (fb_fd<0) {
		printf("could not open fb\n");
		exit(1);
	}

	if (io_control(fb_fd, FBIOGET_FSCREENINFO, &finfo,sizeof(finfo)) < 0) {
		printf("could not get fscreeninfo\n");
		exit(1);
	}

	if (io_control(fb_fd,FBIOGET_VSCREENINFO, &vinfo,sizeof(vinfo)) < 0) {
		printf("could not get vscreeninfo\n");
		exit(1);
	}

	screensize = vinfo.xres_virtual * vinfo.yres_virtual * (vinfo.bits_per_pixel / 8);

	fbp=(char *)io_mmap(0,screensize, PROT_READ|PROT_WRITE, MAP_SHARED, fb_fd, 0);

	if (!fbp) {
		printf("fb.c io_mmap failed returned 0\n");
		exit(1);
	}

	if (cs) {
		clearScreen();
	}

	if (fname) {
		int offs=0;
		unsigned int buf[1024];
		int need_conv=(vinfo.bits_per_pixel==32) &&
				(vinfo.red.offset !=16 ||
				vinfo.green.offset != 8 ||
				vinfo.blue.offset != 0);

		fd=open(fname,O_RDONLY);

		if (fd<0) {
			printf("could not open file: %s\n", fname);
			goto out;
		}

		while(1) {
			int rc=read(fd,need_conv?(void *)buf:(void *)fbp+offs,4096);
			if (rc!=4096) {
				break;
			}
			if (need_conv) {
				int pixels = rc / 4;
				unsigned int *dst = (unsigned int *)(fbp + offs);
				for (int p = 0; p < pixels; p++) {
					unsigned int px = buf[p];
					unsigned int a = (px >> 24) & 0xFF;
					unsigned int r = (px >> 16) & 0xFF;
					unsigned int g = (px >> 8)  & 0xFF;
					unsigned int b =  px        & 0xFF;

					dst[p] = (a << vinfo.transp.offset) |
					         (r << vinfo.red.offset)    |
					         (g << vinfo.green.offset)  |
					         (b << vinfo.blue.offset);
				}
			}

			offs+=4096;
		}
	}

out:
	io_munmap(fbp,screensize);
	return 0;
}
