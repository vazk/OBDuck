# GV6: the font spike

GV6 of [`04-gauge-v2.md`](04-gauge-v2.md) compares LVGL 9's TrueType renderer, Tiny TTF, with
bitmap fonts from `lv_font_conv`. This file decides nothing. The decision is a `D-nnn` for the
owner after the board run.

Written on 2026-12-28. **The host half is done. The board half is not:** no Gauge was attached.
The spike firmware is built and has never run.

| Part | State |
|---|---|
| Flash per face, measured with `lv_font_conv` | Done, on the host |
| Subset TTF size per face | Done, on the host |
| Image size with option A linked | Done: the spike image links all 19 faces |
| Draw time, cache size, steady-state allocation | **Pending the board run** |

## 1. What the host measured

`tools/fonts/measure_fonts.py` converts each value face with `lv_font_conv` 1.5.3. It compiles
each font with ESP-IDF v5.5.5's `xtensa-esp32s3-elf-gcc -Os` against LVGL 9.6.0's headers, and
counts every allocated section of the object: the glyph bitmaps, the glyph descriptors, the
character maps, the kerning tables and the font structures. That is what the linker places in
flash. The spike image's link map agrees with it to within 63 bytes over all 57 option A fonts.
Two runs print the same numbers.

Value glyphs are `0123456789.-+:`. RLE is `lv_font_conv`'s compression, which LVGL decodes when
`LV_USE_FONT_COMPRESSED` is on. Raw is `--no-compress`. KB is 1,024 bytes.

### The options

Value faces at 140, 84 and 44 px. The labels are not included.

| Option | Faces | bpp | RLE | Raw | Spec estimate |
|---|---|---|---|---|---|
| A. Every palette keeps its face | 19 | 4 | **279.4 KB** | 999.1 KB | about 1.5 MB |
| B. One face per style | 7 | 4 | 96.7 KB | 344.6 KB | about 0.6 MB |
| C. Option A at 2 bpp | 19 | 2 | 183.5 KB | 507.6 KB | about 0.8 MB |

Option B's faces are each style's first palette's: `nunito_800`, `barlow_condensed_600`,
`orbitron_600`, `bebas_neue_400`, `teko_600`, `saira_condensed_600` and `inter_300`.

- **The spec's estimate was high.** Raw option A is two thirds of it, and RLE option A is a
  fifth. RLE saves 72% at 4 bpp.
- **Labels.** Montserrat 500 at 28 and 34 px, printable ASCII plus U+00B0, adds 20.4 KB at 4 bpp
  RLE or 32.2 KB raw.
- **A 200 px step.** The gear digit and the intake temperature are drawn near 200 px. A 200 px
  size for all 19 faces adds 243.7 KB at 4 bpp RLE, or 1,359.6 KB raw.
- **Tiny TTF.** All 19 faces cut to the 14 glyphs are 50,928 bytes, 49.7 KB, and serve every
  size. Option B's 7 are 18.7 KB. LVGL's Tiny TTF code adds 17.5 KB.

### The image

| Image | Bytes | Of the 3 MB factory app |
|---|---|---|
| `fw_gauge` at `feat/gaugev2` f2919cf, no new fonts | 1,386,224 | 44.1% |
| The spike image (A RLE, labels, 3 more bitmaps, 1 TTF, no radio) | 973,888 | 31.0% |
| `fw_gauge` plus A at 4 bpp RLE and the labels | 1,693,242 | **53.8%** |
| `fw_gauge` plus A at 4 bpp raw and the labels | 2,442,348 | 77.6% |
| `fw_gauge` plus A and a 200 px step, all 4 bpp RLE, and the labels | 1,942,751 | 61.8% |
| `fw_gauge` plus A and a 200 px step, all 4 bpp raw, and the labels | 3,834,559 | 121.9%: does not fit |

The rows after the second add the measured font bytes to the product image. **Option A fits the
3 MB factory app** at 4 bpp, RLE or raw. With RLE it also fits with a 200 px step.

### Per face, three sizes

Bytes per face for 140 + 84 + 44 px, the 200 px size alone, and the subset TTF.

| `font_id` | 4 bpp RLE | 4 bpp raw | 2 bpp RLE | 2 bpp raw | 200 px 4 bpp RLE | 200 px 4 bpp raw | Subset TTF |
|---|---|---|---|---|---|---|---|
| nunito_800 | 18857 | 61498 | 12113 | 31133 | 16533 | 84213 | 2996 |
| outfit_500 | 17387 | 55515 | 11601 | 28361 | 14651 | 74989 | 2800 |
| inter_600 | 19411 | 62051 | 12736 | 31553 | 16577 | 84446 | 3312 |
| manrope_700 | 16719 | 55973 | 11096 | 28436 | 13948 | 75820 | 2712 |
| barlow_condensed_600 | 14390 | 42274 | 9074 | 21581 | 12234 | 57172 | 3232 |
| oswald_500 | 16269 | 53346 | 10143 | 27098 | 13950 | 72973 | 2724 |
| jost_500 | 17909 | 58291 | 11806 | 29549 | 15590 | 78924 | 2660 |
| russo_one_400 | 13755 | 64049 | 9290 | 32483 | 12347 | 86734 | 2276 |
| orbitron_600 | 12247 | 74976 | 8900 | 37843 | 12141 | 102560 | 2568 |
| audiowide_400 | 14288 | 67874 | 10017 | 34455 | 13745 | 93860 | 3012 |
| bebas_neue_400 | 12337 | 38241 | 7794 | 19471 | 10439 | 51450 | 2144 |
| space_grotesk_600 | 17799 | 59593 | 11741 | 30322 | 15284 | 81354 | 2816 |
| teko_600 | 9491 | 39249 | 6453 | 19977 | 7799 | 53166 | 2464 |
| saira_condensed_700 | 13055 | 43528 | 7920 | 22145 | 10950 | 59305 | 2472 |
| share_tech_mono_400 | 11266 | 38987 | 7402 | 19846 | 9622 | 52736 | 2200 |
| saira_condensed_600 | 13364 | 41952 | 7974 | 21357 | 11203 | 57110 | 2460 |
| chakra_petch_600 | 12150 | 54699 | 8839 | 27809 | 10822 | 74882 | 2304 |
| inter_300 | 18375 | 54681 | 11731 | 27869 | 17068 | 73956 | 3300 |
| jetbrains_mono_500 | 17086 | 56333 | 11259 | 28519 | 14606 | 76561 | 2476 |

### Per face and size

| `font_id` | 140 RLE | 84 RLE | 44 RLE | 140 raw | 84 raw | 44 raw | 140 2bpp RLE | 84 2bpp RLE | 44 2bpp RLE | 140 2bpp raw | 84 2bpp raw | 44 2bpp raw |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| nunito_800 | 10413 | 5880 | 2564 | 41733 | 15377 | 4388 | 6759 | 3753 | 1601 | 20993 | 7817 | 2323 |
| outfit_500 | 9791 | 5145 | 2451 | 37604 | 13758 | 4153 | 6577 | 3433 | 1591 | 19003 | 7080 | 2278 |
| inter_600 | 10871 | 5926 | 2614 | 41991 | 15632 | 4428 | 7177 | 3897 | 1662 | 21172 | 7993 | 2388 |
| manrope_700 | 9288 | 5078 | 2353 | 37825 | 13963 | 4185 | 6212 | 3367 | 1517 | 19062 | 7130 | 2244 |
| barlow_condensed_600 | 8231 | 4214 | 1945 | 28522 | 10558 | 3194 | 5237 | 2651 | 1186 | 14409 | 5427 | 1745 |
| oswald_500 | 9232 | 4811 | 2226 | 36032 | 13327 | 3987 | 5801 | 2990 | 1352 | 18158 | 6806 | 2134 |
| jost_500 | 10114 | 5360 | 2435 | 39326 | 14691 | 4274 | 6742 | 3512 | 1552 | 19798 | 7480 | 2271 |
| russo_one_400 | 7559 | 4250 | 1946 | 43404 | 16101 | 4544 | 5164 | 2829 | 1297 | 21855 | 8203 | 2425 |
| orbitron_600 | 7245 | 3308 | 1694 | 50903 | 18663 | 5410 | 5366 | 2336 | 1198 | 25572 | 9451 | 2820 |
| audiowide_400 | 8081 | 4117 | 2090 | 46085 | 16760 | 5029 | 5720 | 2859 | 1438 | 23217 | 8552 | 2686 |
| bebas_neue_400 | 7061 | 3601 | 1675 | 25814 | 9549 | 2878 | 4495 | 2269 | 1030 | 13023 | 4892 | 1556 |
| space_grotesk_600 | 9891 | 5432 | 2476 | 40212 | 15062 | 4319 | 6596 | 3563 | 1582 | 20282 | 7706 | 2334 |
| teko_600 | 5174 | 2911 | 1406 | 26387 | 9891 | 2971 | 3593 | 1928 | 932 | 13312 | 5065 | 1600 |
| saira_condensed_700 | 7271 | 3953 | 1831 | 29424 | 10829 | 3275 | 4474 | 2346 | 1100 | 14838 | 5541 | 1766 |
| share_tech_mono_400 | 6261 | 3386 | 1619 | 26269 | 9780 | 2938 | 4221 | 2166 | 1015 | 13253 | 5008 | 1585 |
| saira_condensed_600 | 7540 | 3989 | 1835 | 28260 | 10512 | 3180 | 4546 | 2328 | 1100 | 14256 | 5383 | 1718 |
| chakra_petch_600 | 6595 | 3692 | 1863 | 36867 | 13729 | 4103 | 4854 | 2678 | 1307 | 18586 | 7018 | 2205 |
| inter_300 | 10230 | 5548 | 2597 | 36907 | 13751 | 4023 | 6662 | 3476 | 1593 | 18629 | 7053 | 2187 |
| jetbrains_mono_500 | 9755 | 5017 | 2314 | 38224 | 13952 | 4157 | 6567 | 3230 | 1462 | 19228 | 7094 | 2197 |

Montserrat 500, printable ASCII plus U+00B0:

| Size | 4 bpp RLE | 4 bpp raw | 2 bpp RLE | 2 bpp raw |
|---|---|---|---|---|
| 28 px | 9043 | 13666 | 5526 | 7290 |
| 34 px | 11820 | 19348 | 6998 | 10130 |

### The Tiny TTF cache, estimated from the bitmaps

Tiny TTF keeps each rendered glyph as an 8-bit alpha bitmap, one cache per font object, and a
font object has one size. A raw 4 bpp bitmap holds the same pixels at half a byte each, so the
cache is about twice its glyph bitmap. For `nunito_800` that is about 119 KB for 44, 84 and
140 px together, and 164 KB more for 200 px. The largest face, `orbitron_600`, is about 145 KB
and 200 KB. This leaves out LVGL's per-entry overhead. The board run measures the real figure.

## 2. Sources and licences

The faces come from `tools/gauge_gen/package.json`'s pinned `@fontsource` packages, the same
WOFF2 files the golden images and the Console use (docs/18-gauge-styles.md, *Console fonts*).
fontTools 4.62.1, with brotli 1.2.0, turns each into a TTF and cuts it to the 14 glyphs. Both are
pinned in `tools/fonts/requirements.txt`. `lv_font_conv` 1.5.3 is pinned in
`tools/fonts/package.json` and its `package-lock.json`. Nothing was fetched from a moving
branch.

Every face is under the SIL Open Font License 1.1. Five declare a Reserved Font Name:

| `font_id` | Package | Reserved Font Name |
|---|---|---|
| russo_one_400 | @fontsource/russo-one@6.0.0 | Russo |
| orbitron_600 | @fontsource/orbitron@6.0.0 | Orbitron |
| audiowide_400 | @fontsource/audiowide@6.0.0 | Audiowide |
| saira_condensed_600, saira_condensed_700 | @fontsource/saira-condensed@6.0.1 | Saira |
| share_tech_mono_400 | @fontsource/share-tech-mono@6.0.0 | Share |

The other fourteen packages (nunito, outfit, inter, manrope, barlow-condensed, oswald, jost,
bebas-neue, space-grotesk, teko, chakra-petch, jetbrains-mono, and montserrat for the labels)
declare none. `measure_fonts.py` prints each package's copyright line.

Under the OFL, a subset or a bitmap made from these fonts is a Modified Version, which may not
use a Reserved Font Name. The firmware names fonts by `font_id` only and shows no font name, so
the five can ship as long as nothing presents a converted font under its reserved name. The
licence text must go with the fonts: a licence file per face in the Console, and a notice for
the firmware. This is for the owner to confirm before GV7 ships them.

## 3. The board run

`tools/fonts/spike` is test equipment, like the protocol bench. It shares `fw_gauge`'s partition
table, so flashing it leaves the Gauge's provisioning and display slots alone, and it compiles
`fw_gauge/main/display/panel.cpp` by path. It brings the panel up as `fw_gauge` does: two
partial buffers in internal SRAM, LVGL's 40 KB internal pool, and the same flush. It adds a 1 MB
PSRAM pool to LVGL's allocator at boot. It has no radio and no product protocol.

It links option A at 4 bpp RLE and the two label sizes. It also links `nunito_800` at 140 px raw,
140 px at 2 bpp RLE and 200 px RLE, and `nunito_800` cut to 14 glyphs for Tiny TTF. Each Tiny
TTF font caches 16 glyphs.

On boot it measures once, then prints one block every 10 seconds:

| Record | What it measures |
|---|---|
| `glyph` | All 14 glyphs through LVGL's font API, first and again. For Tiny TTF, first is rasterising and again is from the cache; it also gives each font's bytes and its full cache's bytes at 44, 84, 140 and 200 px. For the bitmaps both passes decode from flash. |
| `render` | `88.8` and `-0.45` as a label at 140 and 200 px. For Tiny TTF each starts from a new font, so the first frame is cold. `render_*` is drawing alone, with the flush discarded. `frame_*` is the whole frame to the panel, last transfer included. |
| `full` | A full-screen redraw with one 140 px value, Tiny TTF and bitmap. |
| `steady` | 300 frames of changing values from warm fonts: LVGL's allocations (`lv_malloc_core` is wrapped and counted), how many landed in PSRAM, and the change in LVGL's pools and in free system heap. |
| `heap`, `pool`, `stack` | Free heap at boot, after the display, after the PSRAM pool and at the end; LVGL's pools at the end; the main task's unused stack. |

What it answers:

- **Draw time.** A 140 px and a 200 px value from a cold and from a warm Tiny TTF cache, against
  RLE, raw and 2 bpp bitmaps, set against the 20 ms frame budget.
- **Cache size** for three sizes, measured rather than estimated.
- **D-092.** Whether the caches live in a PSRAM pool reserved at boot, with no change in free
  system heap once warm. Note what the code shows already: every LVGL label draw allocates a
  glyph buffer from LVGL's own pool and frees it, for bitmap fonts as well. That never reaches
  the system heap that D-092's trace watches. `steady` counts it.

### Commands

From the repository root, on one line each. Build the fonts, then the spike:

```
npm install --prefix tools/gauge_gen && npm install --prefix tools/fonts && python3 -m pip install -r tools/fonts/requirements.txt
```

```
. ~/esp/esp-idf-v5.5.5/export.sh && python3 tools/fonts/measure_fonts.py --spike-assets build/font_spike_assets --json build/fonts/measured.json
```

```
. ~/esp/esp-idf-v5.5.5/export.sh && rm -f build/fw_gauge_font_spike/sdkconfig && idf.py -C tools/fonts/spike -B build/fw_gauge_font_spike -DSDKCONFIG=$PWD/build/fw_gauge_font_spike/sdkconfig -DIDF_TARGET=esp32s3 build
```

`measure_fonts.py` needs an LVGL tree for its headers. It uses the spike's or `fw_gauge`'s
managed component, so on a new checkout run `make firmware-build` once first, or pass `--lvgl`.

With a Gauge on USB, flash it. The directory's name starts with `fw_gauge`, so
`tools/flash_board.py` treats it as the Gauge:

```
. ~/esp/esp-idf-v5.5.5/export.sh && python3 tools/flash_board.py build/fw_gauge_font_spike
```

Read the block. Opening the port resets the board into the spike. The reader waits up to two
minutes for one complete block, saves the log, and prints the tables:

```
. ~/esp/esp-idf-v5.5.5/export.sh && python3 tools/fonts/read_spike_log.py --port /dev/cu.usbmodemXXXX --save build/fw_gauge_font_spike/spike.log
```

Or capture with `python -m serial.tools.miniterm /dev/cu.usbmodemXXXX 115200 > spike.log` and run
`python3 tools/fonts/read_spike_log.py spike.log`. The block is also on UART0, header J10.

Then put the product back:

```
. ~/esp/esp-idf-v5.5.5/export.sh && python3 tools/flash_board.py build/fw_gauge
```

The spike is not in `tools/ci/build_firmware.sh`: it needs Node and the generated fonts, which
CI does not have, and it lives only until the decision.

## 4. The board run, 2026-12-28

Run on the owner's 1.43 inch Gauge (CO5300 panel, QSPI at 40 MHz). The first two flashes crashed
in a boot loop: LVGL's TLSF refuses a pool larger than its largest block,
`1 << ceil(log2(LV_MEM_SIZE))`, which is 64 KB with the product's 40 KB pool. The 1 MB PSRAM pool
was refused, and the first glyph fetch then read a null buffer. LVGL 9.6's
`LV_MEM_POOL_EXPAND_SIZE_KILOBYTES` no longer reaches the TLSF. The spike now adds its PSRAM as
sixteen 64 KB pools, so no single LVGL allocation can exceed about 64 KB.

The block, as `read_spike_log.py` printed it:

```
=== FONT_SPIKE BEGIN 1 ===
meta lvgl=9.6.0 face=nunito_800 ttf_bytes=2996 cpu_mhz=240 lv_pool_bytes=40960 psram_pool_bytes=1048576 ttf_cache_glyphs=16 bitmap_fonts=62 value_faces=19 panel=CO5300 done=1
heap when=boot internal_free=318571 internal_largest=221184 internal_min=286540 psram_free=8386308 psram_min=8386308
heap when=display internal_free=240267 internal_largest=147456 internal_min=208220 psram_free=8386308 psram_min=8386308
heap when=pool internal_free=240267 internal_largest=147456 internal_min=208220 psram_free=7337668 psram_min=7337668
heap when=end internal_free=240267 internal_largest=147456 internal_min=208220 psram_free=7337668 psram_min=7337668
glyph font=ttf size=44 glyphs=14 first_total_us=6346 first_max_us=816 cached_total_us=106 cached_max_us=23 font_bytes=412 cache_bytes=12112 largest_box_px=884
glyph font=ttf size=84 glyphs=14 first_total_us=10770 first_max_us=1120 cached_total_us=107 cached_max_us=24 font_bytes=412 cache_bytes=34700 largest_box_px=3038
glyph font=ttf size=140 glyphs=14 first_total_us=21436 first_max_us=2121 cached_total_us=106 cached_max_us=22 font_bytes=412 cache_bytes=88496 largest_box_px=8343
glyph font=ttf size=200 glyphs=14 first_total_us=37917 first_max_us=3867 cached_total_us=116 cached_max_us=24 font_bytes=412 cache_bytes=174896 largest_box_px=16644
glyph font=bmp_4bpp_rle size=44 glyphs=14 first_total_us=2661 first_max_us=345 cached_total_us=2511 cached_max_us=235 font_bytes=0 cache_bytes=0 largest_box_px=775
glyph font=bmp_4bpp_rle size=84 glyphs=14 first_total_us=8236 first_max_us=816 cached_total_us=8120 cached_max_us=788 font_bytes=0 cache_bytes=0 largest_box_px=2928
glyph font=bmp_4bpp_rle size=140 glyphs=14 first_total_us=20568 first_max_us=1993 cached_total_us=20391 cached_max_us=1975 font_bytes=0 cache_bytes=0 largest_box_px=8160
glyph font=bmp_4bpp_raw size=140 glyphs=14 first_total_us=4399 first_max_us=431 cached_total_us=4353 cached_max_us=412 font_bytes=0 cache_bytes=0 largest_box_px=8160
glyph font=bmp_2bpp_rle size=140 glyphs=14 first_total_us=20120 first_max_us=1939 cached_total_us=19997 cached_max_us=1923 font_bytes=0 cache_bytes=0 largest_box_px=8160
glyph font=bmp_4bpp_rle size=200 glyphs=14 first_total_us=40172 first_max_us=3850 cached_total_us=40021 cached_max_us=3846 font_bytes=0 cache_bytes=0 largest_box_px=16385
render font=ttf size=140 text=88.8 first_us=11292 render_avg_us=6429 render_max_us=6462 frame_avg_us=50140 frame_max_us=54164 w=288 h=190
render font=ttf size=140 text=-0.45 first_us=16276 render_avg_us=8164 render_max_us=8192 frame_avg_us=69676 frame_max_us=69930 w=350 h=190
render font=ttf size=200 text=88.8 first_us=16273 render_avg_us=11657 render_max_us=11686 frame_avg_us=99785 frame_max_us=99929 w=412 h=272
render font=ttf size=200 text=-0.45 first_us=26444 render_avg_us=13959 render_max_us=13995 frame_avg_us=89957 frame_max_us=90396 w=500 h=272
render font=bmp_4bpp_rle size=140 text=88.8 first_us=23902 render_avg_us=22586 render_max_us=22611 frame_avg_us=26105 frame_max_us=26128 w=288 h=102
render font=bmp_4bpp_rle size=140 text=-0.45 first_us=24180 render_avg_us=22731 render_max_us=22752 frame_avg_us=29778 frame_max_us=29930 w=350 h=102
render font=bmp_4bpp_raw size=140 text=88.8 first_us=8466 render_avg_us=7116 render_max_us=7147 frame_avg_us=10675 frame_max_us=10702 w=288 h=102
render font=bmp_4bpp_raw size=140 text=-0.45 first_us=9393 render_avg_us=7795 render_max_us=7826 frame_avg_us=19948 frame_max_us=20385 w=350 h=102
render font=bmp_2bpp_rle size=140 text=88.8 first_us=23301 render_avg_us=22037 render_max_us=22053 frame_avg_us=25563 frame_max_us=25581 w=288 h=102
render font=bmp_2bpp_rle size=140 text=-0.45 first_us=23752 render_avg_us=22323 render_max_us=22350 frame_avg_us=30207 frame_max_us=35517 w=350 h=102
render font=bmp_4bpp_rle size=200 text=88.8 first_us=55097 render_avg_us=66103 render_max_us=66144 frame_avg_us=79921 frame_max_us=79927 w=412 h=146
render font=bmp_4bpp_rle size=200 text=-0.45 first_us=57671 render_avg_us=67268 render_max_us=67333 frame_avg_us=79621 frame_max_us=79936 w=500 h=146
full font=ttf size=140 text=88.8 render_avg_us=10168 frame_avg_us=109646 frame_max_us=109935
full font=bmp_4bpp_rle size=140 text=88.8 render_avg_us=33045 frame_avg_us=100372 frame_max_us=104287
steady font=ttf size=140 frames=300 frame_avg_us=61169 lv_allocs=8563 lv_allocs_psram=8563 lv_alloc_bytes=15767613 lv_used_delta=0 lv_blocks_delta=0 lv_peak_delta=0 internal_free_delta=0 psram_free_delta=0 internal_min_delta=0
steady font=ttf size=200 frames=300 frame_avg_us=90976 lv_allocs=15787 lv_allocs_psram=15787 lv_alloc_bytes=52649092 lv_used_delta=0 lv_blocks_delta=0 lv_peak_delta=0 internal_free_delta=0 psram_free_delta=0 internal_min_delta=0
steady font=bmp_4bpp_rle size=140 frames=300 frame_avg_us=29900 lv_allocs=14577 lv_allocs_psram=14577 lv_alloc_bytes=11270359 lv_used_delta=0 lv_blocks_delta=0 lv_peak_delta=0 internal_free_delta=0 psram_free_delta=0 internal_min_delta=0
pool lv_total=1085140 lv_used=365344 lv_peak=437660 lv_blocks=728 ttf_cache_bytes_44_84_140=136544
stack main_free_bytes=12028 flush_timeouts=0
=== FONT_SPIKE END ===
```

What it shows:

- **RLE is too slow for large digits.** "88.8" at 140 px takes 22.6 ms to draw from 4 bpp RLE,
  and the frame takes 26.1 ms, over the 20 ms budget before anything else is drawn. Raw 4 bpp
  takes 7.1 ms to draw and 10.7 ms for the frame. At 200 px, RLE takes 66 ms. 2 bpp RLE is no
  faster than 4 bpp RLE.
- **Tiny TTF draws as fast as raw once cached** (6.4 ms), but its label box is 190 px tall
  against the bitmap's 102 px, because its line height is the whole font's. So a frame moves
  nearly twice the pixels and takes 50 ms. Rasterising 14 glyphs costs 21 ms at 140 px. Three
  sizes of one face cache 137 KB in PSRAM.
- **The panel link is the bottleneck.** A full-screen redraw takes about 100 ms with either font,
  about 4.5 MB/s, well below what QSPI at 40 MHz could carry. A value repaint is small enough.
  A whole-widget repaint of a full-face gauge, which GV7 allows on a state change, costs about
  100 ms.
- **No allocation in steady state.** Over 300 frames per font, the system heap did not move, and
  LVGL's pools returned to where they started. LVGL allocates per draw from its own pool: 8,563
  to 15,787 allocations per 300 frames, all in the PSRAM pools.

### The panel link was waiting for the tick, not the bus

`measure_link()` sends full-width chunks straight to the panel without LVGL. Queued back to back,
a full screen goes at **18.6 MB/s**, close to what QSPI at 40 MHz carries. Sent one at a time, each
chunk took about **10 ms whatever its size**: 2 lines and 40 lines alike. That is one FreeRTOS
tick at 100 Hz.

esp_lcd's SPI IO ignores the transfer-done callback's return value. So the task waiting on the
semaphore was woken only at the next tick, not when the transfer ended. Spinning on a counter,
or yielding from the callback with `portYIELD_FROM_ISR()`, gives 2.0 ms per 40-line chunk.
`fw_gauge`'s callback now yields.

The run with the yield:

| | Before | After |
|---|---|---|
| Full-screen redraw, Tiny TTF | 110 ms | 29 ms |
| Full-screen redraw, 4 bpp RLE | 100 ms | 52 ms (RLE decoding is 34 ms of it) |
| 140 px value, Tiny TTF | 50 ms | 15 ms |
| 200 px value, Tiny TTF | 100 ms | 26 ms |
| 140 px value, 4 bpp raw | 10.7 ms | 10.8 ms (its cost is drawing, not the link) |

The "about 4.5 MB/s" and "full-screen frame about 100 ms" above were this bug, not the panel.

## 5. Recommendation

**Bitmaps, option A, 4 bpp raw.** RLE misses the frame budget on large digits, and Tiny TTF's
taller boxes double the pixels a value change sends. Raw option A with the labels makes
`fw_gauge` about 2.44 MB, 78 % of the 3 MB factory app. A 200 px step does not fit raw, so the
gear digit stays at 140 px unless the factory partition grows. That partition can grow, because
the flash is 16 MB, but it would move the provisioning partitions behind it.

With the link fixed, Tiny TTF is a fair alternative: 15 ms for a 140 px value, any size, and 26 ms
at 200 px. It costs about 137 KB of PSRAM per face for three sizes, and 21 ms the first time
each set of glyphs is rasterised. Raw bitmaps remain the faster and simpler choice. Tiny TTF is
the way to a 200 px gear digit if one is wanted. The QSPI clock (40 MHz) is no longer the first
limit; raise it only with a scope on the bus, as `board_pins.hpp` says.

## 6. The host recommendation, before the board run


**Bitmaps, option A, 4 bpp RLE.** This rests on the host numbers only. The board run can change
it.

- **Flash does not force the choice.** Option A at 4 bpp RLE is 279 KB, and `fw_gauge` with it
  and the labels is 54% of the factory app. Option B is not needed to save flash.
- **The 200 px argument is weaker than the spec says.** A 200 px RLE step for all 19 faces is
  244 KB, and the image is then 62% of the app. The gear digit and the intake temperature can
  have it without Tiny TTF.
- **Bitmaps have a fallback in flash.** If the board shows RLE decoding of a 140 or 200 px
  glyph is too slow for the 20 ms budget, raw 4 bpp option A still fits, at 78%. Raw with a
  200 px step does not fit, at 122%.
- **Tiny TTF costs RAM and adds a first-draw cost.** About 119 KB of PSRAM per face for three
  sizes, 164 KB more at 200 px, and a rasterising delay the first time each glyph is drawn,
  unless every glyph is drawn at boot. Its glyphs come from stb_truetype, not from the rasteriser
  the Console's preview and the golden images use.
- **What Tiny TTF would buy** is any size from one 3 KB file per face, which removes the size
  steps. That is worth taking only if the board shows bitmaps drawing too slowly and Tiny TTF's
  cached draws fast, with no change in free system heap once warm.

The board run decides between these. The owner then records the choice as a `D-nnn`.
