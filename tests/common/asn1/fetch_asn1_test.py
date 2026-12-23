#!/usr/bin/env python3
"""Tests of scripts/fetch_asn1.py against a local server; no internet access."""

import functools
import gzip
import hashlib
import http.server
import importlib.util
import io
import sys
import tarfile
import tempfile
import threading
import unittest
import zipfile
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True
SCRIPT = Path(__file__).resolve().parents[3] / "scripts" / "fetch_asn1.py"
SPEC = importlib.util.spec_from_file_location("fetch_asn1", SCRIPT)
fetch_asn1 = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(fetch_asn1)
fetch_asn1.RETRY_DELAY_S = 0


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    """Serves files; `failures` holds what goes wrong first, one entry per request."""

    failures = []
    requests = 0

    def log_message(self, *args):
        pass

    def do_GET(self):
        type(self).requests += 1
        if not self.failures:
            super().do_GET()
            return
        failure = self.failures.pop(0)
        if failure == "short":
            self.send_response(200)
            self.send_header("Content-Length", "1000")
            self.end_headers()
            self.wfile.write(b"cut")
        else:
            self.send_error(failure)


def tar_with(*members):
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w") as tar:
        for info, data in members:
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
    return buffer.getvalue()


def docx_with(paragraphs):
    namespace = fetch_asn1.WORD[1:-1]
    body = "".join(f"<w:p><w:r>{text}</w:r></w:p>" for text in paragraphs)
    xml = f'<w:document xmlns:w="{namespace}"><w:body>{body}</w:body></w:document>'
    inner = io.BytesIO()
    with zipfile.ZipFile(inner, "w") as archive:
        archive.writestr("word/document.xml", xml)
    outer = io.BytesIO()
    with zipfile.ZipFile(outer, "w") as archive:
        archive.writestr("spec.docx", inner.getvalue())
    return outer.getvalue()


class DownloadTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.dir = Path(temporary.name)
        self.served = self.dir / "served"
        self.served.mkdir()
        self.cache = self.dir / "cache"
        QuietHandler.failures = []
        QuietHandler.requests = 0
        handler = functools.partial(QuietHandler, directory=self.served)
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.addCleanup(self.server.server_close)
        thread = threading.Thread(target=self.server.serve_forever)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(self.server.shutdown)

    def source(self, content, name="file.bin", **kwargs):
        url = f"http://127.0.0.1:{self.server.server_port}/{name}"
        return fetch_asn1.Source(name, url, hashlib.sha256(content).hexdigest(), **kwargs)

    def test_download_fills_the_cache_and_the_cache_replaces_the_download(self):
        (self.served / "file.bin").write_bytes(b"content")
        source = self.source(b"content")
        self.assertEqual(fetch_asn1.obtain(source, self.cache), b"content")
        (self.served / "file.bin").unlink()
        self.assertEqual(fetch_asn1.obtain(source, self.cache), b"content")

    def test_wrong_digest_is_an_error_and_is_not_cached(self):
        (self.served / "file.bin").write_bytes(b"changed")
        with self.assertRaisesRegex(fetch_asn1.FetchError, "SHA-256 mismatch"):
            fetch_asn1.obtain(self.source(b"content"), self.cache)
        self.assertFalse((self.cache / "file.bin").exists())

    def test_damaged_cache_is_downloaded_again(self):
        (self.served / "file.bin").write_bytes(b"content")
        self.cache.mkdir()
        (self.cache / "file.bin").write_bytes(b"damaged")
        self.assertEqual(fetch_asn1.obtain(self.source(b"content"), self.cache), b"content")
        self.assertEqual((self.cache / "file.bin").read_bytes(), b"content")

    def test_missing_file_names_the_address_and_the_cache(self):
        with self.assertRaisesRegex(fetch_asn1.FetchError, r"cannot download http.*\n.*network"):
            fetch_asn1.obtain(self.source(b"content"), self.cache)

    def test_failed_downloads_are_repeated(self):
        (self.served / "file.bin").write_bytes(b"content")
        for failures in ([503, 500], ["short", 503], ["short", "short"]):
            QuietHandler.failures = list(failures)
            self.assertEqual(fetch_asn1.obtain(self.source(b"content"), None), b"content")

    def test_gives_up_after_the_last_attempt(self):
        (self.served / "file.bin").write_bytes(b"content")
        QuietHandler.failures = [503] * 5
        with self.assertRaisesRegex(fetch_asn1.FetchError, "cannot download"):
            fetch_asn1.obtain(self.source(b"content"), self.cache)
        self.assertEqual(QuietHandler.requests, fetch_asn1.ATTEMPTS)

    def test_does_not_repeat_what_cannot_succeed(self):
        with self.assertRaisesRegex(fetch_asn1.FetchError, "cannot download"):
            fetch_asn1.obtain(self.source(b"content"), None)
        self.assertEqual(QuietHandler.requests, 1)
        (self.served / "file.bin").write_bytes(b"changed")
        with self.assertRaisesRegex(fetch_asn1.FetchError, "SHA-256 mismatch"):
            fetch_asn1.obtain(self.source(b"content"), None)
        self.assertEqual(QuietHandler.requests, 2)

    def test_limits_the_size(self):
        (self.served / "file.bin").write_bytes(b"content" * 100)
        with mock.patch.object(fetch_asn1, "MAX_BYTES", 700):
            self.assertEqual(len(fetch_asn1.obtain(self.source(b"content" * 100), None)), 700)
        with mock.patch.object(fetch_asn1, "MAX_BYTES", 699):
            with self.assertRaisesRegex(fetch_asn1.FetchError, "larger than 699"):
                fetch_asn1.obtain(self.source(b"content" * 100), None)
        # The limit also holds for what a small download unpacks to.
        (self.served / "file.bin").write_bytes(gzip.compress(b"content" * 100))
        with mock.patch.object(fetch_asn1, "MAX_BYTES", 699):
            with self.assertRaisesRegex(fetch_asn1.FetchError, "larger than expected"):
                fetch_asn1.obtain(self.source(b"content" * 100, gzipped=True), None)

    def test_digest_of_a_gzip_file_covers_the_content(self):
        source = self.source(b"content" * 100, gzipped=True)
        for level in (1, 9):
            (self.served / "file.bin").write_bytes(gzip.compress(b"content" * 100, level))
            self.assertEqual(fetch_asn1.obtain(source, None), b"content" * 100)
        (self.served / "file.bin").write_bytes(gzip.compress(b"content" * 100)[:-9])
        with self.assertRaises(fetch_asn1.FetchError):
            fetch_asn1.obtain(source, None)


class UnpackTest(unittest.TestCase):
    ROOT = f"asn1c-{fetch_asn1.ASN1C_COMMIT}"

    def unpack(self, *members):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "source"
            fetch_asn1.unpack_asn1c(tar_with(*members), out)
            return sorted(str(path.relative_to(out)) for path in out.rglob("*"))

    def test_strips_the_top_directory(self):
        self.assertEqual(self.unpack((tarfile.TarInfo(self.ROOT + "/README"), b"x")), ["README"])

    @staticmethod
    def link(name, target, kind=tarfile.SYMTYPE):
        info = tarfile.TarInfo(name)
        info.type = kind
        info.linkname = target
        return info

    def test_rejects_paths_outside_the_archive(self):
        for info in (
            tarfile.TarInfo("../outside"),
            tarfile.TarInfo("/outside"),
            self.link(self.ROOT + "/link", "../../outside"),
            self.link(self.ROOT + "/link", "/outside"),
            self.link(self.ROOT + "/link", "../outside", tarfile.LNKTYPE),
        ):
            with self.assertRaisesRegex(fetch_asn1.FetchError, "leaves the archive"):
                self.unpack((info, b""))

    def test_links_start_where_the_format_says(self):
        """A symbolic link is relative to its directory, a hard link to the archive."""
        self.assertEqual(
            self.unpack(
                (tarfile.TarInfo(self.ROOT + "/README"), b"x"),
                (self.link(self.ROOT + "/a/b/symbolic", "../../README"), b""),
                (self.link(self.ROOT + "/a/hard", self.ROOT + "/README", tarfile.LNKTYPE), b""),
            ),
            ["README", "a", "a/b", "a/b/symbolic", "a/hard"],
        )

    def test_rejects_special_files(self):
        for kind in (tarfile.FIFOTYPE, tarfile.CHRTYPE, tarfile.BLKTYPE):
            info = tarfile.TarInfo(self.ROOT + "/special")
            info.type = kind
            with self.assertRaisesRegex(fetch_asn1.FetchError, "unexpected member type"):
                self.unpack((info, b""))


class ExtractTest(unittest.TestCase):
    def test_takes_the_marked_paragraphs_only(self):
        text = fetch_asn1.asn1_text(docx_with([
            "<w:t>prose</w:t>",
            "<w:t>-- ASN1START</w:t>",
            "<w:t>A ::=</w:t><w:tab/><w:t>INTEGER\u00a0(0..1)</w:t>",
            "<w:t>-- \u201cquoted\u201d non</w:t><w:noBreakHyphen/><w:t>breaking  </w:t>",
            "<w:t>-- ASN1STOP</w:t>",
            "<w:t>more prose</w:t>",
        ]))
        self.assertEqual(text, 'A ::=\tINTEGER (0..1)\n-- "quoted" non-breaking\n')

    def test_needs_exactly_one_document(self):
        for names in ([], ["a.docx", "b.docx"]):
            archive = io.BytesIO()
            with zipfile.ZipFile(archive, "w") as writer:
                writer.writestr("readme.txt", "")
                for name in names:
                    writer.writestr(name, "")
            with self.assertRaisesRegex(fetch_asn1.FetchError, "expected one .docx"):
                fetch_asn1.asn1_text(archive.getvalue())

    def test_a_changed_module_is_an_error(self):
        document = docx_with(["<w:t>-- ASN1START</w:t>", "<w:t>A ::= NULL</w:t>"])
        with self.assertRaisesRegex(fetch_asn1.FetchError, "SHA-256 mismatch"):
            fetch_asn1.extract_module("ngap", document)
        with self.assertRaisesRegex(fetch_asn1.FetchError, "not found"):
            fetch_asn1.extract_module("rrc", document)


if __name__ == "__main__":
    unittest.main()
