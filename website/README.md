# website/

The live site <https://resonik.mikroutik.com> is built with Hugo since 16 December 2026, from a source kept outside
this repository. It has separate pages per language:

| Page | English | Persian | Arabic |
|---|---|---|---|
| Home, release, roadmap section, documents | `/` | `/fa/` | `/ar/` |
| Web manual | `/manual/` | `/manual/fa/` | `/manual/ar/` |
| Hardware | `/hardware/` | `/hardware/fa/` | `/hardware/ar/` |
| Roadmap PDF | `/resonik-roadmap.pdf` | `/resonik-roadmap-fa.pdf` | `/resonik-roadmap-ar.pdf` |

The Hugo build takes the manual PDFs, the roadmap PDFs (`tools/build_roadmap.py`) and the hardware PDFs from this
folder. The old one-page `index.html` (with `#fa` and `#ar` sections) and `hardware/index.html` here are the site
before 16 December and are no longer uploaded; `tools/build_website.py` still builds that old site.
