"""Draws the three style-independent full-screen states into schema/gauge_styles/_system/.
Usage: python3 system.py <out_root> <fonts_node_modules>"""
import asyncio, json, os, sys
from playwright.async_api import async_playwright
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen
FG, MU, TR, WA, BG = '#E0E0E0', '#8A8A8A', '#2A2A2A', '#FF453A', '#000000'
def t(id, y, s, size, fill): return '<text id="%s" x="233" y="%s" text-anchor="middle" font-family="Montserrat" font-weight="500" font-size="%s" fill="%s">%s</text>' % (id, y, size, fill, s)
def wrap(parts): return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 466 466" width="466" height="466"><circle id="panel" cx="233" cy="233" r="233" fill="%s"/>%s</svg>' % (BG, ''.join(parts))
SCREENS = {
 'waiting_for_vehicle': dict(when='The Hub has not been heard from. Doubles as an attract screen.',
   text=dict(line1='WAITING FOR', line2='VEHICLE'), motion='The three dots light in turn, one step per 400 ms. Only the dots repaint.',
   parts=[gen.arc('ring', 233, 233, 213, 0, 360, TR, 6), t('line1', 205, 'WAITING FOR', 28, MU), t('line2', 252, 'VEHICLE', 34, FG)] +
         ['<circle id="dot_%d" cx="%d" cy="300" r="7" fill="%s"/>' % (i + 1, 203 + i * 30, FG if i == 0 else TR) for i in range(3)]),
 'dictionary_updating': dict(when='The Gauge is receiving a new dictionary.',
   text=dict(line1='UPDATING', line2='DICTIONARY'), motion='The 90 degree arc turns once per 1.2 s. Only the ring repaints.',
   parts=[gen.arc('ring', 233, 233, 213, 0, 360, TR, 6), gen.arc('activity', 233, 233, 213, 270, 360, FG, 6), t('line1', 232, 'UPDATING', 34, FG), t('line2', 272, 'DICTIONARY', 24, MU)]),
 'incompatible': dict(when='The Gauge and the Hub cannot work together.',
   text=dict(title='INCOMPATIBLE', device_line='<DEVICE> <VERSION>, one line per device', action='UPDATE THE <DEVICE>'), motion='None.',
   parts=[t('title', 150, 'INCOMPATIBLE', 34, WA), '<line id="rule" x1="133" y1="176" x2="333" y2="176" stroke="%s" stroke-width="2.5"/>' % TR,
          t('device_1', 226, 'GAUGE 1.4.0', 28, FG), t('device_2', 266, 'HUB 2.0.1', 28, FG), t('action', 330, 'UPDATE THE GAUGE', 24, MU)]),
}
async def main():
    out, fonts = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]); d = os.path.join(out, 'schema', 'gauge_styles', '_system'); os.makedirs(d, exist_ok=True)
    fam, w, pkg, f = gen.FONTS[gen.LABEL_FONT]
    css = "@font-face{font-family:'%s';font-weight:%d;src:url('file://%s/@fontsource/%s/files/%s')}" % (fam, w, fonts, pkg, f)
    meta = dict(font=dict(family='Montserrat', weight=500, sizes_px=[34, 28, 24]), colors=dict(background=BG, foreground=FG, muted=MU, track=TR, warning=WA), screens={})
    async with async_playwright() as p:
        b = await p.chromium.launch(); pg = await b.new_page(viewport={'width': 466, 'height': 466}); page = os.path.join(out, '_p.html')
        for name, s in SCREENS.items():
            svg = wrap(s['parts']); gen.wr(os.path.join(d, name + '.svg'), svg)
            gen.wr(page, '<!doctype html><meta charset="utf-8"><style>%s html,body{margin:0;background:#202020}svg{display:block}</style>%s' % (css, svg))
            await pg.goto('file://' + page); await pg.evaluate('document.fonts.ready'); await pg.screenshot(path=os.path.join(d, name + '.png'))
            meta['screens'][name] = dict(when=s['when'], text=s['text'], motion=s['motion'], svg=name + '.svg', png=name + '.png')
        await b.close(); os.remove(page)
    gen.wj(os.path.join(d, 'system.json'), meta)
if __name__ == '__main__':
    asyncio.run(main())
