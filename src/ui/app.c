/* app.c - core-installer UI state machine and screens.
 *
 * The installer screens per DESIGN.md §5.1, styled with the Yaru dark theme.
 * Buttons navigate between screens so the whole flow can be clicked through.
 */

#include "app.h"
#include "theme_yaru.h"
#include "assets/icons.h"
#include "disks.h"
#include "source.h"
#include "writer.h"

/* Wallpaper is generated separately (too large for icons.c); declared
 * here so regenerating icons.h never clobbers the declaration. */
extern const lv_image_dsc_t img_wallpaper;
extern const lv_image_dsc_t img_arrow_shadow;
extern const lv_image_dsc_t img_ubuntu_logo;

#include <lvgl/indev/lv_indev.h>
#include <lvgl/core/lv_group.h>
#include <lvgl/misc/lv_async.h>
#include <linux/input.h>  /* KEY_SPACE, for Space-activates-like-Enter */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>      /* sync() */
#include <sys/reboot.h>  /* reboot(), RB_AUTOBOOT */

/*---- Decision A: source-image discovery state -------------------------- */
static core_source_t g_source;            /* discovered install source image */
static bool g_source_found = false;       /* whether discovery succeeded */
/* Retry discovery: on real hardware (especially UAS USB sticks) the source
 * partition may not be ready when app_init runs. An lv_timer retries every
 * 500 ms for up to ~15 s, updating the UI as soon as the image appears. */
static lv_obj_t * g_source_label = NULL;  /* SELECT-screen source info label */
static lv_obj_t * g_writing_label = NULL; /* WRITING-screen source name label */
static lv_timer_t * g_source_retry_timer = NULL;
static int g_source_retries = 0;
#define SOURCE_RETRY_MAX 30               /* 30 * 500 ms = 15 s */
static bool g_source_mount_active = false;/* source partition currently mounted
					   * (false after a write released it, so
					   * a retry re-mounts; see app_start_write) */

/* Format the source-image line shown on SELECT/CONFIRM/WRITING.
 * Returns a static buffer; "" if no source was found. */
static const char * source_line(void)
{
	static char buf[256];
	if(!g_source_found) {
		snprintf(buf, sizeof(buf), "Source: no installation image found");
		return buf;
	}
	/* Show the DECOMPRESSED size as the primary figure (that is what must
	 * fit on the target disk and what gets written). For xz, also show the
	 * compressed (on-stick) size in parentheses. */
	char usize[32], csize[32];
	uint64_t uncompressed = g_source.uncompressed_bytes ?
		g_source.uncompressed_bytes : g_source.bytes;
	core_fmt_size(uncompressed, usize, sizeof(usize));
	if(g_source.is_xz && g_source.uncompressed_bytes &&
	   g_source.uncompressed_bytes != g_source.bytes) {
		core_fmt_size(g_source.bytes, csize, sizeof(csize));
		snprintf(buf, sizeof(buf), "Source: %s (%s, %s compressed)",
			 g_source.name, usize, csize);
	} else {
		snprintf(buf, sizeof(buf), "Source: %s (%s)", g_source.name,
			 usize);
	}
	return buf;
}

/*---- Screen handles -----------------------------------------------------*/

static lv_obj_t * scr_select;
static lv_obj_t * scr_confirm;
static lv_obj_t * scr_writing;
static lv_obj_t * scr_done;
static lv_obj_t * scr_error;
static lv_obj_t * scr_verify;
static lv_obj_t * card_objs[6];   /* the card of each screen (slide-animated) */
static int32_t card_center_x[6];  /* cached centered x per card */
static int32_t card_center_y[6];  /* cached centered y per card */
static lv_obj_t * wallpaper_obj;  /* full-screen wallpaper (bottom layer) */
static int active_screen = SCREEN_SELECT;
static lv_obj_t * cancel_btns[6];  /* per-screen Cancel button (ESC activates it) */
static lv_obj_t * btn_install_select; /* SELECT "Install..." (disabled w/o source) */
static lv_obj_t * btn_install_confirm;/* CONFIRM "Install"  (disabled w/o source) */

/*---- Cursor + keyboard focus group --------------------------------------*/

static lv_obj_t * cursor_obj;   /* mouse pointer object */
static lv_obj_t * focus_ring;   /* top-layer focus indicator overlay */
static bool g_slide_active;     /* true while a card slide anim is running */
static lv_group_t * focus_group;   /* keyboard group of the ACTIVE screen */
static lv_group_t * scr_group[6];  /* one focus group per screen */
static lv_group_t * cur_group;     /* group that add_focusable() targets */

/*---- M3: real disk enumeration state ---------------------------------- */
static core_disk_t g_disks[CORE_MAX_DISKS]; /* enumerated target disks */
static int g_disk_count = 0;              /* number of valid entries above */
static int g_selected_disk = 0;           /* index into g_disks (SELECT) */
/* Map from VISIBLE disk-row index (child index in the list) to the g_disks[]
 * index. Needed because build_select skips disks too small for the image, so
 * the child index no longer equals the g_disks index. g_disk_count_visible is
 * the number of valid entries. */
static int g_disk_visible[CORE_MAX_DISKS];
static int g_disk_count_visible = 0;
static int g_confirm_disk = 0;            /* index chosen on CONFIRM */
static lv_obj_t * g_disk_list = NULL;     /* the SELECT screen disk list container */

/*---- M4: writer engine state -------------------------------------------- */
static volatile bool g_write_cancel = false; /* set by Cancel; read by writer */
static bool g_write_active = false;          /* a write is in progress */
static pthread_t g_write_thread;             /* worker thread handle */
/* WRITING-screen widgets updated by the progress callback (UI thread only). */
static lv_obj_t * g_write_bar = NULL;
static lv_obj_t * g_write_status = NULL;
/* ERROR-screen detail label, set to the real error message on failure. */
static lv_obj_t * g_error_detail = NULL;
static char g_write_err[128] = "";           /* last error message */
/* Progress-throttle state, reset at the start of each write (app_start_write). */
static struct timespec g_prog_last = { 0, 0 };
static uint64_t g_prog_last_done = 0;
static struct timespec g_prog_last_t = { 0, 0 };

/* ---- Post-write verify (VERIFY screen + worker thread) ------------------
 * Mirrors the write path: a worker thread runs core_writer_verify(), posting
 * progress + the result to the UI thread via lv_async_call. The source
 * partition is re-mounted (re-discovered) before verifying, since the write
 * path unmounted it (see ui_write_finish). */
static volatile bool g_verify_cancel = false;
static bool g_verify_active = false;
static pthread_t g_verify_thread;
static lv_obj_t * g_verify_bar = NULL;     /* VERIFY-screen progress bar */
static lv_obj_t * g_verify_status = NULL;  /* VERIFY-screen status line */
static lv_obj_t * g_verify_desc = NULL;    /* VERIFY-screen description line */
static char g_verify_err[128] = "";        /* last verify error message */
/* Separate throttle state for the verify pass. */
static struct timespec g_vprog_last = { 0, 0 };
static uint64_t g_vprog_last_done = 0;
static struct timespec g_vprog_last_t = { 0, 0 };


/* Forward declarations */
static void add_focusable(lv_obj_t * obj);
static void app_focus_default(lv_group_t * group);
static void ev_key_esc(lv_event_t * e);
static void ev_focus_raise(lv_event_t * e);
static void ev_disk_row_focused(lv_event_t * e);
struct prog_msg { uint64_t done, total; double mbs; };
static void ui_write_progress_msg(void * arg);
static void ui_write_finish_msg(void * arg);
static void ui_write_finish(core_write_result_t result);
static void ev_write_cancel(lv_event_t * e);
static void ev_restart(lv_event_t * e);
static void * verify_thread(void * arg);
static void ui_verify_progress_msg(void * arg);
static void ui_verify_finish_msg(void * arg);
static void ui_verify_finish(core_write_result_t result);
static void ev_verify_cancel(lv_event_t * e);
static void ev_verify(lv_event_t * e);
static void build_verify(void);
static void source_retry_cb(lv_timer_t * timer);
static void rebuild_disk_list(void);
static void * writer_thread(void * arg);
static void build_confirm(void);
static lv_obj_t * make_disk_row(lv_obj_t * parent, const core_disk_t * disk);
static lv_obj_t * make_button_row(lv_obj_t * parent);
static lv_obj_t * make_separator(lv_obj_t * parent);
static lv_obj_t * make_icon(lv_obj_t * parent, const lv_image_dsc_t * img);
static lv_obj_t * make_label(lv_obj_t * parent, const char * text,
			     const lv_font_t * font, lv_color_t color);
static lv_obj_t * make_dialog_header(lv_obj_t * card, const char * title);

/*---- Helpers ------------------------------------------------------------*/

static lv_obj_t * make_card(lv_obj_t * parent)
{
	lv_obj_t * card = lv_obj_create(parent);
	/* Generous fixed width so the dialog has presence on a large screen and
	 * percentage-width children (e.g. the right-aligned button row) resolve
	 * unambiguously; height stays content-sized. */
	lv_obj_set_size(card, 600, LV_SIZE_CONTENT);
	lv_obj_center(card);
	lv_obj_set_style_bg_color(card, YARU_BASE, 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(card, YARU_BORDER, 0);
	lv_obj_set_style_border_width(card, 1, 0);
	lv_obj_set_style_radius(card, 8, 0);
	/* Balanced padding: a little more at the top/bottom, consistent sides. */
	lv_obj_set_style_pad_all(card, 28, 0);
	lv_obj_set_style_pad_row(card, 14, 0); /* even gap between rows */
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	/* Main axis start (content flows top-down); cross axis stretch so full
	 * width rows (separator, button row) span the card. Individual rows that
	 * should be left-aligned do so via their own width/alignment. */
	lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	return card;
}

/* A thin horizontal separator line (Yaru uses these below dialog headers). */
static lv_obj_t * make_separator(lv_obj_t * parent)
{
	lv_obj_t * sep = lv_obj_create(parent);
	lv_obj_set_size(sep, LV_PCT(100), 1);
	lv_obj_set_style_bg_color(sep, YARU_BORDER_LIGHT, 0);
	lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(sep, 0, 0);
	lv_obj_set_style_pad_all(sep, 0, 0);
	return sep;
}

/* Shared dialog chrome (Yaru style), used by every screen so they all look
 * consistent: the Ubuntu logo flush at the card's top edge, a left-aligned
 * title header, and a separator below it. Content and the bottom button row
 * are added by the caller after this. */
/* Indent for the text content: the logo is 32px wide at the card's left edge,
 * so text starts 32+12=44px in - i.e. a little past the logo's right edge. */
#define DIALOG_TEXT_INDENT 44

/* Builds the shared dialog chrome and returns an INDENTED content container
 * that callers fill with their body + button row. The Ubuntu logo stays at the
 * card's top-left as a corner mark; everything else (title, separator, body,
 * buttons) is indented so the text lines up just past the logo's right edge. */
static lv_obj_t * make_dialog_header(lv_obj_t * card, const char * title)
{
	/* Ubuntu logo: pre-rendered from assets/ubuntu_logo.svg (the vector source)
	 * at EXACTLY the display size (32x55), so LVGL draws it 1:1 with no runtime
	 * downscale - the old large raster shrunken at draw time made the circles
	 * of friends look ragged. The card has pad_top=28 and a 1px border;
	 * translate_y=-30 cancels the padding AND lifts the logo 2px higher so its
	 * top covers the card's border line (otherwise a 1-2px dark line shows
	 * above the logo). */
	lv_obj_t * logo = make_icon(card, &img_ubuntu_logo);
	lv_obj_set_size(logo, 32, 55);
	lv_image_set_align(logo, LV_IMAGE_ALIGN_STRETCH);
	lv_obj_set_style_translate_y(logo, -30, 0);

	/* Indented content container: title, separator, and (by the caller) the
	 * body + buttons all start DIALOG_TEXT_INDENT px from the card's left edge. */
	lv_obj_t * content = lv_obj_create(card);
	lv_obj_set_size(content, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(content, 0, 0);
	lv_obj_set_style_pad_all(content, 0, 0);
	lv_obj_set_style_pad_left(content, DIALOG_TEXT_INDENT, 0);
	lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(content, 14, 0);

	/* Header: title, left-aligned (within the indent). */
	lv_obj_t * header = lv_obj_create(content);
	lv_obj_set_size(header, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(header, 0, 0);
	lv_obj_set_style_pad_all(header, 0, 0);
	lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(header, 12, 0);
	make_label(header, title, &lv_font_ubuntu_M_24, YARU_FG);

	/* Separator below the header. */
	make_separator(content);

	return content;
}

static lv_obj_t * make_label(lv_obj_t * parent, const char * text,
			     const lv_font_t * font, lv_color_t color)
{
	lv_obj_t * l = lv_label_create(parent);
	lv_label_set_text(l, text);
	lv_obj_set_style_text_font(l, font, 0);
	lv_obj_set_style_text_color(l, color, 0);
	return l;
}

static lv_obj_t * make_button(lv_obj_t * parent, const char * text, bool primary)
{
	lv_obj_t * b = lv_button_create(parent);
	lv_obj_t * l = lv_label_create(b);
	lv_label_set_text(l, text);

	if(primary) {
		lv_obj_set_style_bg_color(b, YARU_ACCENT, 0);
		lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
		lv_obj_set_style_border_width(b, 0, 0);
		lv_obj_set_style_text_color(l, YARU_ACCENT_FG, 0);
	} else {
		lv_obj_set_style_bg_color(b, YARU_HOVER, 0);
		lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
		lv_obj_set_style_border_color(b, YARU_BORDER_LIGHT, 0);
		lv_obj_set_style_border_width(b, 1, 0);
		lv_obj_set_style_text_color(l, YARU_FG, 0);
	}
	lv_obj_set_style_text_font(l, &lv_font_ubuntu_M_14, 0);
	lv_obj_set_style_radius(b, 6, 0);
	lv_obj_set_style_pad_all(b, 10, 0);
	add_focusable(b);
	return b;
}

/* Enable/disable a button. A disabled button is skipped by the indev layer
 * (no mouse click, no ENTER) and is drawn with insensitive colours, so the
 * user immediately sees that the action is unavailable (e.g. no source
 * image discovered). The label is the button's first child. */
static void set_button_enabled(lv_obj_t * b, bool enabled)
{
	if(b == NULL) return;
	lv_obj_t * l = lv_obj_get_child(b, 0);
	if(enabled) {
		lv_obj_clear_state(b, LV_STATE_DISABLED);
		/* Restore the normal look: accent fill for primary, hover bg otherwise.
		 * The theme re-applies base styles; we just undo the insensitive
		 * tint set below. */
		lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
		if(l != NULL) lv_obj_set_style_text_opa(l, LV_OPA_COVER, 0);
	} else {
		lv_obj_add_state(b, LV_STATE_DISABLED);
		/* Dim the whole button (bg + label) to the insensitive grey. */
		lv_obj_set_style_bg_color(b, YARU_HOVER, 0);
		lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
		if(l != NULL) lv_obj_set_style_text_color(l, YARU_FG_INSENSITIVE, 0);
	}
}

static lv_obj_t * make_icon(lv_obj_t * parent, const lv_image_dsc_t * img)
{
	lv_obj_t * im = lv_image_create(parent);
	lv_image_set_src(im, img);
	return im;
}

/* Clicking a disk row selects it (and deselects the others). */
static void ev_disk_row_clicked(lv_event_t * e)
{
	lv_obj_t * row = lv_event_get_target(e);
	lv_obj_t * parent = lv_obj_get_parent(row);
	uint32_t cnt = lv_obj_get_child_count(parent);
	for(uint32_t i = 0; i < cnt; i++) {
		lv_obj_t * sib = lv_obj_get_child(parent, i);
		if(sib == row) {
			lv_obj_add_state(sib, LV_STATE_CHECKED);
		} else {
			lv_obj_remove_state(sib, LV_STATE_CHECKED);
		}
	}
	/* Remember which disk is selected: translate the visible child index to
	 * the g_disks[] index via the visible map (build_select skips disks too
	 * small for the image, so child index != g_disks index). */
	for(uint32_t i = 0; i < cnt; i++) {
		if(lv_obj_get_child(parent, i) == row) {
			g_selected_disk = ((int)i < g_disk_count_visible) ?
				g_disk_visible[i] : 0;
			break;
		}
	}
}

/* Select disk index idx programmatically (test hook helper): check that row,
 * uncheck the others, record the selection. Mirrors ev_disk_row_focused. */
void app_select_disk(int idx)
{
	if(g_disk_list == NULL || idx < 0 || idx >= g_disk_count) return;
	/* idx is a g_disks[] index; find the visible row that maps to it (the
	 * disk may have been filtered out as too small, in which case there is
	 * no row and nothing to select). */
	int vis = -1;
	for(int v = 0; v < g_disk_count_visible; v++) {
		if(g_disk_visible[v] == idx) { vis = v; break; }
	}
	if(vis < 0) return;
	lv_obj_t * row = lv_obj_get_child(g_disk_list, vis);
	if(row == NULL) return;
	uint32_t cnt = lv_obj_get_child_count(g_disk_list);
	for(uint32_t i = 0; i < cnt; i++) {
		lv_obj_t * sib = lv_obj_get_child(g_disk_list, i);
		if(sib == row) {
			lv_obj_add_state(sib, LV_STATE_CHECKED);
		} else {
			lv_obj_remove_state(sib, LV_STATE_CHECKED);
		}
	}
	g_selected_disk = idx;
}

/* Keyboard focus must track the selection too: LV_EVENT_CLICKED only fires
 * on pointer clicks, so with arrow-key navigation (the appliance's only
 * input) the checked state and g_selected_disk would never update and the
 * CONFIRM screen would always show the first disk. On focus: check this row,
 * uncheck the others, record the selection. */
static void ev_disk_row_focused(lv_event_t * e)
{
	lv_obj_t * row = lv_event_get_target(e);
	lv_obj_t * parent = lv_obj_get_parent(row);
	/* Keep the focused row visible: with many disks the list scrolls, and
	 * arrow-key navigation can move focus to a row that is out of view (the
	 * focused row is also the SELECTED one, so it must stay on screen). */
	lv_obj_scroll_to_view_recursive(row, LV_ANIM_OFF);
	uint32_t cnt = lv_obj_get_child_count(parent);
	for(uint32_t i = 0; i < cnt; i++) {
		lv_obj_t * sib = lv_obj_get_child(parent, i);
		if(sib == row) {
			lv_obj_add_state(sib, LV_STATE_CHECKED);
			g_selected_disk = ((int)i < g_disk_count_visible) ?
				g_disk_visible[i] : 0;
		} else {
			lv_obj_remove_state(sib, LV_STATE_CHECKED);
		}
	}
}

/* A selectable target-disk row: icon + description, click-to-select, and
 * keyboard-focusable so the focus ring can land on it. */
static lv_obj_t * make_disk_row(lv_obj_t * parent, const core_disk_t * disk)
{
	lv_obj_t * row = lv_obj_create(parent);
	lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(row, YARU_HOVER, 0);
	lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
	/* Selected state: lighter, accent-leaning background. */
	lv_obj_set_style_bg_color(row, lv_color_lighten(YARU_HOVER, 60), LV_STATE_CHECKED);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_radius(row, 6, 0);
	/* Generous horizontal padding: the row's rounded corners (radius 6)
	 * clip children drawn right at the content edge, which cut off the
	 * left of the disk icon at a tight pad. 14px clears the clip and
	 * matches Yaru list-row spacing. */
	lv_obj_set_style_pad_all(row, 10, 0);
	lv_obj_set_style_pad_left(row, 14, 0);
	lv_obj_set_style_pad_right(row, 14, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 10, 0); /* gap between icon and text */
	lv_obj_set_clickable(row, true);

	/* Icon: fixed 24x24. Yaru symbolic icons are faint by design (they sit
	 * on dark backgrounds); on the row's light-grey checked/selected state
	 * they would vanish, so recolor to the foreground colour (same as the
	 * row text) for strong contrast in both the normal and checked states. */
	lv_obj_t * icon = make_icon(row, &img_drive_harddisk_symbolic_24);
	lv_obj_set_size(icon, 24, 24);
	lv_obj_set_style_image_recolor(icon, YARU_FG, 0);
	lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);

	char sizebuf[32];
	core_fmt_size(disk->bytes, sizebuf, sizeof(sizebuf));
	char buf[256];
	if(disk->model[0] != '\0') {
		snprintf(buf, sizeof(buf), "%s  ·  %s  ·  %s",
			 disk->path, disk->model, sizebuf);
	} else {
		snprintf(buf, sizeof(buf), "%s  ·  %s", disk->path, sizebuf);
	}
	lv_obj_t * label = make_label(row, buf, &lv_font_ubuntu_R_14, YARU_FG);
	/* Long model names must not push the row wider than the list. flex_grow
	 * lets the label take the remaining width (LV_PCT(100) over-claimed and
	 * squeezed the icon). */
	lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
	lv_obj_set_style_flex_grow(label, 1, 0);
	lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);

	lv_obj_add_event_cb(row, ev_disk_row_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_add_event_cb(row, ev_disk_row_focused, LV_EVENT_FOCUSED, NULL);
	add_focusable(row);
	return row;
}

/* A full-width horizontal row for action buttons, right-aligned per the
 * Yaru/GNOME dialog convention (primary action at the right edge). */
static lv_obj_t * make_button_row(lv_obj_t * parent)
{
	lv_obj_t * row = lv_obj_create(parent);
	lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_pad_all(row, 0, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	/* "Air" between the buttons (Yaru uses a small gap). */
	lv_obj_set_style_pad_column(row, 8, 0);
	return row;
}

/*---- Event handlers -----------------------------------------------------*/

static void ev_goto_confirm(lv_event_t * e)
{
	(void)e;
	/* Screens are built once at startup and app_goto only slides pre-built
	 * cards, so rebuild the CONFIRM card now to reflect the disk selected
	 * on the SELECT screen (build_confirm is idempotent). */
	build_confirm();
	app_goto(SCREEN_CONFIRM);
}

static void ev_goto_select(lv_event_t * e)
{
	(void)e;
	app_goto(SCREEN_SELECT);
}

/* "Restart now" (DONE) / "Restart" (ERROR): actually reboot the machine so
 * the user can pull the install media and boot the fresh system. Flush
 * first so any pending writes reach the target disk.
 *
 * Test hook: CORE_NO_REBOOT=1 makes this loop back to SELECT instead of
 * rebooting, so automated tests / the nested-QEMU harness can re-run the
 * flow without the VM rebooting out from under them (consistent with the
 * other CORE_* hooks). */
static void ev_restart(lv_event_t * e)
{
	(void)e;
	if(getenv("CORE_NO_REBOOT") != NULL) {
		app_goto(SCREEN_SELECT);
		return;
	}
	sync();
	if(reboot(RB_AUTOBOOT) != 0) {
		/* reboot() failed (e.g. not permitted): fall back to the UI loop
		 * so the user is not stuck on a dead screen. */
		LV_LOG_WARN("reboot() failed; returning to SELECT");
		app_goto(SCREEN_SELECT);
	}
	/* Unreachable on success: the kernel reboots before returning. */
}

void app_request_cancel(void)
{
	g_write_cancel = true;
}

/* Cancel pressed on the WRITING screen: ask the writer to stop. */
static void ev_write_cancel(lv_event_t * e)
{
	(void)e;
	app_request_cancel();
}

void app_start_write(void)
{
	/* Hard guard: never enter the WRITING screen without a source image.
	 * (The Install buttons are also disabled when no source is found, so this
	 * is a belt-and-braces backstop - e.g. if a screen is reached via a test
	 * hook or a stale button state.) Without it the WRITING screen would show
	 * "Preparing..." forever with no writer thread and no working Cancel. */
	if(!g_source_found) {
		snprintf(g_write_err, sizeof(g_write_err),
			 "No installation image found. Place a Core image "
			 "(*.img or *.img.xz) in /images/ on the install media "
			 "and restart.");
		if(g_error_detail != NULL)
			lv_label_set_text(g_error_detail, g_write_err);
		app_goto(SCREEN_ERROR);
		return;
	}

	/* A previous write released the source mount (see ui_write_finish). If
	 * this is a retry, re-discover so the data partition is mounted again
	 * and the source path is valid. Re-discovery also re-validates that the
	 * media is still present; if it was pulled, g_source_found goes false and
	 * the guard above (on the next attempt) / the disabled Install button
	 * handle it. */
	if(g_source_found && !g_source_mount_active) {
		g_source_found = core_source_discover(&g_source);
		g_source_mount_active = g_source_found &&
				     g_source.mountpoint[0] != '\0';
		if(!g_source_found) {
			snprintf(g_write_err, sizeof(g_write_err),
				 "The installation media is no longer available. "
				 "Re-insert it and restart.");
			if(g_error_detail != NULL)
				lv_label_set_text(g_error_detail, g_write_err);
			app_goto(SCREEN_ERROR);
			return;
		}
	}

	app_goto(SCREEN_WRITING);

	/* Kick off the write on a worker thread (LVGL is single-threaded; the
	 * writer posts progress + the result back via lv_async_call). */
	if(!g_write_active && g_source_found) {
		g_write_cancel = false;
		/* Reset progress-throttle state for this write. */
		g_prog_last = (struct timespec){ 0, 0 };
		g_prog_last_done = 0;
		g_prog_last_t = (struct timespec){ 0, 0 };
		g_write_active = true;
		if(pthread_create(&g_write_thread, NULL, writer_thread, NULL) != 0) {
			g_write_active = false;
			/* Could not start the writer: surface an error. */
			snprintf(g_write_err, sizeof(g_write_err),
				 "cannot start write thread");
			ui_write_finish(CORE_WRITE_ERROR);
		} else {
			/* Fire-and-forget worker: it posts its own result via
			 * lv_async_call and then exits, so detach it (no join)
			 * to avoid leaking the thread handle on repeat installs. */
			pthread_detach(g_write_thread);
		}
	}
}

static void ev_goto_writing(lv_event_t * e)
{
	(void)e;
	app_start_write();
}

/* Called on the UI thread when the writer finishes: show the real outcome. */
static void ui_write_finish(core_write_result_t result)
{
	/* The write is done (OK / ERROR / CANCELLED) and the writer thread has
	 * closed the source file, so release the install media: unmount the data
	 * partition the source image lives on. Without this, pulling the USB key
	 * / SD card after the write would leave the kernel with a live mount on a
	 * vanished block device (I/O errors / hangs / warnings). Done for ALL
	 * outcomes so the media is always safe to remove from here on. */
	if(g_source_mount_active) {
		core_source_unmount(&g_source);
		g_source_mount_active = false;
	}

	if(result == CORE_WRITE_OK) {
		app_goto(SCREEN_DONE);
		return;
	}

	/* Not OK: show a meaningful message on the ERROR screen. A user cancel
	 * is NOT an error — say so explicitly. Otherwise show the writer's real
	 * error message (falling back to a generic one only if somehow empty). */
	const char * msg;
	if(result == CORE_WRITE_CANCELLED) {
		msg = "Writing canceled by the user.";
	} else if(g_write_err[0] != '\0') {
		msg = g_write_err;
	} else {
		msg = "An error occurred during the write.";
	}
	if(g_error_detail != NULL) {
		lv_label_set_text(g_error_detail, msg);
	}
	app_goto(SCREEN_ERROR);
}

/*---- Post-write verify --------------------------------------------------*/

/* Verify progress (worker thread): throttle + post to the UI thread, exactly
 * like writer_progress but with its own throttle state + target widgets. */
static void verify_progress(uint64_t done, uint64_t total, void * user)
{
	(void)user;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);

	long ms = (now.tv_sec - g_vprog_last.tv_sec) * 1000L +
		  (now.tv_nsec - g_vprog_last.tv_nsec) / 1000000L;
	bool final = (total > 0 && done >= total);
	if(!final && ms < 100) return;

	g_vprog_last = now;
	uint64_t delta = done - g_vprog_last_done;
	struct timespec dt = now;
	double secs = (dt.tv_sec - g_vprog_last_t.tv_sec) +
		      (dt.tv_nsec - g_vprog_last_t.tv_nsec) / 1e9;
	double mbs = 0.0;
	if(secs > 0.0 && g_vprog_last_t.tv_sec != 0)
		mbs = (double)delta / secs / 1e6;
	g_vprog_last_done = done;
	g_vprog_last_t = now;

	struct prog_msg * m = malloc(sizeof(*m));
	if(m == NULL) return;
	m->done = done;
	m->total = total;
	m->mbs = mbs;
	lv_async_call(ui_verify_progress_msg, m);
}

/* UI-thread callback: update the VERIFY progress bar + status line. */
static void ui_verify_progress_msg(void * arg)
{
	struct prog_msg * m = (struct prog_msg *)arg;
	uint64_t done = m->done, total = m->total;
	double mbs = m->mbs;
	free(m);

	if(g_verify_bar != NULL && total > 0) {
		uint32_t pct = (uint32_t)(done * 100 / total);
		if(pct > 100) pct = 100;
		lv_bar_set_value(g_verify_bar, pct, LV_ANIM_OFF);
	}
	if(g_verify_status != NULL) {
		char dbs[32], tbs[32], sb[64];
		core_fmt_size(done, dbs, sizeof(dbs));
		core_fmt_size(total > 0 ? total : done, tbs, sizeof(tbs));
		char eta[32] = "";
		if(total > 0 && mbs > 0.0) {
			double rem = (double)(total - done) / (mbs * 1e6);
			if(rem < 0) rem = 0;
			int r = (int)rem;
			snprintf(eta, sizeof(eta), "  ·  ETA %d:%02d", r / 60, r % 60);
		}
		snprintf(sb, sizeof(sb), "%.0f MB/s%s", mbs, eta);
		char line[160];
		snprintf(line, sizeof(line), "%s / %s  ·  %s", dbs, tbs, sb);
		lv_label_set_text(g_verify_status, line);
	}
}

/* UI-thread callback: the verify finished. */
static void ui_verify_finish_msg(void * arg)
{
	core_write_result_t * r = (core_write_result_t *)arg;
	core_write_result_t result = *r;
	free(r);
	g_verify_active = false;
	ui_verify_finish(result);
}

/* The verify is done. Release the (re-mounted) source partition, then:
 *   OK        -> back to DONE (the install is confirmed good)
 *   ERROR     -> ERROR screen with the mismatch / I/O message
 *   CANCELLED -> back to DONE (verifying is optional; no harm done) */
static void ui_verify_finish(core_write_result_t result)
{
	if(g_source_mount_active) {
		core_source_unmount(&g_source);
		g_source_mount_active = false;
	}

	if(result == CORE_WRITE_OK) {
		app_goto(SCREEN_DONE);
		return;
	}
	if(result == CORE_WRITE_CANCELLED) {
		app_goto(SCREEN_DONE);
		return;
	}

	const char * msg;
	if(g_verify_err[0] != '\0') {
		msg = g_verify_err;
	} else {
		msg = "Verification failed.";
	}
	if(g_error_detail != NULL) {
		lv_label_set_text(g_error_detail, msg);
	}
	app_goto(SCREEN_ERROR);
}

/* Verify worker thread: re-mount the source (the write path unmounted it),
 * then re-read source + target and byte-compare. Posts progress + result. */
static void * verify_thread(void * arg)
{
	(void)arg;

	/* The write path unmounted the source partition (ui_write_finish).
	 * Re-discover so the source image is mounted again and readable. If the
	 * media was pulled, discovery fails -> report it as a verify error. */
	if(!g_source_mount_active) {
		g_source_found = core_source_discover(&g_source);
		g_source_mount_active = g_source_found &&
				     g_source.mountpoint[0] != '\0';
		if(!g_source_found) {
			snprintf(g_verify_err, sizeof(g_verify_err),
				 "The installation media is no longer available; "
				 "cannot verify.");
			core_write_result_t * r = malloc(sizeof(*r));
			if(r != NULL) {
				*r = CORE_WRITE_ERROR;
				lv_async_call(ui_verify_finish_msg, r);
			} else {
				ui_verify_finish(CORE_WRITE_ERROR);
			}
			return NULL;
		}
	}

	/* Same target resolution as the write path. */
	static char target_override[256];
	const char * dst = g_disks[g_confirm_disk].path;
	const char * to = getenv("CORE_WRITE_TARGET");
	if(to != NULL && to[0] != '\0') {
		snprintf(target_override, sizeof(target_override), "%s", to);
		dst = target_override;
	}

	core_writer_cfg_t cfg = {
		.src_path = g_source.path,
		.dst_path = dst,
		.src_is_xz = g_source.is_xz,
		.total_bytes = g_source.uncompressed_bytes ?
			g_source.uncompressed_bytes : g_source.bytes,
	};
	core_writer_t w = {
		.cfg = &cfg,
		.progress = verify_progress,
		.progress_user = NULL,
		.cancel_requested = &g_verify_cancel,
	};

	char err[sizeof(g_verify_err)] = "";
	core_write_result_t result = core_writer_verify(&w, err, sizeof(err));
	snprintf(g_verify_err, sizeof(g_verify_err), "%s", err);

	core_write_result_t * r = malloc(sizeof(*r));
	if(r != NULL) {
		*r = result;
		lv_async_call(ui_verify_finish_msg, r);
	} else {
		ui_verify_finish(result);
	}
	return NULL;
}

/* "Verify" button on the DONE screen: re-mount the source and run the verify
 * pass on a worker thread, showing progress on the VERIFY screen. */
static void ev_verify(lv_event_t * e)
{
	(void)e;
	if(g_verify_active || !g_source_found) return;

	/* Name the disk being verified (the installed result), not the source. */
	if(g_verify_desc != NULL) {
		char desc[128];
		if(g_confirm_disk >= 0 && g_confirm_disk < g_disk_count) {
			snprintf(desc, sizeof(desc),
				 "Checking the image installed on %s against the "
				 "source.", g_disks[g_confirm_disk].path);
		} else {
			snprintf(desc, sizeof(desc),
				 "Checking the installed image against the source.");
		}
		lv_label_set_text(g_verify_desc, desc);
	}

	app_goto(SCREEN_VERIFY);

	g_verify_cancel = false;
	g_vprog_last = (struct timespec){ 0, 0 };
	g_vprog_last_done = 0;
	g_vprog_last_t = (struct timespec){ 0, 0 };
	g_verify_active = true;
	if(pthread_create(&g_verify_thread, NULL, verify_thread, NULL) != 0) {
		g_verify_active = false;
		snprintf(g_verify_err, sizeof(g_verify_err),
			 "cannot start verify thread");
		if(g_error_detail != NULL)
			lv_label_set_text(g_error_detail, g_verify_err);
		app_goto(SCREEN_ERROR);
	} else {
		pthread_detach(g_verify_thread);
	}
}

/* Cancel pressed on the VERIFY screen: ask the verify to stop (read-only,
 * so cancelling is always safe). */
static void ev_verify_cancel(lv_event_t * e)
{
	(void)e;
	g_verify_cancel = true;
}

/* ESC key handler: cancel/go back to the previous screen. */
static void ev_key_esc(lv_event_t * e)
{
	(void)e;
	uint32_t key = lv_event_get_key(e);
	if(key == LV_KEY_ESC) {
		/* ESC activates the Cancel button when the current screen has one
		 * (a real click, so its handler + visual states run). On screens
		 * without a Cancel button, fall back to going back to SELECT. */
		if(cancel_btns[active_screen] != NULL) {
			lv_obj_send_event(cancel_btns[active_screen],
					  LV_EVENT_CLICKED, NULL);
		} else if(active_screen == SCREEN_SELECT) {
			/* ESC on the start page: re-scan for the source image
			 * (useful when a slow USB stick was not ready at boot,
			 * or after re-inserting media). Restarts the retry
			 * timer if it had given up. */
			g_source_found = core_source_discover(&g_source);
			g_source_mount_active = g_source_found &&
					     g_source.mountpoint[0] != '\0';
			if(g_source_found) {
				if(g_source_label != NULL)
					lv_label_set_text(g_source_label,
							   source_line());
				if(g_writing_label != NULL)
					lv_label_set_text(g_writing_label,
							   g_source.name);
				rebuild_disk_list();
				if(btn_install_select != NULL)
					set_button_enabled(btn_install_select,
							   true);
			} else {
				/* Not found yet: restart the retry timer so
				 * the UI keeps polling (user may have just
				 * inserted the stick). */
				if(g_source_retry_timer == NULL) {
					g_source_retries = 0;
					g_source_retry_timer =
						lv_timer_create(source_retry_cb,
								500, NULL);
				}
			}
		} else {
			app_goto(SCREEN_SELECT);
		}
	}

	/* Arrow keys: navigate focus within the ACTIVE screen's group (like Tab).
	 * Use focus_group (kept current by app_goto), not cur_group (only set while
	 * building screens, stale after a switch). */
	else if(key == LV_KEY_UP || key == LV_KEY_LEFT) {
		lv_group_focus_prev(focus_group);
	}
	else if(key == LV_KEY_DOWN || key == LV_KEY_RIGHT) {
		lv_group_focus_next(focus_group);
	}
	/* Space activates the focused item, just like Enter. The evdev driver maps
	 * unmapped keys to (linux keycode + 0xFFFF), so Space arrives as
	 * KEY_SPACE + 0xFFFF. LVGL only auto-clicks on LV_KEY_ENTER, so we send the
	 * click to the focused object ourselves. */
	else if(key == (KEY_SPACE + 0xFFFF)) {
		lv_obj_t * focused = lv_group_get_focused(focus_group);
		if(focused != NULL) {
			lv_obj_send_event(focused, LV_EVENT_CLICKED, NULL);
		}
	}
}

/* Position the top-layer focus ring over the given object. The ring lives on
 * lv_layer_top() so it is always drawn above every widget (no clipping or
 * z-order issues with neighbouring buttons). */
static void focus_ring_show(lv_obj_t * obj)
{
	if(focus_ring == NULL || obj == NULL) return;

	/* While the card is sliding in, the focused object's coordinates are not
	 * yet its settled position, so suppress the ring; the slide's completed
	 * callback re-shows it once the card has come to rest. */
	if(g_slide_active) {
		lv_obj_set_hidden(focus_ring, true);
		return;
	}

	/* lv_obj_get_coords returns screen-absolute coordinates, and the ring
	 * lives on lv_layer_top() which shares the screen coordinate space.
	 * Force a layout pass first: the slide animation's final frame and
	 * content relayouts (e.g. the WRITING progress label) can leave the
	 * focused object's cached coordinates stale, which would misplace the
	 * ring. */
	lv_obj_update_layout(obj);
	lv_area_t c;
	lv_obj_get_coords(obj, &c);

	const int32_t pad = 3; /* ring sits a few px outside the widget */
	lv_obj_set_size(focus_ring,
			(c.x2 - c.x1 + 1) + pad * 2,
			(c.y2 - c.y1 + 1) + pad * 2);
	lv_obj_set_pos(focus_ring, c.x1 - pad, c.y1 - pad);
	lv_obj_set_hidden(focus_ring, false);
	/* Only show the ring when the focused object belongs to the active
	 * screen. (Safety net: focus should never land on an inactive screen's
	 * widgets, but if it does, their coordinates are meaningless on the
	 * active screen.) */
	lv_obj_t * act = lv_screen_active();
	lv_obj_t * q = obj;
	bool on_active = false;
	while(q != NULL) {
		if(q == act) { on_active = true; break; }
		q = lv_obj_get_parent(q);
	}
	if(!on_active) {
		lv_obj_set_hidden(focus_ring, true);
		return;
	}
}

static void focus_ring_hide(void)
{
	if(focus_ring) lv_obj_set_hidden(focus_ring, true);
}

/* On focus: raise the object and show the ring over it. */
static void ev_focus_raise(lv_event_t * e)
{
	lv_obj_t * obj = lv_event_get_target(e);
	/* NOTE: do NOT lv_obj_move_foreground() here — in a flex layout the child
	 * order is the visual order, so reordering on focus makes the widget jump.
	 * The focus ring lives on lv_layer_top() and is always on top anyway. */
	focus_ring_show(obj);
}


/*---- Cursor + keyboard setup --------------------------------------------*/

static void create_cursor(void)
{
    /* Ubuntu-style arrow pointer (black fill, thin white outline, baked
     * drop shadow) as an image so it reads as a real mouse cursor on any
     * background. */
    cursor_obj = lv_image_create(lv_layer_sys());
    /* The arrow PNG has its drop shadow baked into the alpha channel, so the
     * shadow follows the pointer SHAPE. (An LVGL style shadow would blur the
     * object's transparent rectangular bounds instead - a visible square.) */
    lv_image_set_src(cursor_obj, &img_arrow_shadow);
    lv_obj_set_style_bg_opa(cursor_obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(cursor_obj, 0, 0);
    /* Hot spot: LVGL positions the cursor image with its TOP-LEFT corner at
     * the pointer (lv_indev_set_cursor has no hot-spot offset), but the
     * arrow tip sits at pixel (7,6) of the 38x38 canvas (the rest is shadow
     * margin). Translate the image so the TIP lands exactly on the pointer. */
    lv_obj_set_style_translate_x(cursor_obj, -7, 0);
    lv_obj_set_style_translate_y(cursor_obj, -6, 0);
}

static void create_focus_ring(void)
{
    /* A rounded rectangle on the top layer, drawn above all widgets. Hidden
     * until an object gains focus. */
    focus_ring = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(focus_ring);
    lv_obj_set_style_bg_opa(focus_ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(focus_ring, YARU_ACCENT, 0);
    lv_obj_set_style_border_width(focus_ring, 2, 0);
    lv_obj_set_style_radius(focus_ring, 8, 0);
    lv_obj_set_hidden(focus_ring, true);
    /* The ring sits on the top layer directly over the focused widget. Make
     * it NON-clickable so pointer events pass through to the widget below:
     * lv_obj_hit_test() returns false for non-clickable objects, so the
     * indev layer search falls through to the screen instead of stopping at
     * the ring (otherwise the ring would swallow clicks on the focused
     * button, e.g. Cancel during a write). */
    lv_obj_set_clickable(focus_ring, false);
}

static void setup_keyboard(void)
{
    for(int i = 0; i < 6; i++) {
        scr_group[i] = lv_group_create();
    }
    focus_group = scr_group[SCREEN_SELECT];
    cur_group = focus_group;
    lv_group_set_default(focus_group);
}

/* Add a focusable object to the keyboard focus group. The FOCUSED /
 * FOCUS_KEY states are managed automatically by LVGL when the group moves
 * focus (via LV_EVENT_FOCUSED), and the focus outline style is applied by
 * the theme on LV_STATE_FOCUS_KEY. */
static void add_focusable(lv_obj_t * obj)
{
    /* Add to the group of the screen currently being built (cur_group). */
    if(cur_group) lv_group_add_obj(cur_group, obj);
    lv_obj_add_event_cb(obj, ev_focus_raise, LV_EVENT_FOCUSED, NULL);
    /* Key navigation (arrows + ESC) must work on EVERY focusable object, not
     * just buttons - LVGL sends LV_EVENT_KEY to the focused object, so a disk
     * row without this handler would swallow arrow keys. */
    lv_obj_add_event_cb(obj, ev_key_esc, LV_EVENT_KEY, NULL);
}


/*---- Cursor visibility --------------------------------------------------*/

/* Desktop installer: the pointer cursor is always visible. */
void app_show_cursor(void)
{
    if(cursor_obj) lv_obj_set_hidden(cursor_obj, false);
}

/*---- Screens -------------------------------------------------------------*/

static void build_select(void)
{
	cur_group = scr_group[SCREEN_SELECT];
	scr_select = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(scr_select, YARU_BG, 0);
	lv_obj_set_style_bg_opa(scr_select, LV_OPA_TRANSP, 0);

	lv_obj_t * card = make_card(scr_select);
	card_objs[SCREEN_SELECT] = card;

	lv_obj_t * content = make_dialog_header(card, "Install Ubuntu Core");

	/* Sub-title / source image info, left-aligned. */
	make_label(content, "Select the target device for the installation.",
		   &lv_font_ubuntu_R_14, YARU_FG);
	g_source_label = make_label(content, source_line(),
				   &lv_font_ubuntu_R_12, YARU_FG_INSENSITIVE);

	/* Target disk list, full width, vertically scrollable so systems with
	 * many disks can pick from all of them. The list caps its height; when the
	 * content exceeds it, a scrollbar appears (LV_SCROLLBAR_MODE_AUTO).
	 * M3: rows are built from real sysfs enumeration (core_disks_enumerate). */
	lv_obj_t * disks = lv_obj_create(content);
	lv_obj_set_size(disks, LV_PCT(100), LV_DPX(220));
	lv_obj_set_style_bg_opa(disks, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(disks, 0, 0);
	lv_obj_set_style_pad_all(disks, 0, 0);
	lv_obj_set_flex_flow(disks, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(disks, 8, 0);
	lv_obj_set_scroll_dir(disks, LV_DIR_VER);
	/* MODE_AUTO: the (styled) scrollbar appears as soon as the list scrolls.
	 * (MODE_ON would draw a useless full-height track when the list does NOT
	 * overflow; AUTO stays hidden until it is relevant.) ev_disk_row_focused()
	 * scrolls the focused row into view, so keyboard navigation reveals it. */
	lv_obj_set_scrollbar_mode(disks, LV_SCROLLBAR_MODE_AUTO);
	/* Yaru scrollbar styling - applied to THIS list only (not globally; see
	 * theme_yaru.c). Reserve a right gutter (pad_right on the list's MAIN
	 * part) so the rows stop short of the scrollbar: the scrollbar then sits
	 * BESIDE the list instead of on top of the rows' right edge. The gutter
	 * (scrollbar width 6 + its 4px pad each side = 14) matches the styled
	 * scrollbar's footprint. */
	theme_yaru_style_scrollbar(disks);
	lv_obj_set_style_pad_right(disks, 14, LV_PART_MAIN);
	g_disk_list = disks;

	/* Hide the install stick from the target list. In the appliance initrd
	 * there is no root block device, so disks.c cannot detect the boot disk
	 * on its own; instead, the disk holding the discovered source image IS
	 * the install stick, so resolve it and exclude it. (If no source was
	 * found there is nothing to exclude - and the Install button is disabled
	 * anyway when no source is present.) */
	char exclude_disk[32] = "";
	if(g_source_found && g_source.mount_device[0] != '\0') {
		core_disk_whole_name(g_source.mount_device, exclude_disk,
				     sizeof(exclude_disk));
	}

	g_disk_count = core_disks_enumerate(g_disks, CORE_MAX_DISKS,
					    exclude_disk);
	g_selected_disk = 0;

	/* Filter out disks too small to hold the discovered image. The image's
	 * DECOMPRESSED size is what must fit (an .xz expands on write), so use
	 * uncompressed_bytes when known, else the on-stick size. */
	uint64_t need = 0;
	if(g_source_found) {
		need = g_source.uncompressed_bytes ? g_source.uncompressed_bytes
						   : g_source.bytes;
	}
	g_disk_count_visible = 0;
	int too_small = 0;   /* disks present but too small for the image */
	for(int i = 0; i < g_disk_count; i++) {
		if(!core_disk_fits(&g_disks[i], need)) {
			too_small++;
			continue;
		}
		lv_obj_t * row = make_disk_row(disks, &g_disks[i]);
		lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
		/* Record the visible-row -> g_disks index mapping. */
		g_disk_visible[g_disk_count_visible] = i;
		g_disk_count_visible++;
	}
	/* Pre-select the first fitting disk so there is always a selection when
	 * at least one target exists. */
	if(g_disk_count_visible > 0) {
		lv_obj_t * first = lv_obj_get_child(disks, 0);
		if(first != NULL) lv_obj_add_state(first, LV_STATE_CHECKED);
		g_selected_disk = g_disk_visible[0];
	} else if(too_small > 0) {
		/* Disks exist but none is large enough for the image — say so
		 * explicitly (and how much is needed) rather than the generic
		 * "no disks" message, which would be misleading. */
		char needbuf[32];
		core_fmt_size(need, needbuf, sizeof(needbuf));
		char msg[128];
		snprintf(msg, sizeof(msg),
			 "No disk is large enough (needs %s).", needbuf);
		make_label(disks, msg, &lv_font_ubuntu_R_14, YARU_FG_INSENSITIVE);
	} else {
		/* Genuinely no install targets (e.g. only the boot disk). */
		make_label(disks, "No installable disks found.",
			   &lv_font_ubuntu_R_14, YARU_FG_INSENSITIVE);
	}

	/* Footer: action buttons, right-aligned. */
	lv_obj_t * btns = make_button_row(content);

	lv_obj_t * install = make_button(btns, "Install…", true);
	lv_obj_add_event_cb(install, ev_goto_confirm, LV_EVENT_CLICKED, NULL);
	btn_install_select = install;
	/* No source image discovered -> the install cannot proceed; disable the
	 * button so the user sees it is unavailable (indev skips disabled objs). */
	set_button_enabled(install, g_source_found);

}

static void build_confirm(void)
{
	cur_group = scr_group[SCREEN_CONFIRM];
	/* Idempotent: drop the previous card (and its stale Cancel-button
	 * pointer) before rebuilding, so repeated navigation never leaks cards
	 * and the title/detail always match the current selection. */
	if(scr_confirm != NULL) {
		lv_obj_delete(scr_confirm);
		scr_confirm = NULL;
	}
	cancel_btns[SCREEN_CONFIRM] = NULL;
	scr_confirm = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(scr_confirm, YARU_BG, 0);
	lv_obj_set_style_bg_opa(scr_confirm, LV_OPA_TRANSP, 0);

	lv_obj_t * card = make_card(scr_confirm);
	card_objs[SCREEN_CONFIRM] = card;

	/* M3: confirm the disk actually selected on the SELECT screen. This card
	 * is rebuilt on every navigation to CONFIRM (see ev_goto_confirm), so
	 * g_selected_disk is current here. */
	g_confirm_disk = g_selected_disk;
	if(g_confirm_disk < 0 || g_confirm_disk >= g_disk_count) g_confirm_disk = 0;
	const core_disk_t * disk = (g_disk_count > 0) ? &g_disks[g_confirm_disk] : NULL;
	char title[96];
	if(disk != NULL) {
		snprintf(title, sizeof(title), "Overwrite %s ?", disk->path);
	} else {
		snprintf(title, sizeof(title), "Overwrite disk ?");
	}

	lv_obj_t * content = make_dialog_header(card, title);

	/* Content: status icon + details. */
	lv_obj_t * body = lv_obj_create(content);
	lv_obj_set_size(body, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(body, 0, 0);
	lv_obj_set_style_pad_all(body, 0, 0);
	lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_set_style_pad_column(body, 14, 0);
	make_icon(body, &img_dialog_question_symbolic_32);
	lv_obj_t * col = lv_obj_create(body);
	lv_obj_set_size(col, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(col, 0, 0);
	lv_obj_set_style_pad_all(col, 0, 0);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(col, 6, 0);
	if(disk != NULL) {
		char sizebuf[32];
		core_fmt_size(disk->bytes, sizebuf, sizeof(sizebuf));
		char detail[128];
		if(disk->model[0] != '\0') {
			snprintf(detail, sizeof(detail), "%s, %s", disk->model, sizebuf);
		} else {
			snprintf(detail, sizeof(detail), "%s", sizebuf);
		}
		make_label(col, detail, &lv_font_ubuntu_R_14, YARU_FG);
	}
	/* Data loss must be impossible to miss: warning colour, same as the error
	 * dialog's text. */
	make_label(col, "All data on it will be lost.",
		   &lv_font_ubuntu_R_14, YARU_WARNING);
	make_label(col, source_line(),
		   &lv_font_ubuntu_R_12, YARU_FG_INSENSITIVE);

	lv_obj_t * btns = make_button_row(content);

	lv_obj_t * cancel = make_button(btns, "Cancel", false);
	lv_obj_add_event_cb(cancel, ev_goto_select, LV_EVENT_CLICKED, NULL);
	cancel_btns[SCREEN_CONFIRM] = cancel;

	lv_obj_t * go = make_button(btns, "Install", false);
	lv_obj_set_style_bg_color(go, YARU_DESTRUCTIVE, 0);
	lv_obj_set_style_text_color(lv_obj_get_child(go, 0), YARU_ACCENT_FG, 0);
	lv_obj_add_event_cb(go, ev_goto_writing, LV_EVENT_CLICKED, NULL);
	btn_install_confirm = go;
	/* Same guard as SELECT: no source -> cannot install. */
	set_button_enabled(go, g_source_found);
}

static void build_writing(void)
{
	cur_group = scr_group[SCREEN_WRITING];
	scr_writing = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(scr_writing, YARU_BG, 0);
	lv_obj_set_style_bg_opa(scr_writing, LV_OPA_TRANSP, 0);

	lv_obj_t * card = make_card(scr_writing);
	card_objs[SCREEN_WRITING] = card;

	lv_obj_t * content = make_dialog_header(card, "Writing image");

	g_writing_label = make_label(content,
				    g_source_found ? g_source.name
						   : "(no source image)",
				    &lv_font_ubuntu_M_16, YARU_FG);

	lv_obj_t * bar = lv_bar_create(content);
	lv_obj_set_size(bar, LV_PCT(100), 14);
	lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_pad_all(bar, 2, 0);
	lv_bar_set_range(bar, 0, 100);
	lv_bar_set_value(bar, 0, LV_ANIM_OFF);
	g_write_bar = bar;   /* updated by the writer progress callback */
	/* Visible track (lighter than the card) + accent indicator. The indicator
	 * needs an explicit bg_opa too, else it can render transparent. Round ends
	 * (Yaru style) on both track and indicator. */
	lv_obj_set_style_bg_color(bar, YARU_ACCENT, LV_PART_INDICATOR);
	lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
	lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(bar, YARU_BORDER_LIGHT, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);

	g_write_status = make_label(content, "Preparing…",
				    &lv_font_ubuntu_R_14, YARU_FG);

	lv_obj_t * btns = make_button_row(content);

	/* Cancel aborts the in-flight write (the writer checks the flag between
	 * chunks); the disk is left partially written, as the confirmation
	 * dialog already warned. */
	lv_obj_t * cancel = make_button(btns, "Cancel", false);
	lv_obj_add_event_cb(cancel, ev_write_cancel, LV_EVENT_CLICKED, NULL);
	cancel_btns[SCREEN_WRITING] = cancel;
}

/* VERIFY screen: same layout as WRITING but titled "Verifying image", with
 * its own progress bar + status (g_verify_bar / g_verify_status) updated by
 * the verify progress callback. Cancel aborts the verify (read-only, safe). */
static void build_verify(void)
{
	cur_group = scr_group[SCREEN_VERIFY];
	scr_verify = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(scr_verify, YARU_BG, 0);
	lv_obj_set_style_bg_opa(scr_verify, LV_OPA_TRANSP, 0);

	lv_obj_t * card = make_card(scr_verify);
	card_objs[SCREEN_VERIFY] = card;

	lv_obj_t * content = make_dialog_header(card, "Verifying installation");

	/* Description line: names the target disk being checked. The screen is
	 * built once at startup, so ev_verify refreshes the text before the
	 * verify starts (the target can only change on the SELECT/CONFIRM
	 * screens, which cannot be reached from here). */
	g_verify_desc = make_label(content, "",
				   &lv_font_ubuntu_M_16, YARU_FG);

	lv_obj_t * bar = lv_bar_create(content);
	lv_obj_set_size(bar, LV_PCT(100), 14);
	lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_pad_all(bar, 2, 0);
	lv_bar_set_range(bar, 0, 100);
	lv_bar_set_value(bar, 0, LV_ANIM_OFF);
	g_verify_bar = bar;   /* updated by the verify progress callback */
	lv_obj_set_style_bg_color(bar, YARU_ACCENT, LV_PART_INDICATOR);
	lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
	lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(bar, YARU_BORDER_LIGHT, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);

	g_verify_status = make_label(content, "Preparing…",
				    &lv_font_ubuntu_R_14, YARU_FG);

	lv_obj_t * btns = make_button_row(content);

	lv_obj_t * cancel = make_button(btns, "Cancel", false);
	lv_obj_add_event_cb(cancel, ev_verify_cancel, LV_EVENT_CLICKED, NULL);
	cancel_btns[SCREEN_VERIFY] = cancel;
}

static void build_done(void)
{
	cur_group = scr_group[SCREEN_DONE];
	scr_done = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(scr_done, YARU_BG, 0);
	lv_obj_set_style_bg_opa(scr_done, LV_OPA_TRANSP, 0);

	lv_obj_t * card = make_card(scr_done);
	card_objs[SCREEN_DONE] = card;

	lv_obj_t * content = make_dialog_header(card, "Installation complete");

	/* Content: green success check + message. */
	lv_obj_t * body = lv_obj_create(content);
	lv_obj_set_size(body, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(body, 0, 0);
	lv_obj_set_style_pad_all(body, 0, 0);
	lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(body, 14, 0);
	lv_obj_t * check = make_icon(body, &img_object_select_symbolic_32);
	/* Recolor the check mark to Yaru success green (the source SVG is grey). */
	lv_obj_set_style_image_recolor(check, YARU_SUCCESS, 0);
	lv_obj_set_style_image_recolor_opa(check, LV_OPA_COVER, 0);
	lv_obj_t * col = lv_obj_create(body);
	lv_obj_set_size(col, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(col, 0, 0);
	lv_obj_set_style_pad_all(col, 0, 0);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(col, 6, 0);
	make_label(col, "Ubuntu Core installed successfully",
		   &lv_font_ubuntu_R_14, YARU_FG);
	/* Remind the user to remove the install media, otherwise the next boot
	 * loads the installer again instead of the fresh system. */
	make_label(col, "Remove the install media before restarting.",
		   &lv_font_ubuntu_R_14, YARU_FG_INSENSITIVE);

	lv_obj_t * btns = make_button_row(content);
	/* "Verify" re-reads what was written and byte-compares it against the
	 * source (optional, user-decided). "Restart now" reboots. Verify is the
	 * secondary action, so it is a normal (non-primary) button. */
	lv_obj_t * verify = make_button(btns, "Verify", false);
	lv_obj_add_event_cb(verify, ev_verify, LV_EVENT_CLICKED, NULL);
	lv_obj_t * restart = make_button(btns, "Restart now", true);
	lv_obj_add_event_cb(restart, ev_restart, LV_EVENT_CLICKED, NULL);
}

static void build_error(void)
{
	cur_group = scr_group[SCREEN_ERROR];
	scr_error = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(scr_error, YARU_BG, 0);
	lv_obj_set_style_bg_opa(scr_error, LV_OPA_TRANSP, 0);

	lv_obj_t * card = make_card(scr_error);
	card_objs[SCREEN_ERROR] = card;

	lv_obj_t * content = make_dialog_header(card, "Installation failed");

	/* Content: error icon + detail. */
	lv_obj_t * body = lv_obj_create(content);
	lv_obj_set_size(body, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(body, 0, 0);
	lv_obj_set_style_pad_all(body, 0, 0);
	lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_set_style_pad_column(body, 14, 0);
	make_icon(body, &img_dialog_error_symbolic_32);
	/* Destructive red (#c7162b) is too dark on the dark card; Yaru's warning
	 * orange (#f99b11) reads clearly while still signalling a problem.
	 * The text is replaced with the real writer error on failure. */
	g_error_detail = make_label(body, "An error occurred during the write.",
				    &lv_font_ubuntu_R_14, YARU_WARNING);

	lv_obj_t * btns = make_button_row(content);
	lv_obj_t * restart = make_button(btns, "Restart", false);
	lv_obj_add_event_cb(restart, ev_restart, LV_EVENT_CLICKED, NULL);
}

/*---- Public API ---------------------------------------------------------*/

#define CARD_ANIM_MS 200

static void card_slide_x_cb(void * var, int32_t v)
{
	lv_obj_set_x((lv_obj_t *)var, v);
}


/* Persistent full-screen wallpaper on the bottom layer, so it shows behind
 * every screen (screens are transparent). Stretched to the display size. */
static void create_wallpaper(lv_display_t * disp)
{
	wallpaper_obj = lv_image_create(lv_layer_bottom());
	lv_image_set_src(wallpaper_obj, &img_wallpaper);
	/* COVER keeps the aspect ratio and fills the whole widget area, cropping
	 * any overflow: full-screen wallpaper at any display resolution. */
	lv_image_set_align(wallpaper_obj, LV_IMAGE_ALIGN_COVER);
	lv_obj_set_size(wallpaper_obj, lv_display_get_horizontal_resolution(disp),
			lv_display_get_vertical_resolution(disp));
	lv_obj_align(wallpaper_obj, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_bg_opa(wallpaper_obj, LV_OPA_TRANSP, 0);
}

/*---- M4: writer worker thread + UI-thread callbacks --------------------- */

/* Progress callback, runs on the WRITER thread. Throttled to ~10 Hz and
 * marshalled to the UI thread via lv_async_call (LVGL is not thread-safe). */
static void writer_progress(uint64_t done, uint64_t total, void * user)
{
	(void)user;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Throttle: only post at most ~10 Hz, or on the final chunk. */
	long ms = (now.tv_sec - g_prog_last.tv_sec) * 1000L +
		  (now.tv_nsec - g_prog_last.tv_nsec) / 1000000L;
	bool final = (total > 0 && done >= total);
	if(!final && ms < 100) return;

	g_prog_last = now;
	uint64_t delta = done - g_prog_last_done;
	struct timespec dt = now;
	/* speed over the last interval */
	double secs = (dt.tv_sec - g_prog_last_t.tv_sec) +
		      (dt.tv_nsec - g_prog_last_t.tv_nsec) / 1e9;
	double mbs = 0.0;
	if(secs > 0.0 && g_prog_last_t.tv_sec != 0)
		mbs = (double)delta / secs / 1e6;
	g_prog_last_done = done;
	g_prog_last_t = now;

	/* Pack the values for the UI callback. Heap-allocated because
	 * lv_async_call takes a single void* and frees it in the callback. */
	struct prog_msg * m = malloc(sizeof(*m));
	if(m == NULL) return;
	m->done = done;
	m->total = total;
	m->mbs = mbs;
	lv_async_call(ui_write_progress_msg, m);
}

/* UI-thread callback: update the progress bar + status line. */
static void ui_write_progress_msg(void * arg)
{
	struct prog_msg * m = (struct prog_msg *)arg;
	uint64_t done = m->done, total = m->total;
	double mbs = m->mbs;
	free(m);

	if(g_write_bar != NULL && total > 0) {
		uint32_t pct = (uint32_t)(done * 100 / total);
		if(pct > 100) pct = 100;
		lv_bar_set_value(g_write_bar, pct, LV_ANIM_OFF);
	}
	if(g_write_status != NULL) {
		char dbs[32], tbs[32], sb[64];
		core_fmt_size(done, dbs, sizeof(dbs));
		core_fmt_size(total > 0 ? total : done, tbs, sizeof(tbs));
		char eta[32] = "";
		if(total > 0 && mbs > 0.0) {
			double rem = (double)(total - done) / (mbs * 1e6);
			if(rem < 0) rem = 0;
			int r = (int)rem;
			snprintf(eta, sizeof(eta), "  ·  ETA %d:%02d", r / 60, r % 60);
		}
		snprintf(sb, sizeof(sb), "%.0f MB/s%s", mbs, eta);
		char line[160];
		snprintf(line, sizeof(line), "%s / %s  ·  %s", dbs, tbs, sb);
		lv_label_set_text(g_write_status, line);
	}
}

/* UI-thread callback: the write finished. Transition to DONE or ERROR. */
static void ui_write_finish_msg(void * arg)
{
	core_write_result_t * r = (core_write_result_t *)arg;
	core_write_result_t result = *r;
	free(r);
	g_write_active = false;
	ui_write_finish(result);
}

/* Writer worker thread: run the write, post progress + the result. */
static void * writer_thread(void * arg)
{
	(void)arg;

	/* TEST HOOK: CORE_WRITE_TARGET overrides the write target (debug-only,
	 * lets the full flow be exercised against a scratch file without a real
	 * block device). Production builds leave it unset. */
	static char target_override[256];
	const char * dst = g_disks[g_confirm_disk].path;
	const char * to = getenv("CORE_WRITE_TARGET");
	if(to != NULL && to[0] != '\0') {
		snprintf(target_override, sizeof(target_override), "%s", to);
		dst = target_override;
	}

	core_writer_cfg_t cfg = {
		.src_path = g_source.path,
		.dst_path = dst,
		.src_is_xz = g_source.is_xz,
		.total_bytes = g_source.uncompressed_bytes ?
			g_source.uncompressed_bytes : g_source.bytes,
	};
	core_writer_t w = {
		.cfg = &cfg,
		.progress = writer_progress,
		.progress_user = NULL,
		.cancel_requested = &g_write_cancel,
	};

	char err[sizeof(g_write_err)] = "";
	core_write_result_t result = core_writer_run(&w, err, sizeof(err));
	snprintf(g_write_err, sizeof(g_write_err), "%s", err);

	core_write_result_t * r = malloc(sizeof(*r));
	if(r != NULL) {
		*r = result;
		lv_async_call(ui_write_finish_msg, r);
	} else {
		/* Extremely unlikely (OOM): fall back to a direct call. */
		ui_write_finish(result);
	}
	return NULL;
}

/*---- Source discovery retry (real-hardware USB timing) ------------------
 * On real hardware (especially UAS USB sticks) the source partition may not
 * be enumerated when app_init runs. This timer retries discovery every 500 ms
 * for up to SOURCE_RETRY_MAX attempts. When the image appears: update the
 * source label, rebuild the disk list (the stick is now excludable), and
 * enable the Install button. */

/* Re-enumerate disks (with the now-known source exclusion) and rebuild the
 * SELECT-screen disk list rows in place. */
static void rebuild_disk_list(void)
{
	if(g_disk_list == NULL) return;

	/* add_focusable() targets cur_group. rebuild_disk_list runs from the
	 * retry timer AFTER all screens are built, so cur_group is whatever
	 * the last build_* set it to (SCREEN_ERROR). We must point it at the
	 * SELECT group for the duration of the rebuild, then restore it. */
	lv_group_t * saved_group = cur_group;
	cur_group = scr_group[SCREEN_SELECT];

	/* Resolve the stick to exclude (now that the source is known). */
	char exclude_disk[32] = "";
	if(g_source_found && g_source.mount_device[0] != '\0') {
		core_disk_whole_name(g_source.mount_device, exclude_disk,
				     sizeof(exclude_disk));
	}

	/* Clear existing rows/messages. IMPORTANT: lv_obj_clean uses
	 * obj_delete_core which does NOT remove objects from their focus
	 * group (only lv_obj_delete does). Remove the disk-list children
	 * from the SELECT group first to avoid dangling pointers that break
	 * keyboard navigation after the rebuild. (Only the list children -
	 * the Install button and other non-list focusables stay in the
	 * group.) */
	{
		lv_group_t * grp = scr_group[SCREEN_SELECT];
		uint32_t cnt = lv_obj_get_child_count(g_disk_list);
		for(uint32_t i = 0; i < cnt; i++) {
			lv_obj_t * child = lv_obj_get_child(g_disk_list, i);
			if(child != NULL && lv_obj_get_group(child) == grp)
				lv_group_remove_obj(child);
		}
	}
	lv_obj_clean(g_disk_list);

	g_disk_count = core_disks_enumerate(g_disks, CORE_MAX_DISKS,
					    exclude_disk);
	g_selected_disk = 0;

	uint64_t need = 0;
	if(g_source_found) {
		need = g_source.uncompressed_bytes ? g_source.uncompressed_bytes
						   : g_source.bytes;
	}
	g_disk_count_visible = 0;
	int too_small = 0;
	for(int i = 0; i < g_disk_count; i++) {
		if(!core_disk_fits(&g_disks[i], need)) {
			too_small++;
			continue;
		}
		lv_obj_t * row = make_disk_row(g_disk_list, &g_disks[i]);
		lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
		g_disk_visible[g_disk_count_visible] = i;
		g_disk_count_visible++;
	}
	if(g_disk_count_visible > 0) {
		lv_obj_t * first = lv_obj_get_child(g_disk_list, 0);
		if(first != NULL) {
			lv_obj_add_state(first, LV_STATE_CHECKED);
			/* Set keyboard focus on the first row so arrow keys
			 * work immediately after the rebuild (the original
			 * build_select relies on app_init's focus setup which
			 * does not re-run here). */
			lv_group_focus_obj(first);
		}
		g_selected_disk = g_disk_visible[0];
	} else if(too_small > 0) {
		char needbuf[32];
		core_fmt_size(need, needbuf, sizeof(needbuf));
		char msg[128];
		snprintf(msg, sizeof(msg),
			 "No disk is large enough (needs %s).", needbuf);
		make_label(g_disk_list, msg, &lv_font_ubuntu_R_14,
			   YARU_FG_INSENSITIVE);
	} else {
		make_label(g_disk_list, "No installable disks found.",
			   &lv_font_ubuntu_R_14, YARU_FG_INSENSITIVE);
	}

	cur_group = saved_group;
}

static void source_retry_cb(lv_timer_t * timer)
{
	g_source_retries++;

	g_source_found = core_source_discover(&g_source);
	g_source_mount_active = g_source_found &&
				g_source.mountpoint[0] != '\0';

	if(g_source_found) {
		/* Success: update the UI and stop retrying. */
		if(g_source_label != NULL)
			lv_label_set_text(g_source_label, source_line());
		if(g_writing_label != NULL)
			lv_label_set_text(g_writing_label, g_source.name);
		rebuild_disk_list();
		if(btn_install_select != NULL)
			set_button_enabled(btn_install_select, true);
		lv_timer_delete(timer);
		g_source_retry_timer = NULL;
		return;
	}

	if(g_source_retries >= SOURCE_RETRY_MAX) {
		/* Give up: leave the "no image" message as-is. */
		lv_timer_delete(timer);
		g_source_retry_timer = NULL;
	}
}

void app_init(lv_display_t * disp)
{
	(void)disp;
	create_wallpaper(disp);
	create_cursor();
	create_focus_ring();
	setup_keyboard();

	/* Decision A: discover the install source image once, up front. */
	g_source_found = core_source_discover(&g_source);
	g_source_mount_active = g_source_found && g_source.mountpoint[0] != '\0';

	build_select();

	/* Real-hardware timing: on machines with UAS USB sticks (or slow
	 * enumeration) the source partition may not be ready yet. Start a
	 * retry timer that re-checks every 500 ms for up to ~15 s and updates
	 * the UI as soon as the image appears. (On the nested-QEMU harness the
	 * source is a virtio disk and is always ready instantly, so the timer
	 * never fires there.) Created AFTER build_select so g_source_label is
	 * already set when the first tick fires. */
	if(!g_source_found) {
		g_source_retries = 0;
		g_source_retry_timer = lv_timer_create(source_retry_cb, 500, NULL);
	}
	build_confirm();
	build_writing();
	build_verify();
	build_done();
	build_error();

	lv_screen_load(scr_select);

	/* Focus the first focusable object and show the ring on the INITIAL
	 * screen. This must happen AFTER the screen is loaded and laid out
	 * (focus_ring_show checks the active screen and reads coordinates), and
	 * app_goto's arrival-focus does not run for the initial screen. While
	 * nothing is focused the keypad indev drops every key
	 * (indev_keypad_proc returns early), so arrow navigation would be dead on
	 * a keyboard-only appliance. */
	lv_obj_update_layout(scr_select);
	app_focus_default(focus_group);
	/* The first focusable may ALREADY be focused (LVGL auto-focuses the first
	 * object added to a group), in which case lv_group_focus_obj() is a no-op
	 * and fires no LV_EVENT_FOCUSED, so the ring would never be drawn. Show it
	 * explicitly, exactly as the slide-completion callback does. */
	focus_ring_show(lv_group_get_focused(focus_group));
}

/* Wire a discovered indev: assign cursor (pointer) or focus group (keypad).
 * Called from the evdev discovery callback in main.c. */
void app_indev_attached(lv_indev_t * indev, lv_evdev_type_t type)
{
	/* Prefer the evdev-reported type (REL/ABS = pointer, KEY = keypad);
	 * fall back to the LVGL indev type. */
	bool is_pointer = (type == LV_EVDEV_TYPE_REL || type == LV_EVDEV_TYPE_ABS)
		|| lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER;
	bool is_keypad = (type == LV_EVDEV_TYPE_KEY)
		|| lv_indev_get_type(indev) == LV_INDEV_TYPE_KEYPAD;

	/* Diagnostic: log to /dev/kmsg so the user can check dmesg after
	 * install (no serial console available on all target hardware). */
	{
		FILE * kmsg = fopen("/dev/kmsg", "w");
		if(kmsg) {
			fprintf(kmsg, "core-installer: indev attached: evdev_type=%d "
				"lvgl_type=%d is_pointer=%d is_keypad=%d\n",
				(int)type, (int)lv_indev_get_type(indev),
				(int)is_pointer, (int)is_keypad);
			fclose(kmsg);
		}
	}

	if(is_pointer && cursor_obj) {
		lv_indev_set_cursor(indev, cursor_obj);
	}
	if(is_keypad && focus_group) {
		lv_indev_set_group(indev, focus_group);
		/* Composite USB devices (e.g. Keychron K7 Pro) create multiple
		 * evdev nodes; each discovery callback only links ITS OWN indev.
		 * Link ALL other existing keypad indevs to the current group
		 * too, so keyboard events from any of them are delivered even
		 * on the initial screen (where app_goto has not run yet). */
		lv_indev_t * other = NULL;
		while((other = lv_indev_get_next(other)) != NULL) {
			if(other != indev &&
			   lv_indev_get_type(other) == LV_INDEV_TYPE_KEYPAD) {
				lv_indev_set_group(other, focus_group);
			}
		}
	}
}

/* Focus the first focusable object of a group, if any. Used on screen entry
 * so a focus ring is visible immediately and arrow keys work without a prior
 * key press. Index 0 is a safe default on every screen (first disk row on
 * SELECT; Cancel on CONFIRM/WRITING; the primary button on DONE/ERROR). */
static void app_focus_default(lv_group_t * group)
{
	if(group == NULL || lv_group_get_obj_count(group) == 0) return;
	lv_obj_t * first = lv_group_get_obj_by_index(group, 0);
	if(first != NULL) lv_group_focus_obj(first);
}

/* Slide-animation completion: the card has settled, so re-show the focus ring
 * over the currently focused object at its correct position. */
static void card_slide_done_cb(lv_anim_t * a)
{
	(void)a;
	g_slide_active = false;
	lv_obj_t * f = lv_group_get_focused(focus_group);
	if(f != NULL) focus_ring_show(f);
}

void app_goto(app_screen_t screen)
{
	/* Already on this screen: nothing to do (prevents a pointless
	 * slide-in animation that looks like a "restart" when ESC is pressed
	 * on the SELECT screen). */
	if((int)screen == active_screen) return;

	lv_obj_t * target = NULL;
	app_screen_t prev_screen = active_screen;
	switch(screen) {
	case SCREEN_SELECT:  target = scr_select;  break;
	case SCREEN_CONFIRM: target = scr_confirm; break;
	case SCREEN_WRITING: target = scr_writing; break;
	case SCREEN_VERIFY:  target = scr_verify;  break;
	case SCREEN_DONE:    target = scr_done;    break;
	case SCREEN_ERROR:   target = scr_error;   break;
	}
	if(target == NULL) return;

	focus_ring_hide();

	/* Switch the keyboard focus to this screen's group and re-link every
	 * keypad indev to it, so tabbing only cycles this screen's controls. */
	focus_group = scr_group[screen];
	lv_group_set_default(focus_group);
	lv_indev_t * indev = NULL;
	while((indev = lv_indev_get_next(indev)) != NULL) {
		if(lv_indev_get_type(indev) == LV_INDEV_TYPE_KEYPAD) {
			lv_indev_set_group(indev, focus_group);
		}
	}

	/* Focus a default control on arrival so the focus ring is visible right
	 * away and arrow/Enter work without a prior key press. The ring itself is
	 * suppressed until the slide below settles (g_slide_active). */
	g_slide_active = true;
	app_focus_default(focus_group);

	/* Static-wallpaper transition: the wallpaper lives on the bottom layer and
	 * NEVER moves; only the card slides. Animating whole screens (the old
	 * lv_screen_load_anim MOVE_LEFT) dragged the wallpaper along, because the
	 * bottom layer is repainted in the gap between the two sliding screens.
	 *
	 * The card is positioned with an explicit x/y (not lv_obj_center's align),
	 * because animating lv_obj_set_x fights an active align and leaves the card
	 * stuck off-center. card_center_x[] caches each card's centered x. */
	lv_obj_t * old_card = (prev_screen != screen) ? card_objs[prev_screen] : NULL;
	lv_screen_load(target);
	active_screen = screen;

	lv_obj_t * card = card_objs[screen];
	if(card == NULL) return;

	lv_display_t * disp = lv_display_get_default();
	int32_t disp_w = lv_display_get_horizontal_resolution(disp);
	int32_t disp_h = lv_display_get_vertical_resolution(disp);

	/* Compute (and cache) the card's centered position with explicit coords. */
	lv_obj_update_layout(card);
	int32_t cw = lv_obj_get_width(card);
	int32_t chh = lv_obj_get_height(card);
	int32_t center_x = (disp_w - cw) / 2;
	int32_t center_y = (disp_h - chh) / 2;
	card_center_x[screen] = center_x;
	card_center_y[screen] = center_y;

	/* Drop any in-flight animations and park both cards at their center spots. */
	lv_anim_delete(card, NULL);
	lv_obj_set_align(card, LV_ALIGN_TOP_LEFT);
	lv_obj_set_pos(card, center_x, center_y);

	if(old_card != NULL) {
		lv_anim_delete(old_card, NULL);
		lv_obj_set_align(old_card, LV_ALIGN_TOP_LEFT);
		lv_obj_set_pos(old_card, card_center_x[prev_screen], card_center_y[prev_screen]);
	}

	/* Slide: new card in from the right, old card out to the left, over the
	 * static wallpaper. */
	if(old_card != NULL) {
		lv_anim_t ao;
		lv_anim_init(&ao);
		lv_anim_set_var(&ao, old_card);
		lv_anim_set_exec_cb(&ao, card_slide_x_cb);
		lv_anim_set_values(&ao, card_center_x[prev_screen],
				   card_center_x[prev_screen] - disp_w);
		lv_anim_set_duration(&ao, CARD_ANIM_MS);
		lv_anim_set_path_cb(&ao, lv_anim_path_ease_in_out);
		lv_anim_start(&ao);
	}

	lv_anim_t an;
	lv_anim_init(&an);
	lv_anim_set_var(&an, card);
	lv_anim_set_exec_cb(&an, card_slide_x_cb);
	lv_anim_set_values(&an, center_x + disp_w, center_x);
	lv_anim_set_duration(&an, CARD_ANIM_MS);
	lv_anim_set_path_cb(&an, lv_anim_path_ease_in_out);
	lv_anim_set_completed_cb(&an, card_slide_done_cb);
	lv_anim_start(&an);
}