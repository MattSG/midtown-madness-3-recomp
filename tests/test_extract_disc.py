import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import extract_disc


class ExtractTests(unittest.TestCase):
    def test_extraction_rejects_escape_before_writing(self):
        class Entry:
            name = '../escape'
        class Disc:
            def __init__(self, path): pass
            def __enter__(self): return self
            def __exit__(self, *args): pass
            def find(self, name): return Entry()
            def read(self, entry): return b'xbe'
            def walk(self): return [('', Entry())]
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp) / 'output'
            with patch.object(extract_disc, 'Xiso', Disc), patch.object(extract_disc, 'code_sha256', return_value=extract_disc.CODE_SHA256), patch.object(sys, 'argv', ['extract', 'dummy', '--out', str(out), '--skip-iso-hash']):
                with self.assertRaisesRegex(SystemExit, 'unsafe disc path'):
                    extract_disc.main()
            self.assertFalse(out.exists())

    def test_existing_symlink_cannot_escape_output(self):
        class Entry:
            name = 'file'
        class Disc:
            def __init__(self, path): pass
            def __enter__(self): return self
            def __exit__(self, *args): pass
            def find(self, name): return Entry()
            def read(self, entry): return b'xbe'
            def walk(self): return [('link', Entry())]
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp) / 'output'
            out.mkdir()
            try:
                (out / 'link').symlink_to(Path(temp), target_is_directory=True)
            except OSError:
                self.skipTest('creating symlinks requires privileges')
            with patch.object(extract_disc, 'Xiso', Disc), patch.object(extract_disc, 'code_sha256', return_value=extract_disc.CODE_SHA256), patch.object(sys, 'argv', ['extract', 'dummy', '--out', str(out), '--skip-iso-hash']):
                with self.assertRaisesRegex(SystemExit, 'escapes output'):
                    extract_disc.main()


if __name__ == '__main__':
    unittest.main()
