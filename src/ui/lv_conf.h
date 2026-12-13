/* lv_conf.h - core-installer appliance configuration for LVGL
 *
 * Minimal configuration: only the options core-installer cares about are
 * defined here. Everything else falls back to the defaults in
 * lvgl/config/lv_conf_internal.h.
 *
 * Selected via LV_BUILD_CONF_DIR in the top-level CMakeLists.txt
 * (which defines LV_CONF_INCLUDE_SIMPLE).
 */

#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

/*---- Memory ----------------------------------------------------------*/
/* Builtin allocator keeps the appliance self-contained (no libc malloc
 * surprises in the PID-1 initrd). Bump if the UI grows. */
#define LV_USE_STDLIB_MALLOC    LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_STRING    LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_SPRINTF   LV_STDLIB_BUILTIN
#define LV_MEM_SIZE             (192U * 1024U)
#define LV_MEM_POOL_EXPAND_SIZE 0

/*---- OS --------------------------------------------------------------*/
/* No RTOS: the app feeds the tick itself (see src/main.c). */
#define LV_USE_OS   LV_OS_NONE

/*---- Display ---------------------------------------------------------*/
/* XRGB8888 matches the dumb-buffer / simpledrm framebuffer layout. */
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888

/*---- Logging ---------------------------------------------------------*/
#define LV_USE_LOG    1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1

/*---- Images ----------------------------------------------------------*/
/* PNG decoding for icons (Yaru assets land in M2). */
#define LV_USE_LODEPNG 1

/*---- Drivers ---------------------------------------------------------*/
/* DRM display via dumb buffers (simpledrm in the appliance initrd). */
#define LV_USE_LINUX_DRM 1
#if LV_USE_LINUX_DRM
#define LV_LINUX_DRM_AUTO_BACKEND 0
#define LV_LINUX_DRM_BACKEND     LV_LINUX_DRM_BACKEND_FBDEV
#endif

/* evdev input (USB mouse/keyboard/touchscreen). */
#define LV_USE_EVDEV 1

#endif /*LV_CONF_H*/