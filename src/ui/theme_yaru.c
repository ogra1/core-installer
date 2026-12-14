/* theme_yaru.c - Yaru dark theme for core-installer (LVGL).
 *
 * Strategy (per DESIGN.md §5.2): initialise lv_theme_default with the
 * Yaru accent colours, then layer a custom apply_cb on top that adds the
 * Yaru-specific widget styling (flat-ish buttons, 6 px radius, 1 px
 * borders, accent-filled primary buttons, generous padding).
 *
 * The apply_cb runs for every themed object; we branch on the object's
 * class to apply per-widget tweaks.
 */

#include "theme_yaru.h"

/*---- Shared styles (static so they outlive the call) -------------------*/

static lv_style_t style_scr;        /* screen background */
static lv_style_t style_card;       /* card / container */
static lv_style_t style_btn;        /* default button */
static lv_style_t style_btn_primary;/* accent-filled button */
static lv_style_t style_btn_destructive;
static lv_style_t style_label;      /* default text */
static lv_style_t style_btn_hover;  /* button hover (pointer over) */
static lv_style_t style_scrollbar;         /* list scrollbar (LV_PART_SCROLLBAR) */
static lv_style_t style_scrollbar_scrolled; /* ...more opaque once scrolled */

static bool styles_inited = false;

static void styles_init(void)
{
	if(styles_inited) return;

	/* Screen: Yaru window bg, fg text, Ubuntu font. */
	lv_style_init(&style_scr);
	lv_style_set_bg_color(&style_scr, YARU_BG);
	lv_style_set_bg_opa(&style_scr, LV_OPA_COVER);
	lv_style_set_text_color(&style_scr, YARU_FG);
	lv_style_set_text_font(&style_scr, &lv_font_ubuntu_R_16);
	lv_style_set_radius(&style_scr, 0);

	/* Card / container: base bg, subtle border, 6 px radius. */
	lv_style_init(&style_card);
	lv_style_set_bg_color(&style_card, YARU_BASE);
	lv_style_set_bg_opa(&style_card, LV_OPA_COVER);
	lv_style_set_border_color(&style_card, YARU_BORDER);
	lv_style_set_border_width(&style_card, 1);
	lv_style_set_radius(&style_card, 6);
	lv_style_set_pad_all(&style_card, 16);

	/* Default button: hover-ish bg, 1 px border, 6 px radius, padding. */
	lv_style_init(&style_btn);
	lv_style_set_bg_color(&style_btn, YARU_HOVER);
	lv_style_set_bg_opa(&style_btn, LV_OPA_COVER);
	lv_style_set_border_color(&style_btn, YARU_BORDER_LIGHT);
	lv_style_set_border_width(&style_btn, 1);
	lv_style_set_radius(&style_btn, 6);
	lv_style_set_pad_all(&style_btn, 10);
	lv_style_set_text_color(&style_btn, YARU_FG);
	lv_style_set_text_font(&style_btn, &lv_font_ubuntu_M_14);

	/* Primary button: accent fill, white text, no border. */
	lv_style_init(&style_btn_primary);
	lv_style_set_bg_color(&style_btn_primary, YARU_ACCENT);
	lv_style_set_bg_opa(&style_btn_primary, LV_OPA_COVER);
	lv_style_set_border_width(&style_btn_primary, 0);
	lv_style_set_radius(&style_btn_primary, 6);
	lv_style_set_pad_all(&style_btn_primary, 10);
	lv_style_set_text_color(&style_btn_primary, YARU_ACCENT_FG);
	lv_style_set_text_font(&style_btn_primary, &lv_font_ubuntu_M_14);

	/* Destructive button: red fill. */
	lv_style_init(&style_btn_destructive);
	lv_style_set_bg_color(&style_btn_destructive, YARU_DESTRUCTIVE);
	lv_style_set_bg_opa(&style_btn_destructive, LV_OPA_COVER);
	lv_style_set_border_width(&style_btn_destructive, 0);
	lv_style_set_radius(&style_btn_destructive, 6);
	lv_style_set_pad_all(&style_btn_destructive, 10);
	lv_style_set_text_color(&style_btn_destructive, YARU_ACCENT_FG);
	lv_style_set_text_font(&style_btn_destructive, &lv_font_ubuntu_M_14);

	/* Labels: inherit fg + Ubuntu font. */
	lv_style_init(&style_label);
	lv_style_set_text_color(&style_label, YARU_FG);
	lv_style_set_text_font(&style_label, &lv_font_ubuntu_R_16);

	/* Button hover (pointer over): lighten the bg slightly. */
	lv_style_init(&style_btn_hover);
	lv_style_set_bg_color(&style_btn_hover, lv_color_lighten(YARU_HOVER, 30));
	lv_style_set_bg_opa(&style_btn_hover, LV_OPA_COVER);

	/* List scrollbar: thin, light-grey, rounded - Yaru/GNOME look. Applied to
	 * LV_PART_SCROLLBAR in yaru_apply_cb (the default theme's scrollbar style
	 * is NOT applied because we replace its apply cb; without this the part's
	 * bg_opa stays 0 and lv_obj_get_scrollbar_area() skips drawing entirely). */
	lv_style_init(&style_scrollbar);
	lv_style_set_bg_color(&style_scrollbar, YARU_FG_INSENSITIVE);
	lv_style_set_bg_opa(&style_scrollbar, LV_OPA_40);
	lv_style_set_radius(&style_scrollbar, LV_RADIUS_CIRCLE);
	lv_style_set_width(&style_scrollbar, 6);
	lv_style_set_pad_all(&style_scrollbar, 4);

	/* Once the list is being scrolled, make the thumb more visible. */
	lv_style_init(&style_scrollbar_scrolled);
	lv_style_set_bg_color(&style_scrollbar_scrolled, YARU_FG_INSENSITIVE);
	lv_style_set_bg_opa(&style_scrollbar_scrolled, LV_OPA_COVER);
	lv_style_set_radius(&style_scrollbar_scrolled, LV_RADIUS_CIRCLE);
	lv_style_set_width(&style_scrollbar_scrolled, 6);
	lv_style_set_pad_all(&style_scrollbar_scrolled, 4);

	styles_inited = true;
}

/*---- Apply callback ----------------------------------------------------*/

static void yaru_apply_cb(lv_theme_t * theme, lv_obj_t * obj)
{
	(void)theme;

	if(lv_obj_check_type(obj, &lv_obj_class)) {
		/* Base object: treat as card/container. */
		lv_obj_add_style(obj, &style_card, 0);
	}

	if(lv_obj_check_type(obj, &lv_button_class)) {
		lv_obj_add_style(obj, &style_btn, 0);
		lv_obj_add_style(obj, &style_btn_hover, LV_STATE_HOVERED);
		/* Focus is indicated by the top-layer ring overlay (app.c), not an
		 * outline style, so it is always drawn above neighbouring widgets. */
	}

	if(lv_obj_check_type(obj, &lv_label_class)) {
		lv_obj_add_style(obj, &style_label, 0);
	}

	/* NOTE: the scrollbar style is NOT applied here globally. LVGL containers
	 * are scrollable-by-default, and several dialogs have incidental overflow
	 * (e.g. the CONFIRM row layout), so a global LV_PART_SCROLLBAR style made
	 * those render a stray scrollbar. Only objects that are meant to scroll get
	 * it, via theme_yaru_style_scrollbar() (called by the disk list). */
}

void theme_yaru_style_scrollbar(lv_obj_t * obj)
{
	if(obj == NULL) return;
	lv_obj_add_style(obj, &style_scrollbar, LV_PART_SCROLLBAR);
	lv_obj_add_style(obj, &style_scrollbar_scrolled,
			 LV_PART_SCROLLBAR | LV_STATE_SCROLLED);
}

/*---- Public API --------------------------------------------------------*/

void theme_yaru_init(lv_display_t * disp)
{
	styles_init();

	/* Initialise the default theme with Yaru accent + dark mode + Ubuntu
	 * font as the base font. */
	lv_theme_t * base = lv_theme_default_init(
		disp,
		YARU_ACCENT,    /* primary */
		YARU_FG,         /* secondary */
		true,            /* dark */
		&lv_font_ubuntu_R_16);

	if(base == NULL) return;

	/* Layer our Yaru-specific styling on top. */
	lv_theme_set_apply_cb(base, yaru_apply_cb);

	lv_display_set_theme(disp, base);
}