#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <debug.h>
#include <xenos/xenos.h>
#include <console/console.h>
#include <time/time.h>
#include <ppc/timebase.h>
#include <usb/usbmain.h>
#include <sys/iosupport.h>
#include <ppc/register.h>
#include <xenon_nand/xenon_sfcx.h>
#include <xenon_nand/xenon_config.h>
#include <xenon_soc/xenon_secotp.h>
#include <xenon_soc/xenon_power.h>
#include <xenon_soc/xenon_io.h>
#include <xenon_sound/sound.h>
#include <xenon_smc/xenon_smc.h>
#include <xenon_smc/xenon_gpio.h>
#include <xb360/xb360.h>
#include <network/network.h>
#include <httpd/httpd.h>
#include <diskio/ata.h>
#include <elf/elf.h>
#include <version.h>
#include <byteswap.h>

#include "asciiart.h"
#include "config.h"
#include "file.h"
#include "tftp/tftp.h"

#include "log.h"

void do_asciiart()
{
	char *p = asciiart;
	while (*p)
		console_putch(*p++);
	printf(asciitail);
}

void dumpana() {
	int i;
	for (i = 0; i < 0x100; ++i)
	{
		uint32_t v;
		xenon_smc_ana_read(i, &v);
		printf("0x%08x, ", (unsigned int)v);
		if ((i&0x7)==0x7)
			printf(" // %02x\n", (unsigned int)(i &~0x7));
	}
}

/* Redraws the artwork in the top right corner. XeLL's boot text is longer
   than the screen, so anything printed once scrolls away; this puts it back.
   Each piece also clears a band above itself, because a scroll leaves the old
   copy there. Skipped on narrow modes (480p) so it can never cover the fuses
   or keys. */
#define PINNED_CLEAR 32
#define PINNED_GAP 6
static int pinned_logo_last_y = -1;

static void blit_pinned(int left, int top, const unsigned char *bits, int w, int h, int stride)
{
	unsigned int bg = console_color[0], fg = console_color[1];
	int x, y;

	for (y = -PINNED_CLEAR; y < h; y++) {
		const unsigned char *row = bits + y * stride;
		if (top + y < 0)
			continue;
		for (x = 0; x < w; x++) {
			int on = y >= 0 && ((row[x >> 3] >> (7 - (x & 7))) & 1);
			unsigned int c = on ? fg : bg;
			console_pset(left + x, top + y, (c >> 8) & 0xff, (c >> 16) & 0xff, (c >> 24) & 0xff);
		}
	}
}

static void draw_pinned_logo(void)
{
	unsigned int width, height;
	int cursor_x = console_get_cursor_x();
	int cursor_y = console_get_cursor_y();
	int logo_left, title_top;

	console_get_dimensions(&width, &height);
	pinned_logo_last_y = cursor_y;
	if (width < 100 || (int)height * 16 < PINNED_LOGO_H + PINNED_CLEAR + 32)
		return;

	logo_left = (int)width * 8 - PINNED_LOGO_W - 8;
	title_top = PINNED_CLEAR + PINNED_LOGO_H + PINNED_GAP;

	/* title first: its cleared band overlaps the bottom of the drawing,
	   which is then painted over it */
	if ((int)height * 16 >= title_top + PINNED_TITLE_H + 32)
		blit_pinned(logo_left + (PINNED_LOGO_W - PINNED_TITLE_W) / 2, title_top,
			pinned_title, PINNED_TITLE_W, PINNED_TITLE_H, PINNED_TITLE_STRIDE);
	blit_pinned(logo_left, PINNED_CLEAR, pinned_logo, PINNED_LOGO_W, PINNED_LOGO_H, PINNED_LOGO_STRIDE);

	/* console_putch flushes the framebuffer to the screen */
	console_set_cursor(width - 2, 0);
	console_putch(' ');
	console_set_cursor(cursor_x, cursor_y);
}

char FUSES[350]; /* this string stores the ascii dump of the fuses */

unsigned char stacks[6][0x10000];

void reset_timebase_task()
{
	mtspr(284,0); // TBLW
	mtspr(285,0); // TBUW
	mtspr(284,0);
}

void synchronize_timebases()
{
	xenon_thread_startup();
	
	std((void*)0x200611a0,0); // stop timebase
	
	int i;
	for(i=1;i<6;++i){
		xenon_run_thread_task(i,&stacks[i][0xff00],(void *)reset_timebase_task);
		while(xenon_is_thread_task_running(i));
	}
	
	reset_timebase_task(); // don't forget thread 0
			
	std((void*)0x200611a0,0x1ff); // restart timebase
}
	
int main(){
	LogInit();
	int i;

	printf("ANA Dump before Init:\n");
	dumpana();

	// linux needs this
	synchronize_timebases();
	
	// irqs preinit (SMC related)
	*(volatile uint32_t*)0xea00106c = 0x1000000;
	*(volatile uint32_t*)0xea001064 = 0x10;
	*(volatile uint32_t*)0xea00105c = 0xc000000;

	xenon_smc_start_bootanim();

	// flush console after each outputted char
	setbuf(stdout,NULL);

	xenos_init(VIDEO_MODE_AUTO);

	printf("ANA Dump after Init:\n");
	dumpana();

#ifdef SWIZZY_THEME
	console_set_colors(CONSOLE_COLOR_BLACK,CONSOLE_COLOR_ORANGE); // Orange text on black bg
#elif defined XTUDO_THEME
	console_set_colors(CONSOLE_COLOR_BLACK,CONSOLE_COLOR_PINK); // Pink text on black bg
#elif defined DEFAULT_THEME
	console_set_colors(CONSOLE_COLOR_BLACK,CONSOLE_COLOR_ORANGE); // Orange text on black bg
#else
	console_set_colors(CONSOLE_COLOR_BLACK,CONSOLE_COLOR_GREEN); // Green text on black bg
#endif
	console_init();

	printf("\nXeLL - Xenon linux loader second stage " LONGVERSION "\n");
    printf("\nBuilt with GCC " GCC_VERSION " and Binutils " BINUTILS_VERSION " \n");
	do_asciiart();
	draw_pinned_logo();

	//delay(3); //give the user a chance to see our splash screen <- network init should last long enough...
	
	xenon_sound_init();

	xenon_make_it_faster(XENON_SPEED_FULL);
	if (xenon_get_console_type() != REV_CORONA_PHISON) //Not needed for MMC type of consoles! ;)
	{
		printf(" * nand init\n");
		sfcx_init();
		if (sfc.initialized != SFCX_INITIALIZED)
		{
			printf(" ! sfcx initialization failure\n");
			printf(" ! nand related features will not be available\n");
			delay(5);
		}
	}

	xenon_config_init();

#ifndef NO_NETWORKING

	printf(" * network init\n");
	network_init();

	printf(" * starting httpd server...");
	httpd_start();
	printf("success\n");

#endif

	printf(" * usb init\n");
	usb_init();
	usb_do_poll();

	// FIXME: Not initializing these devices here causes an interrupt storm in
	// linux.
	printf(" * sata hdd init\n");
	xenon_ata_init();

#ifndef NO_DVD
	printf(" * sata dvd init\n");
	xenon_atapi_init();
#endif

	mount_all_devices();
	
	/*int device_list_size = */ // findDevices();

	/* display some cpu info */
	printf(" * CPU PVR: %08x\n", mfspr(287));

#ifndef NO_PRINT_CONFIG
	printf(" * FUSES - write them down and keep them safe:\n");
	char *fusestr = FUSES;
	for (i=0; i<12; ++i){
		u64 line;
		unsigned int hi,lo;

		line=xenon_secotp_read_line(i);
		hi=line>>32;
		lo=line&0xffffffff;

		fusestr += sprintf(fusestr, "fuseset %02d: %08x%08x\n", i, hi, lo);
	}
	printf(FUSES);

	draw_pinned_logo();
	print_cpu_dvd_keys();
	network_print_config();
#endif
	/* Stop logging and save it to first USB Device found that is writeable */
	LogDeInit();
	//extern char device_list[STD_MAX][10];

	//for (i = 0; i < device_list_size; i++)
	//{
	//	if (strncmp(device_list[i], "ud", 2) == 0)
	//	{
	//		char tmp[STD_MAX + 8];
	//		sprintf(tmp, "%sxell.log", device_list[i]);
	//		if (LogWriteFile(tmp) == 0)
	//			i = device_list_size;
	//	}
	//}
	
	// mount_all_devices();
	ip_addr_t fallback_address;
	ip4_addr_set_u32(&fallback_address, 0xC0A8015A); // 192.168.1.90

	printf("\n * Looking for files on TFTP...\n\n");
	draw_pinned_logo();
	for(;;){
		if (console_get_cursor_y() != pinned_logo_last_y)
			draw_pinned_logo();
		tftp_loop(boot_server_name()); //less likely to find something...
		tftp_loop(fallback_address);
		fileloop();
		
		console_clrline();
	}

	return 0;
}

