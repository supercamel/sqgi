"""Publish the curated index and the navigable handbook as plain Markdown."""
from pathlib import Path
import re
from urllib.parse import urljoin

ROOT = Path(__file__).resolve().parents[1]
BASE = "https://sqgi.readthedocs.io/en/latest/"


def on_nav(nav, *, files, **kwargs):
    global pages, urls
    pages = nav.pages
    urls = {"/" + f.src_uri: urljoin(BASE, f.url) for f in files}


def on_post_build(config, **kwargs):
    site = Path(config.site_dir)
    index = (ROOT / "llms.txt").read_text(encoding="utf-8")
    for path in re.findall(r"\]\(" + re.escape(BASE) + r"([^)#]*)", index):
        if path != "llms-full.txt" and BASE + path not in urls.values():
            raise ValueError(f"Unknown llms.txt page {path}")

    sections = [index.strip()]
    for page in pages:
        src = "/" + page.file.src_uri

        def link(match):
            path, separator, anchor = match[1].partition("#")
            target = urls.get(urljoin(src, path))
            return target + separator + anchor if target else match[1]

        # Keep fenced examples verbatim, including Markdown in sample strings.
        markdown = getattr(page, "source_markdown", page.markdown)
        if not markdown or '<div class="codehilite">' in markdown:
            raise ValueError(f"Missing unhighlighted Markdown for {src}")
        parts = re.split(r"(^```.*?^```[ \t]*$|^~~~.*?^~~~[ \t]*$)", markdown, flags=re.M | re.S)
        for i in range(0, len(parts), 2):
            parts[i] = re.sub(r"(?<=\]\()([^\s)]+)(?=\))", link, parts[i])
        sections.append(f"[{page.title}]({urls[src]})\n\n" + "".join(parts).strip())

    (site / "llms.txt").write_text(index, encoding="utf-8")
    (site / "llms-full.txt").write_text("\n\n---\n\n".join(sections) + "\n", encoding="utf-8")
