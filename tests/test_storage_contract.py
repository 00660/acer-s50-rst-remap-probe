import pathlib
import plistlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


class StorageContract(unittest.TestCase):
    def test_storage_personality_and_dependencies(self):
        info = plistlib.loads((ROOT / 'storage/Info.plist').read_bytes())
        personality = next(iter(info['IOKitPersonalities'].values()))
        self.assertEqual(personality['IOClass'], 'IntelRSTNVMe')
        self.assertEqual(personality['IOPCIPrimaryMatch'], '0x282a8086')
        self.assertEqual(personality['device-type'], 'Generic')
        self.assertIn('com.apple.iokit.IOStorageFamily', info['OSBundleLibraries'])
        self.assertNotIn('IOMatchCategory', personality)

    def test_actual_storage_not_probe(self):
        source = (ROOT / 'storage/IntelRSTNVMe.cpp').read_text(encoding='utf-8')
        self.assertIn('IOBlockStorageDevice::start(provider)', source)
        self.assertIn('buffer->readBytes', source)
        self.assertIn('buffer->writeBytes', source)
        self.assertIn('completion->action', source)
        self.assertIn('writesAllowed_ || namespace_.writeProtected', source)
        self.assertLess(source.index('!verifyGpt()'), source.index('registerService();'))

    def test_dma_and_timeout_guards(self):
        source = (ROOT / 'storage/IntelRSTNVMe.cpp').read_text(encoding='utf-8')
        self.assertIn('IOMapper::gSystem != nullptr', source)
        self.assertIn('kIOMemoryMapperNone', source)
        self.assertIn('segmentLength < bytes', source)
        self.assertIn('if (!dmaStopped_)', source)
        self.assertIn('command-timeout-no-retry', source)
        self.assertIn('checkCompletion(second, last', source)

    def test_storage_utf8_no_bom(self):
        for path in (ROOT / 'storage').glob('*'):
            if path.is_file():
                content = path.read_bytes()
                self.assertFalse(content.startswith(b'\xef\xbb\xbf'))
                content.decode('utf-8')


if __name__ == '__main__':
    unittest.main()
