#!/usr/bin/env python3
"""Gives the pages of an ODG different paper sizes.

LibreOffice stores the paper size in the drawing-page style of every page, so the
fixture adds one style per page instead of touching the page objects (changing
the size of a page object would change the style shared by all pages).

    python3 make-mixed-odg.py <input.odg> <output.odg> [widthMM:heightMM ...]
"""
import re
import shutil
import sys
import zipfile

DEFAULT_SIZES = ["210:297", "148:210", "297:210"]


def mm(value):
    return f"{value / 10:.2f}mm"


def main():
    source, target = sys.argv[1], sys.argv[2]
    sizes = sys.argv[3:] or DEFAULT_SIZES
    sizes = [tuple(float(part) for part in size.split(":")) for size in sizes]

    with zipfile.ZipFile(source) as archive:
        entries = {name: archive.read(name) for name in archive.namelist()}

    styles = entries["styles.xml"].decode("utf-8")
    content = entries["content.xml"].decode("utf-8")

    # A Draw page takes its paper size from the page layout of its master page,
    # so every page gets its own master page and layout.
    master = ""
    for index, (width, height) in enumerate(sizes):
        layout = (f'<style:page-layout style:name="pm_mixed{index}">'
                  f'<style:page-layout-properties fo:page-width="{width}mm" '
                  f'fo:page-height="{height}mm" fo:margin="0mm" style:print-orientation="'
                  f'{"landscape" if width > height else "portrait"}"/>'
                  f'</style:page-layout>')
        styles = styles.replace("</office:automatic-styles>", layout + "</office:automatic-styles>", 1)
        master += (f'<style:master-page style:name="mp_mixed{index}" '
                   f'style:page-layout-name="pm_mixed{index}" draw:style-name="dp_mixed{index}"/>')
    styles = styles.replace("</office:master-styles>", master + "</office:master-styles>", 1)

    pages = list(re.finditer(r'<draw:page\b[^>]*>', content))
    for index, match in enumerate(pages):
        if index >= len(sizes):
            break
        tag = match.group(0)
        replaced = tag
        if 'draw:master-page-name="' in replaced:
            replaced = re.sub(r'draw:master-page-name="[^"]*"',
                              f'draw:master-page-name="mp_mixed{index}"', replaced)
        else:
            replaced = replaced[:-1] + f' draw:master-page-name="mp_mixed{index}">'
        content = content.replace(tag, replaced, 1)

    entries["styles.xml"] = styles.encode("utf-8")
    entries["content.xml"] = content.encode("utf-8")

    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in entries.items():
            archive.writestr(name, data)
    print(f"wrote {target} with {len(sizes)} page size(s)")


if __name__ == "__main__":
    main()
