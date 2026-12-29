/*
 * LVGL 9.6.0 configuration for the HOST build of gauge_render only.
 *
 * The Gauge's own configuration is ESP-IDF's sdkconfig (fw_gauge/sdkconfig.defaults). Every option
 * that changes what a pixel looks like is set here to the Gauge's value, so the host render harness
 * draws what the Gauge draws: RGB565, the software renderer with its complex (anti-aliased) paths,
 * float coordinates, compressed fonts and Tiny TTF. lv_conf_internal.h gives every option not named
 * here its default, which is also ESP-IDF's Kconfig default.
 *
 * Two differences, both host-only and neither visible in a pixel:
 *   - LVGL's pool is one 8 MB pool, not the Gauge's 40 KB internal pool and its PSRAM pools,
 *     because the harness decodes and encodes 466 px PNG images through it, and the TrueType value
 *     fonts' caches are in it too. gauge_render_test measures the renderer's own peak separately.
 *   - LodePNG is on, for the harness's golden images.
 */

#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_USE_STDLIB_MALLOC LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_STRING LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_BUILTIN
#define LV_MEM_SIZE (8u * 1024u * 1024u)

#define LV_USE_OS LV_OS_NONE

#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565
#define LV_DEF_REFR_PERIOD 20
#define LV_DPI_DEF 130

#define LV_USE_DRAW_SW 1
#define LV_DRAW_SW_COMPLEX 1

/* fw_gauge/sdkconfig.defaults: CONFIG_LV_USE_FLOAT and CONFIG_LV_USE_FONT_COMPRESSED. */
#define LV_USE_FLOAT 1
#define LV_USE_FONT_COMPRESSED 1

#define LV_USE_LOG 0
#define LV_USE_ASSERT_NULL 1
#define LV_USE_ASSERT_MALLOC 1

/* fw_gauge/sdkconfig.defaults: CONFIG_LV_USE_TINY_TTF and its cache sizes, for the TrueType value
 * fonts (D-102). fonts.cpp passes its own glyph cache size; the kerning cache is this one. Both
 * value-font builds are compiled here, so Tiny TTF is always on. */
#define LV_USE_TINY_TTF 1
#define LV_TINY_TTF_CACHE_GLYPH_CNT 16
#define LV_TINY_TTF_CACHE_KERNING_CNT 256

#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_DEFAULT &lv_font_montserrat_14

#define LV_USE_LODEPNG 1

#endif /* LV_CONF_H */
