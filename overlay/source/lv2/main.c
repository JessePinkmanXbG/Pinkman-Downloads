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

/* LoungeDeluxe artwork, pinned to the top right of the screen.
   XeLL's boot text is longer than the screen, so anything printed once
   scrolls away; this redraws the artwork whenever a scroll has moved it.
   It writes straight to the framebuffer the same way libxenon's console
   draws text, since this libxenon has no public pixel function.
   Each piece clears a band above itself, because a scroll leaves the old copy
   there. Skipped on narrow modes (480p) so it can never cover the fuses or
   keys. */
#include <ppc/cache.h>

#define PINNED_CLEAR 32
#define PINNED_GAP 6

struct pinned_ati_info {
	uint32_t unknown1[4];
	uint32_t base;
	uint32_t unknown2[8];
	uint32_t width;
	uint32_t height;
} __attribute__ ((__packed__));

static uint32_t *pin_fb;
static int pin_fb_w, pin_fb_h, pin_ox, pin_oy, pin_vis_w, pin_vis_h;
static int pin_logo_left = -1, pin_logo_top;

static void pinned_setup(void)
{
#ifndef PIN_TEST
	struct pinned_ati_info *ai = (struct pinned_ati_info *)0xec806100ULL;
	pin_fb = (uint32_t *)(long)(ai->base | 0x80000000);
	pin_fb_w = ((ai->width + 31) >> 5) << 5;
	pin_fb_h = ((ai->height + 31) >> 5) << 5;
	pin_ox = pin_oy = 0;
	if (xenos_is_overscan()) {
		pin_ox = ai->width / 28;
		pin_oy = ai->height / 28;
	}
	pin_vis_w = ai->width - pin_ox * 2;
	pin_vis_h = ai->height - pin_oy * 2;
#endif
}

/* same tiled layout libxenon's console uses */
static inline uint32_t *pinned_px(int x, int y)
{
	return pin_fb + ((((y >> 5) * 32 * pin_fb_w + ((x >> 5) << 10)
		+ (x & 3) + ((y & 1) << 2) + (((x & 31) >> 2) << 3) + (((y & 31) >> 1) << 6)) ^ ((y & 8) << 2)));
}

static void blit_pinned(int left, int top, const unsigned char *bits, int w, int h, int stride)
{
	uint32_t bg = console_color[0], fg = console_color[1];
	int x, y;

	for (y = -PINNED_CLEAR; y < h; y++) {
		const unsigned char *row = bits + y * stride;
		int py = pin_oy + top + y;
		if (top + y < 0 || py >= pin_fb_h)
			continue;
		for (x = 0; x < w; x++) {
			int on = y >= 0 && ((row[x >> 3] >> (7 - (x & 7))) & 1);
			*pinned_px(pin_ox + left + x, py) = on ? fg : bg;
		}
	}
}

static void draw_pinned_logo(void)
{
	unsigned int cols, rows;
	int title_top;

	pinned_setup();
	console_get_dimensions(&cols, &rows);
	pin_logo_left = -1;
	if (!pin_fb || cols < 100 || pin_vis_h < PINNED_LOGO_H + PINNED_CLEAR + 32)
		return;

	pin_logo_left = pin_vis_w - PINNED_LOGO_W - 8;
	pin_logo_top = PINNED_CLEAR;
	title_top = PINNED_CLEAR + PINNED_LOGO_H + PINNED_GAP;

	/* title first: its cleared band overlaps the bottom of the drawing,
	   which is then painted over it */
	if (pin_vis_h >= title_top + PINNED_TITLE_H + 32)
		blit_pinned(pin_logo_left + (PINNED_LOGO_W - PINNED_TITLE_W) / 2, title_top,
			pinned_title, PINNED_TITLE_W, PINNED_TITLE_H, PINNED_TITLE_STRIDE);
	blit_pinned(pin_logo_left, pin_logo_top, pinned_logo, PINNED_LOGO_W, PINNED_LOGO_H, PINNED_LOGO_STRIDE);

	memdcbst(pin_fb, pin_fb_w * pin_fb_h * 4);
}

/* true once a scroll has moved the drawing: compares a few rows with what was drawn */
static int pinned_logo_moved(void)
{
	static const int check_rows[] = { 40, 120, 200, 280 };
	uint32_t fg = console_color[1];
	unsigned int i;
	int x;

	if (pin_logo_left < 0)
		return 0;
	for (i = 0; i < sizeof(check_rows) / sizeof(check_rows[0]); i++) {
		int y = check_rows[i];
		const unsigned char *row;
		if (y >= PINNED_LOGO_H)
			continue;
		row = pinned_logo + y * PINNED_LOGO_STRIDE;
		for (x = 0; x < PINNED_LOGO_W; x++) {
			int on = (row[x >> 3] >> (7 - (x & 7))) & 1;
			int lit = *pinned_px(pin_ox + pin_logo_left + x, pin_oy + pin_logo_top + y) == fg;
			if (on != lit)
				return 1;
		}
	}
	return 0;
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
		if (pinned_logo_moved())
			draw_pinned_logo();
		tftp_loop(boot_server_name()); //less likely to find something...
		tftp_loop(fallback_address);
		fileloop();
		
		console_clrline();
	}

	return 0;
}

