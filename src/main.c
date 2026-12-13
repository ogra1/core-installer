/* src/main.c - core-installer M1 smoke test
 *
 * Minimal LVGL application on top of the built-in Linux DRM driver
 * (dumb buffers) and evdev input. Renders a Yaru-dark styled label so we
 * can verify the whole toolchain (CMake -> LVGL -> DRM -> framebuffer)
 * inside the test VM before any real installer UI exists.
 *
 * With LV_USE_OS == LV_OS_NONE the app owns the tick: we install a
 * clock_gettime() based tick callback and drive lv_timer_handler() in a
 * loop, sleeping between iterations.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <lvgl.h>
#include <lvgl/drivers/display/lv_linux_drm.h>
#include <lvgl/drivers/indev/lv_evdev.h>

/*---- Tick ------------------------------------------------------------*/

static uint32_t core_tick_get(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/*---- Yaru-dark palette (matches docs/DESIGN.md) -----------------------*/

#define COL_BG          lv_color_hex(0x2c2c2c)
#define COL_BASE        lv_color_hex(0x272727)
#define COL_FG          lv_color_hex(0xf7f7f7)
#define COL_ACCENT      lv_color_hex(0xe95420)
#define COL_BORDER      lv_color_hex(0x181818)

/*---- UI ----------------------------------------------------------------*/

static void build_ui(void)
{
	lv_obj_t * scr = lv_screen_active();
	lv_obj_set_style_bg_color(scr, COL_BG, 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

	/* Centred card on the base colour. */
	lv_obj_t * card = lv_obj_create(scr);
	lv_obj_set_size(card, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_center(card);
	lv_obj_set_style_bg_color(card, COL_BASE, 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(card, COL_BORDER, 0);
	lv_obj_set_style_border_width(card, 1, 0);
	lv_obj_set_style_radius(card, 8, 0);
	lv_obj_set_style_pad_all(card, 32, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

	lv_obj_t * title = lv_label_create(card);
	lv_label_set_text(title, LV_SYMBOL_DRIVE " core-installer");
	lv_obj_set_style_text_color(title, COL_FG, 0);
	/* Use the default builtin font (montserrat_14) for M1; the Ubuntu
	 * font pipeline lands in M2. */

	lv_obj_t * sub = lv_label_create(card);
	lv_label_set_text(sub, "M1 smoke test - DRM dumb buffers + evdev");
	lv_obj_set_style_text_color(sub, COL_ACCENT, 0);

	lv_obj_t * hint = lv_label_create(card);
	lv_label_set_text(hint, "Move the mouse / tap the screen");
	lv_obj_set_style_text_color(hint, COL_FG, 0);
	lv_obj_set_style_text_opa(hint, LV_OPA_60, 0);
}

/*---- Input -------------------------------------------------------------*/

/* evdev discovery creates an indev per device as they appear. */
static void evdev_discovery_cb(lv_indev_t * indev, lv_evdev_type_t type, void * user_data)
{
	(void)indev;
	(void)user_data;
	LV_LOG_INFO("evdev discovered (type=%d)", (int)type);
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

/*---- main --------------------------------------------------------------*/

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	LV_LOG_INFO("core-installer M1 starting");

	lv_init();
	lv_tick_set_cb(core_tick_get);

	if(init_display() == NULL) {
		fprintf(stderr, "FATAL: could not initialise DRM display\n");
		return 1;
	}

	lv_evdev_discovery_start(evdev_discovery_cb, NULL);

	build_ui();

	LV_LOG_INFO("entering main loop");
	for(;;) {
		lv_timer_handler();
		usleep(5000); /* 5 ms */
	}

	return 0;
}