#!/usr/bin/env python3
"""Unit checks for validation/check-ofd-pdf-jpeg.py."""
import hashlib
import importlib.util
import struct
import tempfile
import zipfile
import zlib
from pathlib import Path


def load_checker():
    path = Path(__file__).with_name("check-ofd-pdf-jpeg.py")
    spec = importlib.util.spec_from_file_location("check_ofd_pdf_jpeg", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def tiny_jpeg(width, height, components=3, sof=0xC0):
    sof_payload = (bytes([8]) + height.to_bytes(2, "big") + width.to_bytes(2, "big")
                   + bytes([components]) + b"\x00" * (3 * components))
    return (b"\xff\xd8" + bytes([0xFF, sof]) + struct.pack(">H", len(sof_payload) + 2)
            + sof_payload + b"\xff\xd9")


def main():
    checker = load_checker()
    jpeg = tiny_jpeg(320, 200)
    assert checker.unwrap_to_jpeg(["DCTDecode"], jpeg) == jpeg
    assert checker.unwrap_to_jpeg(["FlateDecode", "DCTDecode"],
                                  zlib.compress(jpeg)) == jpeg
    assert checker.unwrap_to_jpeg(["FlateDecode"], zlib.compress(jpeg)) is None
    assert checker.jpeg_dimensions(jpeg) == (320, 200, 8, 3, 0xC0)
    assert checker.jpeg_dimensions(tiny_jpeg(16, 12, 1))[:4] == (16, 12, 8, 1)
    try:
        checker.jpeg_dimensions(b"not a jpeg")
    except ValueError:
        pass
    else:
        raise AssertionError("non-JPEG accepted")

    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "sample.ofd"
        with zipfile.ZipFile(path, "w") as archive:
            archive.writestr("Doc/Res.xml",
                             '<Res BaseLoc="Res"><MultiMedias><MultiMedia ID="7" '
                             'Type="Image"><MediaFile>pic.jpg</MediaFile></MultiMedia>'
                             '</MultiMedias></Res>')
            archive.writestr("Doc/Res/pic.jpg", jpeg)
        resources = checker.ofd_resources(path)
        assert len(resources) == 1, resources
        item = resources[0]
        assert item["id"] == "7" and item["path"] == "Doc/Res/pic.jpg", item
        assert item["size"] == len(jpeg)
        assert item["sha256"] == hashlib.sha256(jpeg).hexdigest()
        assert item["kind"] == "JPEG"

        use = {"filters": ["DCTDecode"], "raw": jpeg, "width": 320, "height": 200}
        source, problem = checker.describe_source(use, resources)
        assert source is item and problem is None, (source, problem)
        wrong = dict(use, width=321)
        source, problem = checker.describe_source(wrong, resources)
        assert source is item and "dimensions" in problem, (source, problem)
        bad = dict(use, raw=jpeg[:-1])
        source, problem = checker.describe_source(bad, resources)
        assert source is None and "do not match" in problem, (source, problem)

        assert "progressive" in checker.jpeg_fallback_reason(tiny_jpeg(4, 4, sof=0xC2))
        assert "grayscale" in checker.jpeg_fallback_reason(tiny_jpeg(4, 4, components=1))
        assert "CMYK" in checker.jpeg_fallback_reason(tiny_jpeg(4, 4, components=4))
        assert "decoded image" in checker.failure_for_fallback(
            {"filters": ["FlateDecode"], "width": 99, "height": 99}, resources)
        png_header = (b"\x89PNG\r\n\x1a\n" + b"\x00" * 8
                      + struct.pack(">II", 99, 98))
        png_resource = {"kind": "other", "data": png_header}
        assert "non-JPEG" in checker.failure_for_fallback(
            {"filters": ["FlateDecode"], "width": 99, "height": 98},
            [png_resource])
    print("test-ofd-pdf-jpeg-checker: OK")


if __name__ == "__main__":
    main()
