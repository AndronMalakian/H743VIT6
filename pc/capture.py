"""Live video sources for Linux: desktop portal/PipeWire and V4L2."""
from contextlib import suppress
import os
from pathlib import Path
import threading
import time
from uuid import uuid4

import gi
from gi.repository import Gio, GLib

from video_link import HEIGHT, PIXELS, WIDTH, quantize

PORTAL = "org.freedesktop.portal.Desktop"
PORTAL_PATH = "/org/freedesktop/portal/desktop"
SCREENCAST = "org.freedesktop.portal.ScreenCast"
REQUEST = "org.freedesktop.portal.Request"
SESSION = "org.freedesktop.portal.Session"


class CaptureCancelled(Exception):
    pass


def capture_devices():
    """Offer capture devices by name without opening them to probe capabilities."""
    devices = []
    for entry in sorted(Path("/sys/class/video4linux").glob("video*")):
        try:
            name = (entry / "name").read_text().strip()
        except OSError:
            name = entry.name
        devices.append((f"/dev/{entry.name}", name))
    return devices


class ScreenCast:
    def __init__(self, stop, parent=""):
        self.stop = stop
        self.parent = parent
        self.connection = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        self.context = GLib.MainContext.new()
        self.session = None
        self.stream_closed = False
        self.closed_subscription = None

    def call(self, path, interface, method, args=None):
        return self.connection.call_sync(PORTAL, path, interface, method, args, None,
                                         Gio.DBusCallFlags.NONE, 4000, None)

    def request(self, method, signature, *args, **options):
        if self.stop.is_set():
            raise CaptureCancelled()
        token = "h743_" + uuid4().hex
        sender = self.connection.get_unique_name()[1:].replace(".", "_")
        path = f"{PORTAL_PATH}/request/{sender}/{token}"
        response = []
        options["handle_token"] = GLib.Variant("s", token)

        def on_response(_connection, _sender, _path, _interface, _signal, params):
            response.append(params.unpack())

        # Subscribe before sending the request to catch immediate portal responses.
        sub = self.connection.signal_subscribe(
            PORTAL, REQUEST, "Response", path, None, Gio.DBusSignalFlags.NONE, on_response
        )
        try:
            (returned,) = self.call(PORTAL_PATH, SCREENCAST, method,
                                   GLib.Variant(signature, (*args, options))).unpack()
            if returned != path:
                with suppress(GLib.Error):
                    self.call(returned, REQUEST, "Close")
                raise RuntimeError("Для захвата требуется актуальный xdg-desktop-portal.")
            while not response and not self.stop.is_set():
                while self.context.iteration(False):
                    pass
                if not response:
                    self.stop.wait(0.01)
            if not response:
                with suppress(GLib.Error):
                    self.call(path, REQUEST, "Close")
                raise CaptureCancelled()
            code, results = response[0]
            if code == 1:
                raise CaptureCancelled()
            if code:
                raise RuntimeError("Система отклонила захват. Снова выберите источник в системном диалоге.")
            return results
        finally:
            self.connection.signal_unsubscribe(sub)

    def open(self):
        self.context.push_thread_default()
        try:
            result = self.request("CreateSession", "(a{sv})", session_handle_token=GLib.Variant(
                "s", "h743_" + uuid4().hex))
            self.session = result["session_handle"]
            self.closed_subscription = self.connection.signal_subscribe(
                PORTAL, SESSION, "Closed", self.session, None,
                Gio.DBusSignalFlags.NONE, self.on_closed
            )
            self.request("SelectSources", "(oa{sv})", self.session,
                         types=GLib.Variant("u", 3), multiple=GLib.Variant("b", False))
            result = self.request("Start", "(osa{sv})", self.session, self.parent)
            (node, _properties), = result["streams"]
            args = GLib.Variant("(oa{sv})", (self.session, {}))
            reply, fds = self.connection.call_with_unix_fd_list_sync(
                PORTAL, PORTAL_PATH, SCREENCAST, "OpenPipeWireRemote", args, None,
                Gio.DBusCallFlags.NONE, 4000, None, None
            )
            return fds.get(reply.unpack()[0]), node
        except BaseException:
            self.close()
            raise
        finally:
            self.context.pop_thread_default()

    def on_closed(self, *_):
        self.stream_closed = True

    def check(self):
        while self.context.iteration(False):
            pass
        if self.stream_closed:
            raise CaptureCancelled()

    def close(self):
        if self.closed_subscription is not None:
            self.connection.signal_unsubscribe(self.closed_subscription)
            self.closed_subscription = None
        if self.session:
            with suppress(GLib.Error):
                self.call(self.session, SESSION, "Close")
            self.session = None


class Capture:
    def __init__(self, kind, stop, source=None, parent=""):
        self.kind = kind
        self.stop = stop
        self.source = source
        self.parent = parent
        self.pipeline = None
        self.portal = None
        self.fd = None

    def __enter__(self):
        gi.require_version("Gst", "1.0")
        from gi.repository import Gst
        Gst.init(None)
        self.gst = Gst
        # Limit the queue at both ends of the scale/convert stage. New data
        # replaces old data if the compositor or capture device outruns USB.
        tail = (" ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 leaky=downstream"
                " ! videoscale add-borders=true ! videoconvert"
                f" ! video/x-raw,format=RGB,width={WIDTH},height={HEIGHT},pixel-aspect-ratio=1/1"
                " ! appsink name=output sync=false max-buffers=1 drop=true wait-on-eos=false")
        try:
            if self.kind == "screen":
                self.portal = ScreenCast(self.stop, self.parent)
                self.fd, node = self.portal.open()
                self.pipeline = Gst.parse_launch("pipewiresrc name=input" + tail)
                source = self.pipeline.get_by_name("input")
                source.set_property("path", str(node))
                source.set_property("fd", self.fd)
            elif self.kind == "v4l2":
                self.pipeline = Gst.parse_launch("v4l2src name=input ! decodebin" + tail)
                self.pipeline.get_by_name("input").set_property("device", self.source)
            elif self.kind == "test":
                self.pipeline = Gst.parse_launch(
                    "videotestsrc is-live=true pattern=ball"
                    " ! video/x-raw,width=640,height=360,framerate=60/1" + tail
                )
            else:
                raise ValueError("Неизвестный источник захвата.")
            self.sink = self.pipeline.get_by_name("output")
            self.bus = self.pipeline.get_bus()
            if self.pipeline.set_state(Gst.State.PLAYING) == Gst.StateChangeReturn.FAILURE:
                self.check()
                raise RuntimeError("Не удалось открыть источник захвата.")
            return self
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def check(self):
        if self.portal:
            self.portal.check()
        gst = self.gst
        message = self.bus.pop_filtered(gst.MessageType.ERROR | gst.MessageType.EOS)
        if message and message.type == gst.MessageType.ERROR:
            error, _details = message.parse_error()
            raise RuntimeError(error.message)
        if message:
            raise RuntimeError("Источник захвата завершил передачу.")

    def read(self, timeout):
        self.check()
        sample = self.sink.emit("try-pull-sample", int(timeout * self.gst.SECOND))
        if sample is None:
            return None
        buffer = sample.get_buffer()
        if buffer.get_size() != PIXELS * 3:
            raise RuntimeError("Источник вернул неожиданный размер RGB-кадра.")
        return buffer.extract_dup(0, PIXELS * 3)

    def __exit__(self, *_):
        if self.pipeline is not None:
            self.pipeline.set_state(self.gst.State.NULL)
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None
        if self.portal:
            self.portal.close()


class LiveEncoder:
    """Keep only the latest encoded frame. Reuse it when the window is static."""
    def __init__(self, kind, source, fps, stop):
        self.stop = stop
        self.period = 1 / fps
        self.cancel = threading.Event()
        self.source = Capture(kind, self.cancel, source)
        self.ready = threading.Event()
        self.latest = None
        self.error = None
        self.worker = threading.Thread(target=self.run, daemon=True)

    def run(self):
        previous = None
        try:
            with self.source as capture:
                deadline = time.monotonic() + 8
                while not self.cancel.is_set() and not self.stop.is_set():
                    start = time.monotonic()
                    raw = capture.read(min(0.05, self.period))
                    if raw is not None:
                        if raw != previous:
                            self.latest = quantize(raw)
                            previous = raw
                            self.ready.set()
                    elif self.latest is None and start >= deadline:
                        raise RuntimeError("Захват запущен, но источник не прислал изображение.")
                    self.cancel.wait(max(0, start + self.period - time.monotonic()))
        except Exception as error:
            self.error = error
            self.ready.set()

    def __enter__(self):
        self.worker.start()
        return self

    def __exit__(self, *_):
        self.cancel.set()
        self.worker.join()

    def frame(self):
        while not self.stop.is_set():
            if self.error:
                raise self.error
            if self.latest is not None:
                return self.latest
            self.ready.wait(0.05)
        return None
