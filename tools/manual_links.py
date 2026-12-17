"""Clickable Contents for the manuals (GitHub discussion #16).

Each chapter heading <h2><span class="num">N</span>... gets an id, and each
Contents line <li><span class="n">N</span>... becomes a link to it, matched by
the chapter number as written (so Persian digits work too). The PDF keeps the
links, and page.pdf(outline=True) adds bookmarks from the headings.
"""
import re

H2 = re.compile(r'<h2([^>]*)><span class="num">([^<]+)</span>')
LI = re.compile(r'<li><span class="n">([^<]+)</span>(.*?)</li>', re.S)
CSS = ('.toc a { color: inherit; text-decoration: none; display: block; }\n'
       '.toc a:hover { text-decoration: underline; }\n</style>')


def link_contents(html):
    ids = {}

    def heading(m):
        num = m.group(2).strip()
        ids.setdefault(num, f"ch-{len(ids) + 1}")
        return f'<h2 id="{ids[num]}"{m.group(1)}><span class="num">{m.group(2)}</span>'

    html = H2.sub(heading, html)
    missing = []

    def line(m):
        num = m.group(1).strip()
        if num not in ids:
            missing.append(num)
            return m.group(0)
        return f'<li><a href="#{ids[num]}"><span class="n">{m.group(1)}</span>{m.group(2)}</a></li>'

    html = LI.sub(line, html)
    if missing:
        raise SystemExit(f"Contents lines with no chapter heading: {', '.join(missing)}")
    return html.replace("</style>", CSS, 1)


def pdf_with_outline(page, **kw):
    """page.pdf with bookmarks where this Playwright supports them (1.42+)."""
    try:
        page.pdf(outline=True, tagged=True, **kw)
    except TypeError:
        page.pdf(**kw)
