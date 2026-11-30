"""Host regressions for stale merged images; no device or ESP-IDF required."""

import contextlib
import hashlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import espimage
import flash
import package


class FirmwareImagesTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.app = self.root / "xiaozhi.bin"
        self.merged = self.root / "merged-binary.bin"
        self.offset = 0x20000
        self.parts = {"ota_0": espimage.Partition("ota_0", "app", 0x10, self.offset, 0x3F0000)}
        self.data = bytearray(512)
        self.data[0] = 0xE9
        base = espimage.APP_DESC_OFFSET
        self.data[base:base + 4] = espimage.APP_DESC_MAGIC
        for start, value in ((16, b"6.5.9"), (48, b"xiaozhi"), (80, b"15:22:53"),
                             (96, b"Nov  3 2026"), (112, b"v6.0")):
            self.data[base + start:base + start + len(value)] = value
        self.app.write_bytes(self.data)
        self.merge(self.data)

    def merge(self, data):
        self.merged.write_bytes(b"\xff" * self.offset + data + b"\xff" * 32)

    def test_exact_application_with_trailing_padding(self):
        self.assertTrue(espimage.application_matches_merged(self.app, self.merged, self.offset))

    def test_equal_timestamp_different_application(self):
        old = self.data.copy()
        old[-1] ^= 1
        self.merge(old)
        self.assertEqual(espimage.app_build_stamp(self.app), espimage.app_build_stamp(self.merged))
        self.assertFalse(espimage.application_matches_merged(self.app, self.merged, self.offset))

    def test_truncated_application(self):
        self.merged.write_bytes(b"\xff" * self.offset + self.data[:-1])
        self.assertFalse(espimage.application_matches_merged(self.app, self.merged, self.offset))

    def test_wrong_offset(self):
        self.assertFalse(espimage.application_matches_merged(self.app, self.merged, self.offset + 1))
        self.assertFalse(espimage.application_matches_merged(self.app, self.merged, -1))

    def test_empty_application(self):
        self.app.write_bytes(b"")
        self.assertFalse(espimage.application_matches_merged(self.app, self.merged, self.offset))

    def test_flash_warns_even_when_timestamps_match(self):
        self.merge(self.data[:-1] + b"\x01")
        with patch.object(flash, "APP", self.app), patch.object(flash, "MERGED", self.merged):
            images = flash.describe_images(self.parts)
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            flash.print_images(images)
        self.assertIn("WARNING", output.getvalue())

    def run_package(self, destination):
        with contextlib.ExitStack() as stack:
            for name, value in (("APP", self.app), ("MERGED", self.merged)):
                stack.enter_context(patch.object(package, name, value))
            stack.enter_context(patch.object(package, "find_idf", return_value=self.root))
            stack.enter_context(patch.object(package, "find_idf_tools", return_value=self.root))
            stack.enter_context(patch.object(package, "check_idf_usable"))
            stack.enter_context(patch.object(package, "sdkconfig_target", return_value="esp32s3"))
            stack.enter_context(patch.object(package, "run_in_idf", return_value=0))
            stack.enter_context(patch.object(package, "read_partition_table", return_value=self.parts))
            stack.enter_context(patch.object(sys, "argv", ["package.py", "--out", str(destination)]))
            stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
            stack.enter_context(contextlib.redirect_stderr(io.StringIO()))
            return package.main()

    def test_package_rejects_equal_timestamp_stale_merge(self):
        self.merge(self.data[:-1] + b"\x01")
        destination = self.root / "releases"
        self.assertEqual(self.run_package(destination), 1)
        self.assertFalse(destination.exists())

    def test_archive_names_distinguish_equal_timestamp_builds(self):
        destination = self.root / "releases"
        for value in (1, 2):
            self.data[-1] = value
            self.app.write_bytes(self.data)
            self.merge(self.data)
            self.assertEqual(self.run_package(destination), 0)
            digest = hashlib.sha256(self.data).hexdigest()[:12]
            self.assertEqual(len(list(destination.glob(f"*-{digest}-*.bin"))), 2)
        self.assertEqual(len(list(destination.glob("*.bin"))), 4)


if __name__ == "__main__":
    unittest.main()
