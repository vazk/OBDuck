"""Renders the drawings planned by gen.py to 466 x 466 PNG files with the real fonts.
Usage: python3 render.py <repo_root> <node_modules>"""
import asyncio, io, json, os, sys
from playwright.async_api import async_playwright
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen
def font_css(fonts):
    return ''.join("@font-face{font-family:'%s';font-weight:%d;src:url('file://%s/@fontsource/%s/files/%s')}" % (fam, w, fonts, pkg, f) for fam, w, pkg, f in gen.FONTS.values())
def warm():
    return ''.join('<span style="font-family:\'%s\';font-weight:%d">0</span>' % (fam, w) for fam, w, _, _ in gen.FONTS.values())
async def main():
    out, fonts = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    with io.open(os.path.join(out, '_jobs.json'), encoding='utf-8') as f: jobs = json.load(f)
    page = os.path.join(out, '_page.html')
    with io.open(page, 'w', encoding='utf-8') as f:
        f.write('<!doctype html><meta charset="utf-8"><style>%s html,body{margin:0;background:#202020}svg{display:block}</style><div id="r"></div><div style="position:absolute;opacity:0">%s</div>' % (font_css(fonts), warm()))
    async with async_playwright() as p:
        b = await p.chromium.launch(); pg = await b.new_page(viewport={'width': 466, 'height': 466})
        await pg.goto('file://' + page); await pg.evaluate('document.fonts.ready')
        for style, name, svg in jobs:
            rd = os.path.join(out, 'schema', 'gauge_styles', style, 'renders'); os.makedirs(rd, exist_ok=True)
            await pg.evaluate("s => { document.getElementById('r').innerHTML = s }", svg)
            await pg.evaluate('document.fonts.ready')
            await pg.screenshot(path=os.path.join(rd, name + '.png'), clip={'x': 0, 'y': 0, 'width': 466, 'height': 466})
        await b.close()
    os.remove(page); os.remove(os.path.join(out, '_jobs.json'))
    print(len(jobs), 'rendered')
if __name__ == '__main__':
    asyncio.run(main())
