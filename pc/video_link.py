"""Encode 160×80 video for the H743 and stream it over USB CDC."""
from collections import deque
from contextlib import closing
from dataclasses import dataclass
import os
from pathlib import Path
from queue import Empty, Full, Queue
import re
import shutil
import struct
import subprocess
import tempfile
import threading
import time
import zlib

from PIL import Image
import serial
from serial.tools.list_ports import comports

WIDTH, HEIGHT, NATIVE_HEIGHT = 160, 80, 128
PIXELS = WIDTH * HEIGHT
PALETTE_BYTES = 512
INDEX_RUN = re.compile(rb"(.)\1{2,}", re.DOTALL)
FRAME = struct.Struct("<4sIIII")
STATUS = struct.Struct("<4s8I")
VID, PID = 0x1209, 0x0001
SERIAL = "H743-VIDEO"


def ports():
    return [p for p in comports() if (p.vid, p.pid, p.serial_number) == (VID, PID, SERIAL)]


def ffmpeg_executable():
    configured = os.getenv("H743_FFMPEG")
    if configured:
        return configured
    exe = shutil.which("ffmpeg")
    if exe:
        return exe
    try:
        from imageio_ffmpeg import get_ffmpeg_exe
    except ImportError:
        bundled = Path(__file__).resolve().parents[1] / "build/pc-deps/imageio_ffmpeg/binaries"
        exe = next((p for p in bundled.glob("ffmpeg-*") if os.access(p, os.X_OK)), None)
        if exe:
            return str(exe)
        raise RuntimeError("Установите FFmpeg или пакет imageio-ffmpeg.") from None
    return get_ffmpeg_exe()


def quantize(raw, *, height=HEIGHT, dither=Image.Dither.FLOYDSTEINBERG, palette=None):
    """The preview uses the same quantized palette and indices as the LCD."""
    image = Image.frombytes("RGB", (WIDTH, height), raw)
    # Quantize against an adaptive palette. Video uses spatial dithering by default.
    if palette is None:
        palette = image.quantize(colors=256, method=Image.Quantize.MEDIANCUT)
    indexed = image.quantize(palette=palette, dither=dither)
    colors = list(indexed.getpalette() or [])
    colors.extend([0] * (768 - len(colors)))
    rgb565 = [(colors[i] >> 3) << 11 | (colors[i + 1] >> 2) << 5 | colors[i + 2] >> 3
              for i in range(0, 768, 3)]
    realized_palette = bytes(channel for value in rgb565 for channel in (
        ((value >> 11) & 31) * 255 // 31,
        ((value >> 5) & 63) * 255 // 63,
        (value & 31) * 255 // 31,
    ))
    indexed.putpalette(realized_palette)
    return struct.pack("<256H", *rgb565) + indexed.tobytes(), indexed.convert("RGB").tobytes()


def pack_native(payload):
    """Pack full-screen palette indices into literal and repeated blocks."""
    indices = payload[PALETTE_BYTES:]
    if len(indices) != WIDTH * NATIVE_HEIGHT:
        raise ValueError("Ожидался кадр 160×128.")
    packed = bytearray(payload[:PALETTE_BYTES])

    def literal(start, end):
        for offset in range(start, end, 128):
            chunk = indices[offset:min(offset + 128, end)]
            packed.append(len(chunk) - 1)
            packed.extend(chunk)

    cursor = 0
    for run in INDEX_RUN.finditer(indices):
        literal(cursor, run.start())
        value = indices[run.start()]
        for offset in range(run.start(), run.end(), 128):
            count = min(128, run.end() - offset)
            packed.extend((0x80 | (count - 1), value))
        cursor = run.end()
    literal(cursor, len(indices))
    if len(packed) > PALETTE_BYTES + PIXELS:
        raise ValueError("Кадр 160×128 не помещается в буфер USB после сжатия.")
    return bytes(packed)


@dataclass
class Status:
    received: int
    shown: int
    dropped: int
    corrupt: int
    underruns: int
    sequence: int
    queued: int
    generation: int


class Link:
    def __init__(self, port):
        self.serial = serial.Serial(port, timeout=0, write_timeout=0.5, exclusive=True)
        self.buffer = bytearray()
        self.status = None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.serial.close()

    def poll(self):
        self.buffer.extend(self.serial.read(self.serial.in_waiting))
        while len(self.buffer) >= STATUS.size:
            start = self.buffer.find(b"H3S1")
            if start < 0:
                del self.buffer[:-3]
                break
            del self.buffer[:start]
            if len(self.buffer) < STATUS.size:
                break
            self.status = Status(*STATUS.unpack_from(self.buffer)[1:])
            del self.buffer[:STATUS.size]
        return self.status

    def handshake(self):
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            if self.poll() is not None:
                return self.status
            time.sleep(0.01)
        raise RuntimeError("Плата не ответила. Проверьте USB и прошивку H743 Video Display.")

    def write(self, sequence, fps, payload, *, native=False):
        magic = b"H3V2" if native else b"H3V1"
        packet = FRAME.pack(magic, len(payload), sequence, zlib.crc32(payload), fps) + payload
        if self.serial.write(packet) != len(packet):
            raise IOError("USB принял неполный кадр.")
        return self.poll()

    def finish(self, count):
        self.write(count, 0, b"")
        deadline = time.monotonic() + 1.0
        while time.monotonic() < deadline:
            status = self.poll()
            if status and status.queued == 0 and (count == 0 or status.sequence == count - 1):
                break
            time.sleep(0.01)
        return self.poll()


class Decoder:
    """FFmpeg streams constant-rate RGB frames fitted inside the LCD area."""
    def __init__(self, source, fps):
        self.log = tempfile.TemporaryFile()
        try:
            self.process = subprocess.Popen([
                ffmpeg_executable(), "-hide_banner", "-loglevel", "error", "-nostdin",
                "-i", str(source), "-an", "-sn", "-dn",
                "-vf", f"fps={fps},scale=w='max(2,trunc(min(160,80*dar)/2)*2)':"
                       "h='max(2,trunc(min(80,160/dar)/2)*2)',setsar=1,"
                       "pad=160:80:(ow-iw)/2:(oh-ih)/2,format=rgb24",
                "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1",
            ], stdout=subprocess.PIPE, stderr=self.log)
        except BaseException:
            self.log.close()
            raise

    def __enter__(self):
        return self

    def __exit__(self, *_):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.process.stdout.close()
        self.log.close()

    def interrupt(self):
        if self.process.poll() is None:
            try:
                self.process.terminate()
            except ProcessLookupError:
                pass

    def read(self):
        frame = self.process.stdout.read(PIXELS * 3)
        if len(frame) == PIXELS * 3:
            return frame
        exit_code = self.process.wait(timeout=5)
        if exit_code or frame:
            self.log.seek(0)
            detail = self.log.read().decode(errors="replace").strip()
            raise RuntimeError(detail or "FFmpeg вернул неполный кадр.")
        return None


def deltas(status, base):
    names = ("received", "shown", "dropped", "corrupt", "underruns")
    return {name: (getattr(status, name) - getattr(base, name)) & 0xffffffff for name in names}


def encoded_frames(source, fps, stop):
    # Serial writes may block for most of a frame period. Quantization runs
    # concurrently so USB never has to wait for CPU work on the next frame.
    queue = Queue(maxsize=8)
    cancel = threading.Event()
    decoder = Decoder(source, fps)

    def enqueue(value):
        while not (stop.is_set() or cancel.is_set()):
            try:
                queue.put(value, timeout=0.05)
                return True
            except Full:
                pass
        return False

    def produce():
        try:
            with decoder:
                while not (stop.is_set() or cancel.is_set()):
                    raw = decoder.read()
                    if raw is None or not enqueue(quantize(raw)):
                        break
        except Exception as error:
            enqueue(error)
        finally:
            enqueue(None)

    worker = threading.Thread(target=produce, daemon=True)
    worker.start()
    try:
        while not stop.is_set():
            try:
                item = queue.get(timeout=0.05)
            except Empty:
                continue
            if item is None:
                return
            if isinstance(item, Exception):
                raise item
            yield item
    finally:
        cancel.set()
        decoder.interrupt()
        worker.join()


def stream(port, source, fps, stop, progress):
    with Link(port) as link, closing(encoded_frames(source, fps, stop)) as encoded:
        base = link.handshake()
        count = 0
        # Absorb initial decoder and quantizer latency before starting playback.
        prefill = deque()
        for _ in range(4):
            frame = next(encoded, None)
            if frame is None:
                break
            prefill.append(frame)
        if not prefill and not stop.is_set():
            raise RuntimeError("В файле нет видеокадров.")
        start = time.monotonic()
        while not stop.is_set():
            frame = prefill.popleft() if prefill else next(encoded, None)
            if frame is None:
                break
            payload, preview = frame
            now = time.monotonic()
            due = start + count / fps
            if now - due > 1 / fps:
                # Severe stalls shift future deadlines instead of flooding the board.
                start += now - due
                due = now
            if stop.wait(max(0.0, due - now)):
                break
            status = link.write(count, fps, payload)
            count += 1
            progress(count, preview, deltas(status, base))
        return count, deltas(link.finish(count), base)


def stream_live(port, kind, source, fps, stop, progress):
    from capture import CaptureCancelled, LiveEncoder

    with Link(port) as link:
        base = link.handshake()
        count = 0
        period = 1 / fps
        due = time.monotonic()
        with LiveEncoder(kind, source, fps, stop) as encoder:
            try:
                while not stop.wait(max(0.0, due - time.monotonic())):
                    frame = encoder.frame()
                    if frame is None:
                        break
                    payload, preview = frame
                    now = time.monotonic()
                    if now - due >= period:
                        due = now
                    status = link.write(count, fps, payload)
                    count += 1
                    progress(count, preview, deltas(status, base))
                    due += period
            except CaptureCancelled:
                pass
        return count, deltas(link.finish(count), base)
