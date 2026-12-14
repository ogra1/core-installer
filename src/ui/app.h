/* app.h - core-installer UI state machine and screens (M2 mockups).
 *
 * State machine per DESIGN.md §5.1:
 *   SELECT → CONFIRM → WRITING → DONE | ERROR
 * M2 renders static mockups of each screen; real data/writer logic lands
 * in M3/M4.
 */

#ifndef APP_H
#define APP_H

#include <lvgl.h>

typedef enum {
	SCREEN_SELECT,   /* welcome + target disk list */
	SCREEN_CONFIRM,  /* destructive confirmation dialog */
	SCREEN_WRITING,  /* progress bar */
	SCREEN_VERIFY,   /* post-write verify progress bar */
	SCREEN_DONE,     /* success */
	SCREEN_ERROR,    /* failure */
} app_screen_t;

/** Build all screens and load the initial one. Call after theme init. */
void app_init(lv_display_t * disp);

/** Switch to a screen (with a slide animation). */
void app_goto(app_screen_t screen);

/** Wire a discovered input device: assign cursor (pointer) or focus group
 *  (keypad). Call from the evdev discovery callback. */
void app_indev_attached(lv_indev_t * indev, lv_evdev_type_t type);

/** Select disk index `idx` on the SELECT screen (updates the checked row and
 *  g_selected_disk). Test hook helper; no-op if out of range. */
void app_select_disk(int idx);

/** Begin the install write: switch to the WRITING screen and start the writer
 *  worker thread. No-op if a write is already running or no source was found.
 *  Called by the CONFIRM screen's Install button (and by the CORE_START_WRITE
 *  test hook). */
void app_start_write(void);

/** Request cancellation of an in-flight write (the writer checks the flag
 *  between chunks). Called by the WRITING screen's Cancel button (and ESC),
 *  and by the CORE_CANCEL_WRITE test hook. */
void app_request_cancel(void);

#endif /*APP_H*/