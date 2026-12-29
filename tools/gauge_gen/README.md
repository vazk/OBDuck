# gauge_gen

The generator that writes `schema/gauge_styles/` and `schema/gauge_catalogue/`. Golden images are never edited by hand: change a constant here and rebuild.

| File | What it does |
| --- | --- |
| `gen.py` | Holds the unit table, the fonts, and the palettes and geometry of all seven styles. Draws all nine kinds in every state and writes, per style, `style.json`, `kinds/*.svg`, `renders/index.json` and `NOTES.md`, plus the catalogue thumbnails and `gauge_styles/index.json`. |
| `render.py` | Turns the planned drawings into 466 × 466 PNG files with the real fonts, using headless Chromium. |
| `system.py` | Draws the three style-independent screens into `gauge_styles/_system/`. |
| `catalogue.py` | Writes `types.json`, `design_rules.json`, the example screens and `EDITOR_NOTES.md` into `schema/gauge_catalogue/`. It takes units, palettes, slots and content shapes from `gen.py`, and fails if any example screen or default type breaks the layout rules. |
| `EDITOR_NOTES.md` | The source of the catalogue's editor notes. Edit it here. |
| `package.json`, `requirements.txt` | Pinned font packages and Playwright. |

## Rebuild

Run from the repository root.

```
npm install --prefix tools/gauge_gen
pip install -r tools/gauge_gen/requirements.txt
playwright install chromium
python3 tools/gauge_gen/gen.py .
python3 tools/gauge_gen/render.py . tools/gauge_gen/node_modules
python3 tools/gauge_gen/system.py . tools/gauge_gen/node_modules
python3 tools/gauge_gen/catalogue.py .
```

Playwright 1.63.0 installs Chromium 153.0.8010.12 (its headless shell, revision 1243). The golden images were rendered with it on macOS. Text edges can differ by a pixel on another Chromium build or operating system; geometry and colours do not.

Every file is written as UTF-8 with `\n` line ends.
