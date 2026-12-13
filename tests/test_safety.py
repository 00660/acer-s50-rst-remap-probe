import pathlib
import plistlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


class SafetyTests(unittest.TestCase):
    def test_exact_pci_match_and_distinct_category(self):
        info = plistlib.loads((ROOT / "src/Info.plist").read_bytes())
        personality = next(iter(info["IOKitPersonalities"].values()))
        self.assertEqual(personality["IOPCIPrimaryMatch"], "0x282a8086")
        self.assertEqual(personality["IOMatchCategory"], "IntelRSTRemapProbe")

    def test_no_storage_or_write_apis(self):
        source = (ROOT / "src/IntelRSTRemapProbe.cpp").read_text(encoding="utf-8-sig")
        source = re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.S)
        forbidden = r"\b(configWrite\w*|ioWrite\w*|setMemoryEnable|setBusMasterEnable|open|registerInterrupt|enableInterrupt|IOBufferMemoryDescriptor|IODMACommand|IOMedia|IOBlockStorageDevice)\b"
        self.assertIsNone(re.search(forbidden, source))
        self.assertIn("kIOMapReadOnly", source)
        self.assertIn('setProperty("ExposesBlockDevice", kOSBooleanFalse)', source)
        self.assertIn("0x13451025", source)

    def test_utf8_without_bom(self):
        for folder in ("src", "tests", "scripts", ".github", "tools"):
            for path in (ROOT / folder).rglob("*"):
                if not path.is_file() or path.suffix == ".pyc":
                    continue
                content = path.read_bytes()
                self.assertFalse(content.startswith(b"\xef\xbb\xbf"), str(path))
                content.decode("utf-8")


if __name__ == "__main__":
    unittest.main(verbosity=2)
