#!/usr/bin/env python3
"""Compares the structure of two ODG files page by page.

The deferred OFD editor builds the same Draw objects as the synchronous import,
so both outputs must agree in object counts, object kinds and text paragraphs.
A byte comparison of the archives can differ while the drawing content is the
same, so compare the parsed pages instead.
"""
import sys
from collections import Counter
from xml.etree import ElementTree as E
from zipfile import ZipFile

DRAWING = "{urn:oasis:names:tc:opendocument:xmlns:drawing:1.0}page"
TEXT = "{urn:oasis:names:tc:opendocument:xmlns:text:1.0}p"


def describe(path):
    with ZipFile(path) as archive:
        assert archive.testzip() is None
        content = E.fromstring(archive.read("content.xml"))
    result = []
    for page in content.findall(f".//{DRAWING}"):
        kinds = Counter(tag.tag.rsplit("}", 1)[-1] for tag in page)
        paragraphs = sum(1 for tag in page.iter()
                         if tag.tag == TEXT and "".join(tag.itertext()).strip())
        result.append((len(page.findall(".//*")), dict(kinds), paragraphs))
    return result


def main():
    left = describe(sys.argv[1])
    right = describe(sys.argv[2])
    print(f"pages {len(left)} vs {len(right)}")
    failures = 0
    for index, (a, b) in enumerate(zip(left, right)):
        same = a == b
        failures += 0 if same else 1
        print(f"page {index + 1}: equal={same} objects {a[0]} vs {b[0]} "
              f"text {a[2]} vs {b[2]}")
        if not same:
            print(f"  left  {a[1]}")
            print(f"  right {b[1]}")
    return 1 if failures or len(left) != len(right) else 0


if __name__ == "__main__":
    sys.exit(main())
