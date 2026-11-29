"""Loop a short clip on the H743 without reopening USB at each repeat."""
import argparse
from pathlib import Path
import signal
import threading
import time

from video_link import Decoder, Link, deltas, ports, quantize


def prepare_clip(source, fps, stop, duration):
    payloads = []
    with Decoder(source, fps) as decoder:
        for _ in range(duration * fps):
            if stop.is_set():
                break
            raw = decoder.read()
            if raw is None:
                break
            payloads.append(quantize(raw)[0])
    return payloads


def play(port, payloads, fps, stop):
    with Link(port) as link:
        base = link.handshake()
        started = time.monotonic()
        period = 1 / fps
        count = 0
        status = base
        while not stop.is_set():
            now = time.monotonic()
            due = started + count * period
            if now - due >= period:
                started += now - due
                due = now
            if stop.wait(max(0.0, due - now)):
                break
            status = link.write(count & 0xffffffff, fps, payloads[count % len(payloads)])
            count += 1
            if count % len(payloads) == 0:
                print(f"repeat {count // len(payloads)}: sent={count}, {deltas(status, base)}", flush=True)
        if count:
            print(deltas(link.finish(count & 0xffffffff), base), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("video", type=Path)
    parser.add_argument("--port", help="Select a serial port when multiple H743 boards are connected")
    parser.add_argument("--fps", type=int, choices=(30, 60), default=30)
    parser.add_argument("--seconds", type=int, default=30, choices=range(1, 61), metavar="1..60",
                        help="Maximum clip duration to cache in memory (default: 30 seconds)")
    args = parser.parse_args()
    stop = threading.Event()
    for signum in (signal.SIGINT, signal.SIGTERM):
        signal.signal(signum, lambda *_: stop.set())
    boards = ports()
    port = args.port or (boards[0].device if len(boards) == 1 else None)
    if not port:
        parser.error("Connect one H743 Video Display or select it with --port")
    payloads = prepare_clip(args.video, args.fps, stop, args.seconds)
    if stop.is_set():
        return
    if not payloads:
        parser.error("There are no video frames in the clip")
    print(f"Looping {len(payloads)} frames at {args.fps} FPS on {port}", flush=True)
    play(port, payloads, args.fps, stop)


if __name__ == "__main__":
    main()
