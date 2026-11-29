"""GTK controls and live USB output for the H743 tachometer."""
import threading
import time

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, GLib, Gtk
from PIL import Image

from tachometer_face import IDLE_RPM, MAX_RPM, RpmMotion, TachometerFace, demo_rpm
from video_link import HEIGHT, NATIVE_HEIGHT, WIDTH, Link, deltas, pack_native, ports, quantize

FPS = 60
PREVIEW_SCALE = 4
CSS = b"""
window { background: #10151c; color: #ecf1f4; }
.heading { font-size: 24px; font-weight: 700; }
.preview { border-radius: 12px; border: 1px solid #324351; background: #0b1118; }
.controls { background: #19232d; border-radius: 12px; padding: 14px; }
.rpm { font-family: monospace; font-weight: 700; color: #ffb367; }
.status { color: #b9c5cf; }
scale highlight { background: #d99052; }
"""


def display_format(port):
    product = port.product if port else None
    native_rates = {"H743 Video Display 160x128/30": 30, "H743 Video Display 160x128/60": 60}
    return (NATIVE_HEIGHT, native_rates[product]) if product in native_rates else (HEIGHT, FPS)


def transmit(port, latest, stop, report, *, fps=FPS, native=False):
    """Send the most recent UI frame at the same pace as the USB receiver."""
    with Link(port) as link:
        base = link.handshake()
        count = 0
        period = 1 / fps
        deadline = time.monotonic()
        while not stop.wait(max(0, deadline - time.monotonic())):
            now = time.monotonic()
            payload = latest()
            if payload is None:
                break
            status = link.write(count, fps, payload, native=native)
            count += 1
            report(count, deltas(status, base))
            # A stalled host resumes at one frame per period.
            if now - deadline >= period:
                deadline = now
            deadline += period
        return count, deltas(link.finish(count), base)


class Tachometer(Gtk.Application):
    def __init__(self):
        super().__init__(application_id="local.weact.H743Tachometer")
        self.face = TachometerFace()
        self.fps = FPS
        self.display_fps = None
        self.fps_sample = None
        self.motion = RpmMotion()
        self.payload = None
        self.preview_state = None
        self.last_tick = time.monotonic()
        self.auto_started = 0
        self.worker = None
        self.stop = threading.Event()
        self.closing = False
        self.timer = 0

    def do_activate(self):
        if self.get_active_window():
            self.get_active_window().present()
            return
        provider = Gtk.CssProvider()
        provider.load_from_data(CSS)
        Gtk.StyleContext.add_provider_for_display(
            Gdk.Display.get_default(), provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION
        )
        window = Gtk.ApplicationWindow(application=self, title="Тахометр H743")
        window.set_default_size(696, 536)
        window.connect("close-request", self.close)

        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=14)
        for edge in ("top", "bottom", "start", "end"):
            getattr(box, f"set_margin_{edge}")(20)
        window.set_child(box)

        top = Gtk.Box(spacing=8)
        title = Gtk.Label(label="Тахометр H743", xalign=0, hexpand=True)
        title.add_css_class("heading")
        top.append(title)
        self.device = Gtk.DropDown()
        self.device.set_tooltip_text("USB-плата")
        self.device.connect("notify::selected", self.select_device)
        top.append(self.device)
        self.refresh_button = Gtk.Button(icon_name="view-refresh-symbolic")
        self.refresh_button.set_tooltip_text("Обновить список USB-плат")
        self.refresh_button.connect("clicked", self.refresh)
        top.append(self.refresh_button)
        box.append(top)

        self.picture = Gtk.Picture(content_fit=Gtk.ContentFit.CONTAIN, vexpand=True)
        self.picture.set_size_request(WIDTH * PREVIEW_SCALE, HEIGHT * PREVIEW_SCALE)
        self.picture.set_alternative_text("Предпросмотр тахометра и анимации")
        self.picture.add_css_class("preview")
        box.append(self.picture)

        panel = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        panel.add_css_class("controls")
        rpm_row = Gtk.Box(spacing=8)
        rpm_row.append(Gtk.Label(label="Заданные обороты", xalign=0, hexpand=True))
        self.target_label = Gtk.Label(xalign=1)
        self.target_label.add_css_class("rpm")
        rpm_row.append(self.target_label)
        panel.append(rpm_row)
        self.slider = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, MAX_RPM, 50)
        self.slider.set_draw_value(False)
        self.slider.set_increments(50, 500)
        self.slider.set_value(IDLE_RPM)
        for mark in (0, 3000, 6000, MAX_RPM):
            self.slider.add_mark(mark, Gtk.PositionType.BOTTOM, f"{mark:,}".replace(",", " "))
        panel.append(self.slider)

        actions = Gtk.Box(spacing=8)
        self.auto = Gtk.ToggleButton(label="Автопрогон")
        self.auto.connect("toggled", self.toggle_demo)
        actions.append(self.auto)
        self.status = Gtk.Label(xalign=0, hexpand=True, wrap=True, max_width_chars=44)
        self.status.add_css_class("status")
        actions.append(self.status)
        self.connect_button = Gtk.Button(label="Показать на дисплее")
        self.connect_button.add_css_class("suggested-action")
        self.connect_button.connect("clicked", self.toggle_output)
        actions.append(self.connect_button)
        panel.append(actions)
        box.append(panel)

        self.refresh()
        self.update()
        self.timer = GLib.timeout_add(16, self.update)
        window.present()

    def refresh(self, *_):
        self.devices = ports()
        names = [f"H743 · {WIDTH}×{display_format(port)[0]} · {port.device}"
                 for port in self.devices]
        self.device.set_model(Gtk.StringList.new(names or ["USB-плата не найдена"]))
        self.device.set_selected(0)
        self.status.set_label("Готов к выводу по USB" if names else "Предпросмотр на ПК")
        self.select_device()

    def select_device(self, *_):
        if not hasattr(self, "picture"):
            return
        selected = self.device.get_selected()
        port = self.devices[selected] if selected < len(self.devices) else None
        height, self.fps = display_format(port)
        if height != self.face.height:
            self.face = TachometerFace(height=height)
            self.picture.set_size_request(WIDTH * PREVIEW_SCALE, height * PREVIEW_SCALE)
            self.preview_state = None
            self.update()
        self.update_buttons()

    def update_buttons(self, *_):
        if not hasattr(self, "connect_button"):
            return
        active = self.worker is not None
        self.connect_button.set_label("Остановить USB" if active else "Показать на дисплее")
        self.connect_button.set_sensitive(
            not self.stop.is_set() if active else self.device.get_selected() < len(self.devices)
        )
        self.device.set_sensitive(not active)
        self.refresh_button.set_sensitive(not active)

    def toggle_demo(self, button):
        demo = button.get_active()
        self.slider.set_sensitive(not demo)
        if demo:
            self.auto_started = time.monotonic()
        else:
            self.slider.set_value(self.motion.rpm)

    def update(self):
        now = time.monotonic()
        target = demo_rpm(now - self.auto_started) if self.auto.get_active() else self.slider.get_value()
        rpm = self.motion.advance(target, now - self.last_tick)
        self.last_tick = now
        self.target_label.set_label(f"{target:,.0f}".replace(",", " ") + " об/мин")
        fps = self.display_fps if self.worker else self.fps
        state = rpm, self.motion.top_bounce, fps
        if state != self.preview_state:
            self.preview_state = state
            height = self.face.height
            image = self.face.render(rpm, self.motion.top_bounce, hud=True, fps=fps)
            payload, realized = quantize(image.tobytes(),
                                         height=height, dither=Image.Dither.NONE, palette=self.face.palette)
            self.payload = pack_native(payload) if self.face.native else payload
            size = (WIDTH * PREVIEW_SCALE, height * PREVIEW_SCALE)
            image = Image.frombytes("RGB", (WIDTH, height), realized).resize(size, Image.Resampling.NEAREST)
            texture = Gdk.MemoryTexture.new(*size, Gdk.MemoryFormat.R8G8B8,
                                            GLib.Bytes.new(image.tobytes()), size[0] * 3)
            self.picture.set_paintable(texture)
        return GLib.SOURCE_CONTINUE

    def toggle_output(self, *_):
        if self.worker:
            self.stop.set()
            self.status.set_label("Останавливаю USB…")
        elif self.device.get_selected() < len(self.devices):
            port = self.devices[self.device.get_selected()].device
            self.display_fps = None
            self.fps_sample = None
            self.stop.clear()
            self.status.set_label("Открываю USB-порт…")
            self.worker = threading.Thread(target=self.send, args=(port,), daemon=True)
            self.worker.start()
        self.update_buttons()

    def send(self, port):
        def report(count, stats):
            if count == 1 or count % 30 == 0:
                GLib.idle_add(self.report, stats)

        try:
            sent, stats = transmit(port, lambda: self.payload, self.stop, report,
                                   fps=self.fps, native=self.face.native)
            message = f"Показано {stats['shown']} из {sent} кадров"
        except (OSError, RuntimeError) as error:
            message = f"Ошибка USB. {error}"
        GLib.idle_add(self.finished, message)

    def report(self, stats):
        if self.worker and not self.stop.is_set():
            sample = time.monotonic(), stats["shown"]
            if self.fps_sample is None and sample[1] > 0:
                self.fps_sample = sample
            elif self.fps_sample is not None:
                elapsed = sample[0] - self.fps_sample[0]
                if elapsed >= 0.9:
                    self.display_fps = round((sample[1] - self.fps_sample[1]) / elapsed)
                    self.fps_sample = sample
            loss = stats["dropped"] + stats["corrupt"]
            self.status.set_label(f"USB · {self.fps} FPS · показано {stats['shown']} · потери {loss}")
        return GLib.SOURCE_REMOVE

    def finished(self, message):
        self.worker = None
        self.status.set_label(message)
        self.update_buttons()
        if self.closing:
            self.stop_timer()
            self.quit()
        return GLib.SOURCE_REMOVE

    def stop_timer(self):
        if self.timer:
            GLib.source_remove(self.timer)
            self.timer = 0

    def close(self, *_):
        if self.worker:
            self.closing = True
            self.stop.set()
            self.update_buttons()
            return True
        self.stop_timer()
        return False


if __name__ == "__main__":
    raise SystemExit(Tachometer().run())
