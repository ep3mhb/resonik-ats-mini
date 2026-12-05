#!/usr/bin/env python3
"""Build the Persian web manual (website/manual/fa/index.html) from docs/manual-fa/manual-fa.html.

Usage: build_manual_fa_web.py [out_dir]   (default: website/manual/fa)

The same source builds the A4 PDF (build_manual_fa.py) and this page, so they
never differ. Run it after every manual change, before build_website.py.
The cover is dropped, the contents list becomes links, images are copied next
to the page and lazy-loaded, and the A4 layout gets a screen layout on top.
"""
import re
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_manual_fa import (EN_MONTHS, FA_DIGITS, FA_MONTHS, ROOT, SRC,  # noqa: E402
                             jalali, release_date, version)

SITE = "https://resonik.mikroutik.com"

WEB_CSS = """
/* Screen layout on top of the A4 print layout */
html { font-size: 17px; line-height: 1.95; background: #fff; }
body { max-width: 50rem; margin: 0 auto; padding: 0 1.1rem 4rem; }
section.chapter, section.chapter.cont { break-before: auto; margin-top: 3rem; }
section.chapter:first-of-type { margin-top: 1.5rem; }
p { text-align: start; }
img { max-width: 100%; height: auto; }
figure img.screen, figure img.web, figure img.phone { max-width: 100%; }
.pair, .side { flex-wrap: wrap; }
.side > div { flex: 1 1 20rem; }
@media (max-width: 640px) { .side { flex-direction: column; align-items: center; } .side > div { width: 100%; } }
.side figure img, .side figure img[style] { width: 100% !important; max-width: 100% !important; }
.side figure, .side figure.wf { flex: 0 1 15rem; }
.side figure.wf img.wf, .side img.phone { width: 100%; }
table { display: block; overflow-x: auto; }
figure[style] { float: none !important; width: auto !important; max-width: 100%; margin: 1rem auto !important; }
div[style*="flex"] { flex-wrap: wrap !important; }
div[style*="flex"] > figure[style*="flex"] { flex: 0 1 16rem !important; min-width: 0; }
div[style*="flex"] > figure[style*="flex"] img { width: 100% !important; max-width: 100% !important; }
.side > figure[style*="flex"], .side > figure { flex: 0 1 15rem !important; min-width: 0; }
figure img[style] { width: auto !important; max-width: min(100%, 26rem) !important; }
.gl { columns: 2 14rem; }
.sitebar { display: flex; flex-wrap: wrap; gap: .4rem 1.2rem; align-items: center; justify-content: space-between;
  padding: .9rem 0; border-bottom: 1px solid var(--line); font-size: .95rem; }
.sitebar a { color: var(--navy); font-weight: 700; text-decoration: none; }
.sitebar a:hover { text-decoration: underline; }
.sitebar .logo { letter-spacing: .25rem; font-weight: 800; direction: ltr; }
.top h1 { font-size: 2rem; margin: 1.6rem 0 .5rem; }
.top .meta { color: var(--muted); margin: 0 0 1rem; }
.top .dl { display: inline-block; background: var(--navy); color: #fff !important; border-radius: .4rem;
  padding: .3rem 1rem; text-decoration: none; font-weight: 700; margin-left: .8rem; }
.toc { columns: 2 16rem; }
.toc a { color: inherit; text-decoration: none; }
.toc a:hover { text-decoration: underline; }
div.wrapfig { display: block !important; }
div.wrapfig::after { content: ""; display: block; clear: both; }
div.wrapfig > div { display: block !important; }
div.wrapfig > figure { float: left !important; width: 15rem !important; flex: none !important; margin: .3rem 1.6rem 1rem 0 !important; }
div.wrapfig > figure img { width: 100% !important; max-width: 100% !important; }
@media (max-width: 640px) { div.wrapfig > figure { float: none !important; width: min(100%, 18rem) !important; margin: 1rem auto !important; } }
@media print { .sitebar { display: none; } }
"""


def build(out: Path):
    ver = version()
    d = release_date(ver)
    jy, jm, jd = jalali(d)
    date_fa = f"{jd} {FA_MONTHS[jm - 1]} {jy}".translate(FA_DIGITS)
    date_en = f"{d.day} {EN_MONTHS[d.month - 1]} {d.year}"

    html = SRC.read_text()
    bad = [n for n, line in enumerate(html.splitlines(), 1) if "→" in line]
    if bad:
        sys.exit(f"{SRC.name}: '→' on line(s) {', '.join(map(str, bad))}")
    html = html.replace("{{VERSION}}", "v" + ver).replace("{{DATE_FA}}", date_fa).replace("{{DATE_EN}}", date_en)

    style = re.search(r"<style>(.*?)</style>", html, re.S).group(1)
    style = style.replace("../../website/fonts/vazirmatn.woff2", "../../fonts/vazirmatn.woff2")
    body = re.search(r"<body>(.*)</body>", html, re.S).group(1)

    # Drop the cover (first section).
    body = re.sub(r"<!-- Cover -->\s*<section class=\"cover\">.*?</section>", "", body, count=1, flags=re.S)

    # Chapter anchors: every chapter heading except the appendix sub-parts
    # ("الف-۱" ...) is a contents entry, in the same order.
    heads = list(re.finditer(r"<h2([^>]*)><span class=\"num\">([^<]*)</span>", body))
    entries = [m for m in heads if not re.match(r"الف-", m.group(2))]
    ids = {}
    for i, m in enumerate(entries, 1):
        ids[m.start()] = f"ch{i}"
    for m in reversed(heads):  # insert ids back to front so offsets stay valid
        if m.start() in ids:
            attrs = m.group(1)
            body = body[:m.start()] + f'<h2 id="{ids[m.start()]}"{attrs}><span class="num">{m.group(2)}</span>' + body[m.end():]
    toc_lis = list(re.finditer(r"<li><span class=\"n\">([^<]*)</span>(.*?)</li>", body))
    if len(toc_lis) != len(entries):
        sys.exit(f"contents has {len(toc_lis)} entries but {len(entries)} chapters")
    for k, m in reversed(list(enumerate(toc_lis, 1))):
        new = f'<li><a href="#ch{k}"><span class="n">{m.group(1)}</span>{m.group(2)}</a></li>'
        body = body[:m.start()] + new + body[m.end():]

    # A picture beside text: float it so the text wraps around it and then
    # runs full width (a flex column would leave a gap under the picture).
    from bs4 import BeautifulSoup
    soup = BeautifulSoup(body, "html.parser")
    for dv in soup.find_all("div"):
        flexy = "side" in (dv.get("class") or []) or "display:flex" in (dv.get("style") or "").replace(" ", "")
        kids = dv.find_all(recursive=False)
        figs = [c for c in kids if c.name == "figure"]
        rest = [c for c in kids if c.name != "figure"]
        if flexy and len(figs) == 1 and len(rest) == 1 and rest[0].name == "div":
            dv.insert(0, figs[0].extract())
            dv["class"] = (dv.get("class") or []) + ["wrapfig"]
    body = str(soup)

    # Images next to the page, loaded when scrolled to.
    body = re.sub(r"<img ", '<img loading="lazy" decoding="async" ', body)
    srcs = sorted(set(re.findall(r'src="(img/[^"]+)"', body)))
    (out / "img").mkdir(parents=True, exist_ok=True)
    for s in srcs:
        shutil.copy2(SRC.parent / s, out / s)

    top = f"""
<div class="sitebar">
  <a class="logo" href="../../">RESONIK</a>
  <span><a href="../../#install">نصب</a> · <a href="../">English manual</a> · <a href="../../hardware/">سخت‌افزار</a> ·
  <a href="https://github.com/ep3mhb/resonik-ats-mini" rel="noopener">GitHub</a></span>
</div>
<div class="top">
  <h1>راهنمای کاربری فریم‌ور RESONIK برای رادیو <bdi>ATS Mini</bdi></h1>
  <p class="meta"><bdi>{"v" + ver}</bdi> · {date_fa} · <bdi>{date_en}</bdi></p>
  <p><a class="dl" href="../resonik-manual-fa.pdf">دانلود <bdi>PDF</bdi> (<bdi>A4</bdi>)</a>
  <a href="../../">resonik.mikroutik.com</a></p>
</div>
"""
    desc = ("راهنمای فارسی فریم‌ور RESONIK برای رادیو ATS Mini: منو، حالت CW، نقشه‌ی باند، ساعت، بیکن‌ها، "
            "دیکودرهای FT8 و RTTY و NAVTEX، برنامه‌ی EiBi، Wi-Fi و کنترل از مرورگر.")
    page = f"""<!doctype html>
<html lang="fa" dir="rtl">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>راهنمای کاربری RESONIK برای ATS Mini · {"v" + ver}</title>
<meta name="description" content="{desc}">
<link rel="canonical" href="{SITE}/manual/fa/">
<link rel="alternate" hreflang="fa" href="{SITE}/manual/fa/">
<link rel="alternate" hreflang="en" href="{SITE}/manual/">
<meta name="theme-color" content="#073A4B">
<link rel="icon" href="../../favicon.svg" type="image/svg+xml">
<link rel="alternate icon" href="../../favicon.ico">
<style>{style}
{WEB_CSS}</style>
</head>
<body>
{top}
{body}
</body>
</html>
"""
    (out / "index.html").write_text(page)
    print(out / "index.html", f"({len(page) // 1024} KB, {len(srcs)} images)")


if __name__ == "__main__":
    build(Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "website" / "manual" / "fa")
