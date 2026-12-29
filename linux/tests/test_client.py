"""Offline unit tests for the Linux client's parsing and validation helpers."""

from __future__ import annotations

import json
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from pocketcam_client import (  # noqa: E402
    MultipartJpegParser,
    PocketCamError,
    normalize_base_url,
    normalize_token,
    usb_base_url,
)


def make_part(boundary: bytes, payload: bytes) -> bytes:
    return (
        b"--" + boundary + b"\r\n"
        b"Content-Type: image/jpeg\r\n"
        b"Content-Length: " + str(len(payload)).encode() + b"\r\n"
        b"\r\n" + payload + b"\r\n"
    )


class UrlAndTokenTests(unittest.TestCase):
    def test_normalize_base_url_variants(self):
        self.assertEqual(normalize_base_url("192.168.1.42"), "http://192.168.1.42:8080")
        self.assertEqual(normalize_base_url("192.168.1.42:9000"), "http://192.168.1.42:9000")
        self.assertEqual(normalize_base_url("http://192.168.1.42:8080/"), "http://192.168.1.42:8080")
        self.assertEqual(normalize_base_url(" http://box.local:8081 "), "http://box.local:8081")
        self.assertEqual(normalize_base_url("http://127.0.0.1:8080/video?x=1"), "http://127.0.0.1:8080")

    def test_normalize_base_url_rejects_bad_input(self):
        for bad in ("", "ftp://192.168.1.2:8080", "http://", "http://host:notaport"):
            with self.subTest(bad=bad), self.assertRaises(PocketCamError):
                normalize_base_url(bad)

    def test_normalize_token(self):
        self.assertEqual(normalize_token("ab c123"), "ABC123")
        self.assertEqual(normalize_token(" K7M2QX "), "K7M2QX")
        for bad in ("", "ABC12", "ABCDEFG", "ABC-123", "ABC12!"):
            with self.subTest(bad=bad), self.assertRaises(PocketCamError):
                normalize_token(bad)

    def test_usb_base_url(self):
        self.assertEqual(usb_base_url(8080), "http://127.0.0.1:8080")


class MultipartParserTests(unittest.TestCase):
    JPEG_A = b"\xff\xd8fake-jpeg-A\xff\xd9"
    JPEG_B = b"\xff\xd8fake-jpeg-B-with-thumbnail\xff\xd9\xff\xd8more\xff\xd9"

    def test_complete_stream_in_one_chunk(self):
        stream = make_part(b"frame", self.JPEG_A) + make_part(b"frame", self.JPEG_B)
        parser = MultipartJpegParser()
        parser.feed(stream)
        self.assertEqual(parser.take_frames(), [self.JPEG_A, self.JPEG_B])

    def test_arbitrary_chunk_boundaries(self):
        stream = make_part(b"frame", self.JPEG_A) + make_part(b"frame", self.JPEG_B)
        for step in (1, 2, 3, 7, 11, 64):
            with self.subTest(step=step):
                parser = MultipartJpegParser()
                frames: list[bytes] = []
                for offset in range(0, len(stream), step):
                    parser.feed(stream[offset:offset + step])
                    frames.extend(parser.take_frames())
                self.assertEqual(frames, [self.JPEG_A, self.JPEG_B])

    def test_fallback_without_content_length(self):
        payload = self.JPEG_A
        part = b"--frame\r\nContent-Type: image/jpeg\r\n\r\n" + payload + b"\r\n"
        parser = MultipartJpegParser()
        parser.feed(part)
        self.assertEqual(parser.take_frames(), [payload])

    def test_leading_garbage_resyncs(self):
        parser = MultipartJpegParser()
        parser.feed(b"junk-before-boundary\r\n" + make_part(b"frame", self.JPEG_A))
        self.assertEqual(parser.take_frames(), [self.JPEG_A])


if __name__ == "__main__":
    unittest.main()
