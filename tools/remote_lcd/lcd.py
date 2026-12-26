"""CARBON remote LCD. Run from a firmware checkout to use its bitmap fonts."""
import argparse
from functools import lru_cache
from pathlib import Path
import re
import sys

from PySide6.QtCore import Qt, QTimer
from PySide6.QtGui import QColor, QImage, QPainter
from PySide6.QtWidgets import QApplication, QWidget

HEADER = bytes.fromhex('f0 00 01 72 49')
WIDTH, HEIGHT = 320, 480
RGB565 = QImage.Format.Format_RGB16


def load_font(name, height):
    path = Path(__file__).resolve().parents[2] / 'src' / 'text' / f'font_{name}.c'
    source = path.read_text().split('_bitmap', 1)[1].split('};', 1)[0]
    rows = bytes(int(v, 16) for v in re.findall(r'0x([0-9a-fA-F]+)', source))
    if len(rows) != 95 * height:
        raise ValueError(f'Unexpected bitmap size in {path}')
    return height, rows


FONTS = (load_font('smalltext_8x10', 10), load_font('system_8x12', 12),
         load_font('system_8x13', 13))


@lru_cache(maxsize=4096)
def glyph(font, code, fg, bg):
    height, data = FONTS[font]
    if 1 <= code <= 4:  # src/gui/scene_mask_ui.h
        bits = (0, 0x0e, 0x70, 0x7e)[code - 1]
        rows = bytes([0, 0] + [bits] * 7 + [0] * (height - 9))
    elif 32 <= code <= 126:
        start = (code - 32) * height
        rows = data[start:start + height]
    else:
        rows = bytes(height)
    colors = (bg.to_bytes(2, sys.byteorder), fg.to_bytes(2, sys.byteorder))
    pixels = b''.join(colors[(row >> bit) & 1] for row in rows for bit in range(8))
    return QImage(pixels, 8, height, 16, RGB565).copy()


def color(data):
    return data[0] << 14 | data[1] << 7 | data[2]


class Display:
    def __init__(self):
        self.image = QImage(WIDTH, HEIGHT, RGB565)
        self.image.fill(0)

    def apply(self, msg):
        """Apply one complete RtMidi message; reject malformed commands before drawing."""
        if len(msg) < 10 or not msg.startswith(HEADER) or msg[-1] != 0xf7:
            return False
        cmd, data = msg[5], msg[6:-1]
        if max(data) > 127:
            return False
        if cmd == 0x60 and len(data) == 3 and data[0] <= 3:
            self.image.fill(color(data))
            return True
        if len(data) < 11:
            return False
        x, y, w, h = (data[i] << 7 | data[i + 1] for i in range(0, 8, 2))
        if cmd == 0x61 and len(data) == 11 and data[8] <= 3:
            c = color(data[8:])
            with QPainter(self.image) as painter:
                painter.fillRect(x, y, w, h, QColor((c >> 8) & 248, (c >> 3) & 252, (c << 3) & 248))
            return True
        if cmd != 0x62 or len(data) < 16:
            return False
        font, n = data[8], data[15]
        if (font >= len(FONTS) or max(data[9], data[12]) > 3 or
                len(data) != 16 + n * 2):
            return False
        fg, bg = color(data[9:12]), color(data[12:15])
        # gfx_draw_string ignores the label bounds. Only mode 1 inverts.
        with QPainter(self.image) as painter:
            for i, ch in enumerate(data[16:16 + n]):
                a, b = (bg, fg) if data[16 + n + i] == 1 else (fg, bg)
                painter.drawImage(x + 8 * i, y, glyph(font, ch, a, b))
        return True


class Window(QWidget):
    def __init__(self, midi, scale, borderless):
        super().__init__()
        self.midi = midi
        self.received_lcd = False
        self.display = Display()
        self.setWindowTitle('CARBON LCD')
        self.setWindowFlag(Qt.WindowType.FramelessWindowHint, borderless)
        self.setFixedSize(WIDTH * scale, HEIGHT * scale)
        self.timer = QTimer(self)
        self.timer.timeout.connect(self.poll)
        self.timer.start(8)

    def poll(self):
        changed = False
        for _ in range(256):  # bound work per GUI tick, even on a busy port
            event = self.midi.get_message()
            if event is None:
                break
            changed |= self.display.apply(bytes(event[0]))
        if changed:
            if not self.received_lcd:
                print('Receiving CARBON LCD commands.', flush=True)
                self.received_lcd = True
            self.update()

    def paintEvent(self, event):
        with QPainter(self) as painter:
            painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform, False)
            painter.drawImage(self.rect(), self.display.image)

    def mousePressEvent(self, event):
        if event.button() == Qt.MouseButton.LeftButton:
            self.windowHandle().startSystemMove()

    def keyPressEvent(self, event):
        if event.key() == Qt.Key.Key_Escape:
            self.close()
        else:
            super().keyPressEvent(event)


def main():
    import rtmidi
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=int, help='input index (omit to list inputs)')
    parser.add_argument('--scale', type=int, choices=range(1, 5), default=2)
    parser.add_argument('--borderless', action='store_true')
    args = parser.parse_args()
    midi = rtmidi.MidiIn(queue_size_limit=8192)
    ports = midi.get_ports()
    if args.port is None:
        for index, name in enumerate(ports):
            print(f'{index}: {name}')
        if not ports:
            print('No MIDI inputs found.')
        return 0
    if not 0 <= args.port < len(ports):
        parser.error('invalid input index; omit --port to list inputs')
    app = QApplication([sys.argv[0]])
    midi.ignore_types(sysex=False, timing=True, active_sense=True)
    midi.open_port(args.port)
    try:
        print(f'Listening on {ports[args.port]}. Waiting for LCD commands; '
              'press Shift + Song Mode on CARBON.', flush=True)
        window = Window(midi, args.scale, args.borderless)
        window.show()
        return app.exec()
    finally:
        midi.close_port()


if __name__ == '__main__':
    sys.exit(main())
