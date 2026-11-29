"""Render the standalone tachometer loops stored in MCU flash."""
from pathlib import Path
import struct
import sys

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "pc"))

from tachometer_face import DEMO_SECONDS, RpmMotion, TachometerFace, demo_rpm
from video_link import HEIGHT, NATIVE_HEIGHT, PALETTE_BYTES, WIDTH, quantize

INDEXED_FPS, RGB666_FPS = 60, 120
BLOCK_BYTES = 127


def encode_delta(before, after):
    """Encode changed byte runs. The final zero leaves the remaining bytes intact."""
    encoded = bytearray()
    cursor = 0
    start = end = 0

    def literal():
        nonlocal cursor
        skip = start - cursor
        if skip > BLOCK_BYTES:
            encoded.extend(struct.pack("<BH", 0xff, skip))
        elif skip:
            encoded.append(0x80 | (skip - 1))
        encoded.append(end - start)
        encoded.extend(after[start:end])
        cursor = end

    for i, (old, new) in enumerate(zip(before, after)):
        if old == new:
            continue
        if start == end:
            start = i
        elif i - end > 1 or i - start >= BLOCK_BYTES:
            literal()
            start = i
        end = i + 1
    if start != end:
        literal()
    encoded.append(0)
    return encoded


def render_loop(height, *, rgb666=False):
    face = TachometerFace(height=height)
    palette = None if rgb666 else (face.palette if face.native else face._animation_palette())
    channel_mask = bytes(value & 0xfc for value in range(256))
    motion = RpmMotion()
    fps = RGB666_FPS if rgb666 else INDEXED_FPS
    count = DEMO_SECONDS * fps
    # Warm up the RPM filter so motion is continuous across the loop boundary.
    for i in range(-count, 0):
        motion.advance(demo_rpm(i / fps), 1 / fps)
    offsets = []
    frames = bytearray()
    previous = None
    base = None
    colors = b""
    for i in range(count):
        rpm = motion.advance(demo_rpm(i / fps), 1 / fps)
        raw = face.render(rpm, motion.top_bounce).tobytes()
        if rgb666:
            frame = raw.translate(channel_mask)
        else:
            payload, _ = quantize(raw, height=height, dither=Image.Dither.NONE, palette=palette)
            colors, frame = payload[:PALETTE_BYTES], payload[PALETTE_BYTES:]
        if base is None:
            base = frame
        keyframe = i % fps == 0
        if keyframe:
            offsets.append(len(frames))
        frames.extend(struct.pack("<H", round(rpm)))
        frames.extend(encode_delta(base if keyframe else previous, frame))
        previous = frame
    return colors + struct.pack(f"<{len(offsets) + 1}I", fps, *offsets) + base + frames


def main():
    destination = ROOT / "assets"
    destination.mkdir(exist_ok=True)
    for height, rgb666 in ((HEIGHT, False), (NATIVE_HEIGHT, False), (NATIVE_HEIGHT, True)):
        suffix = "-rgb666" if rgb666 else ""
        path = destination / f"tachometer-{WIDTH}x{height}{suffix}.bin"
        data = render_loop(height, rgb666=rgb666)
        path.write_bytes(data)
        print(f"{path.relative_to(ROOT)} ({len(data):,} bytes)")


if __name__ == "__main__":
    main()
