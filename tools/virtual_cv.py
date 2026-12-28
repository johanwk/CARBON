#!/usr/bin/env python3
"""CARBON USB CV v1: receive only, print statistics or raw CSV."""
import argparse
import csv
import sys
import time

HEADER = bytes.fromhex('f0 00 01 72 49 63 01')


def decode(packet):
    b = bytes(packet)
    if (len(b) != 21 or not b.startswith(HEADER) or b[-1] != 247 or
            max(b[7:-1]) > 127 or b[8] > 3 or b[11] > 15 or max(b[12:20:2]) > 31):
        return None
    return (b[7], (b[8] << 14) | (b[9] << 7) | b[10], b[11],
            *(b[i] * 128 + b[i+1] for i in range(12, 20, 2)))


def main():
    import rtmidi
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='CARBON Port 3', help='exact input name or index')
    parser.add_argument('--seconds', type=float, default=0, help='0: until Ctrl-C')
    parser.add_argument('--csv', action='store_true', help='CSV to stdout; summary to stderr')
    args = parser.parse_args()
    midi = rtmidi.MidiIn(queue_size_limit=4096)
    ports = midi.get_ports()
    index = int(args.port) if args.port.isdecimal() else next((i for i,p in enumerate(ports) if p == args.port), -1)
    if not 0 <= index < len(ports):
        parser.error(f'Choose --port from {list(enumerate(ports))}')
    midi.ignore_types(False, True, True)
    midi.open_port(index)
    writer = csv.writer(sys.stdout)
    if args.csv:
        writer.writerow(['host_s','seq','device_ms','gates_ABCD_bit0_first','A','B','C','D'])
    start = report = time.monotonic()
    previous = None
    frames = gaps = jumps = edges = ignored = 0
    last = start
    maximum = 0.0
    def summary(now):
        print(f'{frames} frames, {frames/max(now-start,0.001):.1f} Hz, {gaps} sequence gaps, '
              f'{jumps} device gaps >4 ms, {edges} gate edges, max host gap {maximum*1000:.1f} ms, '
              f'{ignored} ignored, last (seq,ms,gates,A,B,C,D)={previous}', file=sys.stderr)
    try:
        while True:
            now = time.monotonic()
            if args.seconds and now-start >= args.seconds:
                break
            if now-report >= 1:
                summary(now)
                report = now
            msg = midi.get_message()
            if not msg:
                time.sleep(0.001)
                continue
            frame = decode(msg[0])
            if frame is None:
                ignored += 1
                continue
            if previous:
                gaps += ((frame[0]-previous[0]) & 127) != 1
                jumps += ((frame[1]-previous[1]) & 65535) > 4
                edges += (frame[2]^previous[2]).bit_count()
                maximum = max(maximum, now-last)
            frames += 1
            last, previous = now, frame
            if args.csv:
                writer.writerow([round(now-start,6), *frame])
    except KeyboardInterrupt:
        pass
    finally:
        midi.close_port()
        summary(time.monotonic())


if __name__ == '__main__':
    main()
