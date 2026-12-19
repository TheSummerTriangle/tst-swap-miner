#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render a Markdown page approximately as GitHub does, for design review only (SHOWCASE-001 copy of the DOC-001 renderer:
full-height captures, trimmed and palette-reduced so the previews stay small).

Local only (markdown-it-py + headless Chrome). The CSS approximates GitHub Primer; the real
GitHub rendering must still be confirmed on the draft PR. Usage: render_preview.py PAGE.md OUTDIR [PREFIX]
"""
import re, subprocess, sys, pathlib
from markdown_it import MarkdownIt
src, out = pathlib.Path(sys.argv[1]).resolve(), pathlib.Path(sys.argv[2]).resolve()
prefix = sys.argv[3] + '-' if len(sys.argv) > 3 else ''
md = MarkdownIt('gfm-like', {'html': True}).enable('table')
text = src.read_text(encoding='utf-8')
html = md.render(text)
def alert(m):
    kind, body = m.group(1), m.group(2)
    return f'<div class="alert {kind.lower()}"><p class="alert-title">{kind.title()}</p>{body}</div>'
html = re.sub(r'<blockquote>\s*<p>\[!(NOTE|TIP|WARNING)\]\s*(.*?)</blockquote>', lambda m: alert(m) if False else
              f'<div class="alert {m.group(1).lower()}"><p class="alert-title">{m.group(1).title()}</p><p>{m.group(2)}</div>', html, flags=re.S)
css = '''
:root{color-scheme:light dark;--fg:#1f2328;--bg:#fff;--mut:#59636e;--bd:#d1d9e0;--code:#f6f8fa;--link:#0969da}
@media(prefers-color-scheme:dark){:root{--fg:#f0f6fc;--bg:#0d1117;--mut:#9198a1;--bd:#3d444d;--code:#151b23;--link:#4493f8}}
body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.5 -apple-system,"Segoe UI",Helvetica,Arial,sans-serif}
.md{box-sizing:border-box;max-width:1012px;margin:0 auto;padding:32px;border:1px solid var(--bd);border-radius:6px;margin-top:16px}
@media(max-width:600px){.md{padding:16px;border-radius:0;border-left:0;border-right:0;margin-top:0}}
h1,h2,h3{font-weight:600;line-height:1.25}h1{font-size:2em;padding-bottom:.3em;border-bottom:1px solid var(--bd)}
h1[align=center]{border:0}h2{font-size:1.5em;padding-bottom:.3em;border-bottom:1px solid var(--bd);margin-top:24px}
a{color:var(--link);text-decoration:none}img{max-width:100%}
pre{background:var(--code);padding:16px;border-radius:6px;overflow:auto;font:85% ui-monospace,SFMono-Regular,Consolas,monospace;line-height:1.45}
code{background:var(--code);padding:.2em .4em;border-radius:6px;font:85% ui-monospace,SFMono-Regular,Consolas,monospace}pre code{background:none;padding:0}
table{border-collapse:collapse;display:block;overflow:auto;max-width:100%}th,td{border:1px solid var(--bd);padding:6px 13px}tr:nth-child(2n){background:var(--code)}
blockquote{margin:0;padding:0 1em;color:var(--mut);border-left:.25em solid var(--bd)}
.alert{padding:8px 16px;margin:16px 0;border-left:.25em solid;color:var(--fg)}.alert p{margin:0 0 8px}.alert-title{font-weight:600}
.note{border-color:#0969da}.note .alert-title{color:#0969da}.tip{border-color:#1a7f37}.tip .alert-title{color:#1a7f37}.warning{border-color:#9a6700}.warning .alert-title{color:#9a6700}
@media(prefers-color-scheme:dark){.note{border-color:#4493f8}.note .alert-title{color:#4493f8}.tip{border-color:#3fb950}.tip .alert-title{color:#3fb950}.warning{border-color:#d29922}.warning .alert-title{color:#d29922}}
sub{color:var(--mut)}
'''
page = f'<!doctype html><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1"><base href="file://{src.parent}/"><style>{css}</style><div class=md>{html}</div>'
out.mkdir(parents=True, exist_ok=True)
(out/f'{prefix}page.html').write_text(page, encoding='utf-8')
for name, w, h, scheme in [('desktop-light',1100,6000,1),('desktop-dark',1100,6000,0),('mobile-light',390,11000,1),('mobile-dark',390,11000,0)]:
    subprocess.run(['google-chrome','--headless=new','--no-sandbox','--hide-scrollbars','--disable-gpu',f'--window-size={w},{h}',
        f'--blink-settings=preferredColorScheme={scheme}','--force-device-scale-factor=1',f'--screenshot={out}/{prefix}{name}.png',f'file://{out}/{prefix}page.html'],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
    subprocess.run(['magick',f'{out}/{prefix}{name}.png','-trim','+repage','-bordercolor','#0d1117' if not scheme else 'white','-border','12','-strip','-colors','96',f'{out}/{prefix}{name}.png'],check=True)
(out/f'{prefix}page.html').unlink()
print('rendered', out)
