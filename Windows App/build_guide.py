"""Pack the operating guide into the Windows app. Keep help independent of the camper."""
from html import escape, unescape
import os
from pathlib import Path
import re
import sys

here = Path(__file__).resolve().parent
sys.path.insert(0, str(Path(os.environ["LOCALAPPDATA"]) / "Solstice" / "BuildTools"))
from markdown_it import MarkdownIt


GROUPS = {
    "first-installation": "Get started",
    "solstice-for-windows": "Setup",
    "wiring": "Wiring and connections",
    "operating-modes": "Equipment operation",
    "battery-setup": "Battery",
    "history-and-daily-totals": "Records and maintenance",
}


def reading_text(markup):
    return " ".join(unescape(re.sub(r"<[^>]+>", " ", markup)).split())


def render_guide():
    manual = (here.parent / "Firmware" / "Documents" / "USER_GUIDE.md").read_text(encoding="utf-8-sig")
    renderer = MarkdownIt("commonmark", {"html": False}).enable("table")
    tokens = renderer.parse(manual)
    chapters = [i for i, token in enumerate(tokens) if token.type == "heading_open" and token.tag == "h2"]
    if not chapters or chapters[0] != 3 or tokens[0].tag != "h1":
        raise ValueError("The Windows guide must include every section after the manual title.")
    slugs = [re.sub(r"[^a-z0-9 -]", "", tokens[i + 1].content.lower()).replace(" ", "-") for i in chapters]
    if len(set(slugs)) != len(slugs) or not GROUPS.keys() <= set(slugs) or slugs[0] not in GROUPS:
        raise ValueError("Check the chapter titles and navigation groups.")
    chapters.append(len(tokens))
    pages = []
    for start, end, slug in zip(chapters, chapters[1:], slugs):
        group = GROUPS.get(slug, "")
        text = renderer.renderer.render(tokens[start:end], renderer.options, {})
        # The standalone reader can only follow links to its own chapters.
        def internal_link(match):
            target, caption = match.groups()
            if not target.startswith("#"):
                return caption
            if target[1:] not in slugs:
                raise ValueError("Missing chapter " + target)
            return f'<a href="{target}">{caption}</a>'
        text = re.sub(r'<a href="([^"]+)">(.*?)</a>', internal_link, text, flags=re.S)
        pages.append(f'<article hidden data-chapter="{slug}" data-group="{escape(group)}">{text}</article>')
    template = (here / "guide.html").read_text(encoding="utf-8")
    if template.count("<!-- user-guide -->") != 1 or template.count("<!-- user-title -->") != 1:
        raise ValueError("Missing Windows guide insertion point.")
    title = escape(tokens[1].content)
    body = "".join(pages)
    if reading_text(renderer.render(manual)) != reading_text(title + " " + body):
        raise ValueError("The printed and Windows guides must contain the same text in order.")
    dialog = template.replace("<!-- user-title -->", title).replace("<!-- user-guide -->", body)
    styles = (here / "guide.css").read_text(encoding="utf-8")
    script = (here / "guide.js").read_text(encoding="utf-8")
    return f"<style>{styles}</style>{dialog}<script>{script}</script>"


if __name__ == "__main__":
    Path(sys.argv[1]).write_text(render_guide(), encoding="utf-8")
