"""Measure CDC throughput and frame delivery on the connected board."""
import argparse
import threading
import time

from video_link import Link, PIXELS, deltas, ports, stream, stream_live


def run(port, count, fps, paced):
    palette = bytes.fromhex("000000f8e0071f00") * 64
    pattern = bytes(range(256)) * (PIXELS // 256)
    frames = [palette + pattern[i:] + pattern[:i] for i in range(256)]
    with Link(port) as link:
        base = link.handshake()
        started = time.monotonic()
        for sequence in range(count):
            if paced:
                time.sleep(max(0.0, started + sequence / fps - time.monotonic()))
            link.write(sequence, fps, frames[sequence % len(frames)])
        link.write(count, 0, b"")
        elapsed = time.monotonic() - started
        until = time.monotonic() + 1
        report = deltas(link.status, base)
        while time.monotonic() < until:
            time.sleep(0.01)
            status = link.poll()
            report = deltas(status, base)
            if status.queued == 0 and report["received"] >= count:
                break
        print(f"{count} frames in {elapsed:.3f}s: {count * (len(frames[0]) + 20) / elapsed:,.0f} B/s")
        print(report)
        if report["received"] != count or report["corrupt"] != 0:
            raise SystemExit("USB reception failed")
        if paced and report["shown"] != count:
            raise SystemExit("Paced playback missed frames")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port")
    parser.add_argument("--fps", type=int, choices=(30, 60), default=60)
    parser.add_argument("--frames", type=int, default=600)
    parser.add_argument("--unpaced", action="store_true")
    sources = parser.add_mutually_exclusive_group()
    sources.add_argument("--video")
    sources.add_argument("--live-test", action="store_true",
                         help="Stream a moving GStreamer test pattern through the live capture path")
    args = parser.parse_args()
    devices = ports()
    port = args.port or (devices[0].device if len(devices) == 1 else None)
    if not port:
        parser.error("Specify --port or connect one H743 Video Display")
    if args.live_test:
        if args.frames < 1:
            parser.error("--frames must be positive")
        stop = threading.Event()

        def progress(count, *_):
            if count == args.frames:
                stop.set()

        count, report = stream_live(port, "test", None, args.fps, stop, progress)
        print(f"Sent {count} live frames: {report}")
        if (report["shown"] != count or count != args.frames or
                any(report[key] for key in ("dropped", "corrupt", "underruns"))):
            raise SystemExit("Live capture missed frames")
    elif args.video:
        count, report = stream(port, args.video, args.fps, threading.Event(), lambda *_: None)
        print(f"Sent {count} video frames: {report}")
        if report["shown"] != count or report["corrupt"]:
            raise SystemExit("Video playback missed frames")
    else:
        if args.frames < 1:
            parser.error("--frames must be positive")
        run(port, args.frames, args.fps, not args.unpaced)


if __name__ == "__main__":
    main()
