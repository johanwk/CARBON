from pathlib import Path
import subprocess
import tempfile
import unittest

from lcd import Display, HEADER, WIDTH, HEIGHT


class TestDisplay(unittest.TestCase):
    def test_firmware(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory() as tmp:
            program = Path(tmp) / 'fixture'
            subprocess.run(['cc', '-Isrc', '-DGFX_REMLCD_MODE', 'src/gfx.c',
                            *sorted(root.glob('src/text/font_*.c')),
                            'tools/remote_lcd/fixture.c', '-o', program], cwd=root, check=True)
            output = subprocess.check_output([program])
        size = WIDTH * HEIGHT * 2
        display = Display()
        messages = output[size:].split(b'\xf7')
        self.assertEqual(len(messages), 15)
        for msg in messages[:-1]:
            self.assertTrue(display.apply(msg + b'\xf7'))
        self.assertTrue(bytes(display.image.constBits()) == output[:size])

    def test_invalid(self):
        display = Display()
        for msg in (b'\x90\x40\x7f', HEADER + b'\x60\x04\x00\x00\xf7',
                    HEADER + b'\x62' + bytes(15) + b'\x01\x41\xf7',
                    HEADER + b'\x61' + bytes(10) + b'\xf7'):
            self.assertFalse(display.apply(msg))
        self.assertFalse(any(display.image.constBits()))


if __name__ == '__main__':
    unittest.main()
