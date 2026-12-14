/* src/main.c - core-installer appliance entry point.
 *
 * M2: Yaru dark theme + static screen mockups (SELECT → CONFIRM →
 * WRITING → DONE|ERROR) on top of the built-in Linux DRM driver (dumb
 * buffers) and evdev input.
 *
 * With LV_USE_OS == LV_OS_NONE the app owns the tick: we install a
 * clock_gettime() based tick callback and drive lv_timer_handler() in a
 * loop, sleeping between iterations.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <lvgl.h>
#include <lvgl/drivers/display/lv_linux_drm.h>
#include <lvgl/drivers/indev/lv_evdev.h>

#include "ui/theme_yaru.h"
#include "ui/app.h"

#include <lvgl/drivers/display/lv_linux_drm.h>

/*---- Tick ------------------------------------------------------------*/

static uint32_t core_tick_get(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/*---- Input -------------------------------------------------------------*/

static void evdev_discovery_cb(lv_indev_t * indev, lv_evdev_type_t type, void * user_data)
{
	(void)user_data;
	LV_LOG_INFO("evdev discovered: type=%d", (int)type);
	app_indev_attached(indev, type);
}

/*---- Display -----------------------------------------------------------*/

static lv_display_t * init_display(void)
{
	char * device = lv_linux_drm_find_device_path();
	if(device == NULL) {
		LV_LOG_ERROR("no DRM device found");
		return NULL;
	}
	LV_LOG_INFO("using DRM device %s", device);

	lv_display_t * disp = lv_linux_drm_create();
	if(disp == NULL) {
		lv_free(device);
		LV_LOG_ERROR("lv_linux_drm_create failed");
		return NULL;
	}

	lv_result_t res = lv_linux_drm_set_file(disp, device, -1);
	lv_free(device);
	if(res != LV_RESULT_OK) {
		lv_display_delete(disp);
		LV_LOG_ERROR("lv_linux_drm_set_file failed");
		return NULL;
	}

	return disp;
}


/*---- Debug: dump the active draw buffer to a PPM -----------------------*/
/* Triggered by CORE_DUMP_PPM=/path env var. Dumps the LVGL render buffer
 * after the first full refresh, bypassing DRM/virtio capture quirks. */
static void dump_draw_buf_ppm(lv_display_t * disp, const char * path)
{
	lv_draw_buf_t * buf = lv_display_get_buf_active(disp);
	if(buf == NULL || buf->data == NULL) {
		LV_LOG_WARN("dump: no active draw buffer");
		return;
	}
	uint32_t w = buf->header.w;
	uint32_t h = buf->header.h;
	uint32_t stride = buf->header.stride;

	FILE * f = fopen(path, "wb");
	if(f == NULL) {
		LV_LOG_ERROR("dump: cannot open %s", path);
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", w, h);
	for(uint32_t y = 0; y < h; y++) {
		uint8_t * row = buf->data + (size_t)y * stride;
		for(uint32_t x = 0; x < w; x++) {
			/* LVGL XRGB8888 in LE memory is [B,G,R,X] at bytes 0,1,2,3
			 * (uint32 = 0xff<<24 | r<<16 | g<<8 | b). */
			uint8_t * p = row + (size_t)x * 4;
			fputc(p[2], f);
			fputc(p[1], f);
			fputc(p[0], f);
		}
	}
	fclose(f);
	LV_LOG_INFO("dump: wrote %s (%ux%u stride=%u)", path, w, h, stride);
}

/*---- main --------------------------------------------------------------*/

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	LV_LOG_INFO("core-installer M2 starting");

	lv_init();
	lv_tick_set_cb(core_tick_get);

	lv_display_t * disp = init_display();
	if(disp == NULL) {
		fprintf(stderr, "FATAL: could not initialise DRM display\n");
		return 1;
	}

	theme_yaru_init(disp);
	app_init(disp);

	lv_evdev_discovery_start(evdev_discovery_cb, NULL);

	/* Test hook: CORE_GOTO_SCREEN=<n> jumps to that screen after startup so the
	 * transition can be captured without input injection. */
	const char * goto_env = getenv("CORE_GOTO_SCREEN");
	int goto_screen = goto_env ? atoi(goto_env) : -1;
	int goto_frame = getenv("CORE_GOTO_FRAME") ? atoi(getenv("CORE_GOTO_FRAME")) : 20;

	/* Test hook: CORE_SELECT_DISK=<n> selects disk n on the SELECT screen
	 * before any screen jump, so the CONFIRM rebuild path can be exercised
	 * without working key injection. */
	const char * sel_env = getenv("CORE_SELECT_DISK");
	int sel_disk = sel_env ? atoi(sel_env) : -1;

	/* Test hook: CORE_START_WRITE=1 begins the install write after startup
	 * (drives the WRITING screen + writer thread without input injection).
	 * Pair with CORE_WRITE_TARGET=/path to write to a scratch file. */
	const char * sw_env = getenv("CORE_START_WRITE");
	int start_write = sw_env ? atoi(sw_env) : 0;

	/* Test hook: CORE_CANCEL_WRITE=1 cancels an in-flight write a few frames
	 * after CORE_START_WRITE, so the cancel/error path can be exercised
	 * without input injection. */
	const char * cw_env = getenv("CORE_CANCEL_WRITE");
	int cancel_write = cw_env ? atoi(cw_env) : 0;

	LV_LOG_WARN("entering main loop");
	const char * dump_path = getenv("CORE_DUMP_PPM");
	/* Dump frame is configurable so a screen reached only after input can be
	 * captured: inject the keys, then let the loop reach this frame. */
	int dump_frame = getenv("CORE_DUMP_FRAME") ? atoi(getenv("CORE_DUMP_FRAME")) : 10;
	int frames = 0;
	for(;;) {
		lv_timer_handler();
		frames++;
		if(sel_disk >= 0 && frames == 5) {
			app_select_disk(sel_disk);
			sel_disk = -1; /* once */
		}
		if(start_write && frames == 8) {
			app_start_write();
			start_write = 0; /* once */
		}
		if(cancel_write && frames == 20) {
			app_request_cancel();
			cancel_write = 0; /* once */
		}
		if(goto_screen >= 0 && frames == goto_frame) {
			app_goto((app_screen_t)goto_screen);
			goto_screen = -1; /* once */
		}
		if(dump_path && frames == dump_frame) {
			dump_draw_buf_ppm(disp, dump_path);
			dump_path = NULL; /* dump once */
		}
		usleep(5000); /* 5 ms */
	}

	return 0;
}