import random
import subprocess
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from virtual_cv import HEADER, decode

packets = []
if '--live' in sys.argv:
    import time
    import rtmidi
    midi = rtmidi.MidiIn()
    midi.ignore_types(False, True, True)
    midi.open_port(midi.get_ports().index('CARBON Port 3'))
    try:
        end = time.monotonic()+3
        while time.monotonic()<end:
            msg = midi.get_message()
            if msg and len(msg[0]) == 21:
                packets.append(bytes(msg[0]))
            elif not msg:
                time.sleep(.001)
    finally:
        midi.close_port()
    assert packets and all(decode(p) for p in packets)
    print(len(packets), 'live packets')

rng = random.Random(19)
for _ in range(1000):
    p = HEADER + bytes(rng.randrange(n) for n in [128,4,128,128,16]+[32,128]*4) + b'\xf7'
    packets.append(p)
    k = rng.randrange(21)
    packets.append(p[:k]+bytes([rng.randrange(256)])+p[k+1:])
result = subprocess.check_output([sys.argv[1], 'decode'], input=b''.join(packets)).decode().splitlines()
assert result == [' '.join(map(str,decode(p))) if decode(p) else '-' for p in packets]
print('Python/C++ agreement:', len(result))
