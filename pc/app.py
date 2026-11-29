"""GTK desktop player for the WeAct STM32H743 display."""
import threading

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, Gio, GLib, Gtk, Pango

from capture import capture_devices
from video_link import HEIGHT, WIDTH, ports, stream, stream_live


CSS = b"""
window { background: #12171d; color: #e7edf2; }
.panel { background: #1b232b; border-radius: 14px; padding: 18px; }
.preview { background: #080c10; border: 1px solid #36434e; border-radius: 10px; }
.muted { color: #aab8c3; }
.title { font-size: 24px; font-weight: 700; }
.section { font-weight: 700; }
.metric { font-family: monospace; color: #88dbc8; }
"""


class Player(Gtk.Application):
    def __init__(self):
        super().__init__(application_id="local.weact.H743Video")
        self.source = None
        self.worker = None
        self.stop = threading.Event()
        self.lock = threading.Lock()
        self.pending = None
        self.closing = False

    def do_activate(self):
        if self.get_active_window():
            self.get_active_window().present()
            return
        provider = Gtk.CssProvider()
        provider.load_from_data(CSS)
        Gtk.StyleContext.add_provider_for_display(
            Gdk.Display.get_default(), provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION
        )
        window = Gtk.ApplicationWindow(application=self, title="H743 Video Display")
        window.set_default_size(730, 570)
        window.connect("close-request", self.close)

        outer = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=14)
        for edge in ("top", "bottom", "start", "end"):
            getattr(outer, f"set_margin_{edge}")(22)
        window.set_child(outer)
        outer.append(self.label("Видео на H743", "title"))

        preview_panel = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        preview_panel.add_css_class("panel")
        preview_panel.set_vexpand(True)
        self.preview = Gtk.Picture()
        self.preview.set_content_fit(Gtk.ContentFit.CONTAIN)
        self.preview.add_css_class("preview")
        self.preview.set_vexpand(True)
        self.preview.set_size_request(320, 160)
        self.preview.set_alternative_text("Предпросмотр кадра с палитрой дисплея")
        preview_panel.append(self.preview)
        preview_panel.append(self.label("160 × 80   ·   256 цветов", "muted"))
        outer.append(preview_panel)

        controls = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        controls.add_css_class("panel")
        sources = Gtk.Box(spacing=10)
        sources.append(self.label("Источник", "section"))
        self.mode = Gtk.DropDown.new_from_strings(
            ["Видеофайл", "Окно / экран", "HDMI / карта захвата"]
        )
        self.mode.set_hexpand(True)
        sources.append(self.mode)
        controls.append(sources)
        self.source_options = Gtk.Stack()
        controls.append(self.source_options)

        file_row = Gtk.Box(spacing=8)
        self.filename = self.label("Файл не выбран", "muted")
        self.filename.set_max_width_chars(32)
        self.filename.set_ellipsize(Pango.EllipsizeMode.END)
        self.filename.set_hexpand(True)
        self.choose_button = Gtk.Button(label="Выбрать видео…")
        self.choose_button.connect("clicked", self.choose)
        file_row.append(self.choose_button)
        file_row.append(self.filename)
        self.source_options.add_named(file_row, "file")
        self.source_options.add_named(
            self.label("Выбор окна или монитора откроется при запуске передачи.", "muted"), "screen"
        )
        self.capture_device = Gtk.DropDown()
        self.capture_device.set_tooltip_text("Устройство видеозахвата")
        self.source_options.add_named(self.capture_device, "v4l2")
        self.mode.connect("notify::selected", self.source_changed)

        settings = Gtk.Box(spacing=8)
        self.device = Gtk.DropDown()
        self.device.set_hexpand(True)
        self.device.connect("notify::selected", lambda *_: self.buttons())
        self.refresh_button = Gtk.Button(icon_name="view-refresh-symbolic")
        self.refresh_button.set_tooltip_text("Обновить список USB-плат")
        self.refresh_button.connect("clicked", self.refresh_devices)
        self.rate = Gtk.DropDown.new_from_strings(["60 FPS", "30 FPS"])
        settings.append(self.device)
        settings.append(self.refresh_button)
        settings.append(self.rate)
        controls.append(settings)

        actions = Gtk.Box(spacing=8)
        self.start_button = Gtk.Button(label="Передать")
        self.start_button.add_css_class("suggested-action")
        self.start_button.connect("clicked", self.start)
        self.stop_button = Gtk.Button(label="Стоп")
        self.stop_button.connect("clicked", self.request_stop)
        actions.append(self.start_button)
        actions.append(self.stop_button)
        controls.append(actions)
        outer.append(controls)

        self.metrics = self.label("", "metric")
        self.status = self.label("Готово к подключению", "muted")
        self.status.set_wrap(True)
        self.status.set_max_width_chars(80)
        outer.append(self.metrics)
        outer.append(self.status)
        self.refresh_devices()
        GLib.timeout_add(33, self.update_view)
        window.present()

    @staticmethod
    def label(text, style):
        label = Gtk.Label(label=text, xalign=0)
        label.add_css_class(style)
        return label

    def refresh_devices(self, *_):
        self.devices = ports()
        self.capture_sources = capture_devices()
        self.capture_device.set_model(Gtk.StringList.new(
            [f"{name}  ·  {path}" for path, name in self.capture_sources] or ["Устройства захвата не найдены"]
        ))
        self.capture_device.set_selected(0)
        names = [f"H743 Video Display  ·  {port.device}" for port in self.devices]
        self.device.set_model(Gtk.StringList.new(names or ["Плата не найдена"]))
        self.device.set_selected(0)
        if not self.worker:
            self.status.set_text("Выберите источник и нажмите «Передать»." if names
                                 else "Подключите USB-C платы и обновите список.")
        self.buttons()

    def active_source(self):
        return ("file", "screen", "v4l2")[self.mode.get_selected()]

    def source_changed(self, *_):
        self.source_options.set_visible_child_name(self.active_source())
        self.buttons()

    def buttons(self):
        if not hasattr(self, "start_button"):
            return
        active = self.worker is not None
        mode = self.active_source()
        source_ready = (self.source is not None if mode == "file" else
                        mode == "screen" or bool(self.capture_sources))
        self.start_button.set_sensitive(not active and source_ready and bool(self.devices))
        self.stop_button.set_sensitive(active and not self.stop.is_set())
        for widget in (self.choose_button, self.device, self.rate, self.refresh_button,
                       self.mode, self.capture_device):
            widget.set_sensitive(not active)

    def choose(self, *_):
        chooser = Gtk.FileChooserNative.new(
            "Выбрать видео", self.get_active_window(), Gtk.FileChooserAction.OPEN, "Открыть", "Отмена"
        )
        video_filter = Gtk.FileFilter()
        video_filter.set_name("Видео")
        video_filter.add_mime_type("video/*")
        for pattern in ("*.gif", "*.webp", "*.mkv", "*.mp4", "*.webm", "*.mov", "*.avi"):
            video_filter.add_pattern(pattern)
        chooser.add_filter(video_filter)
        all_files = Gtk.FileFilter()
        all_files.set_name("Все файлы")
        all_files.add_pattern("*")
        chooser.add_filter(all_files)
        self.chooser = chooser
        chooser.connect("response", self.file_selected)
        chooser.show()

    def file_selected(self, chooser, response):
        if response == Gtk.ResponseType.ACCEPT:
            source = chooser.get_file().get_path()
            if source:
                self.source = source
                self.filename.set_text(Gio.File.new_for_path(source).get_basename())
                self.filename.set_tooltip_text(source)
                self.buttons()
            else:
                self.status.set_text("Выберите видеофайл на локальном диске.")
        chooser.destroy()
        self.chooser = None

    def start(self, *_):
        if not self.start_button.get_sensitive():
            return
        port = self.devices[self.device.get_selected()].device
        fps = (60, 30)[self.rate.get_selected()]
        kind = self.active_source()
        source = self.source
        if kind == "v4l2":
            source = self.capture_sources[self.capture_device.get_selected()][0]
        self.stop.clear()
        self.metrics.set_text("")
        self.status.set_text("Выберите окно или монитор в системном диалоге…" if kind == "screen"
                             else f"Открываю источник и USB-порт для {fps} FPS…")
        self.worker = threading.Thread(target=self.send, args=(port, kind, source, fps), daemon=True)
        self.worker.start()
        self.buttons()

    def request_stop(self, *_):
        self.stop.set()
        self.status.set_text("Останавливаю передачу…")
        self.buttons()

    def send(self, port, kind, source, fps):
        def report(count, preview, stats):
            with self.lock:
                self.pending = count, preview, stats

        try:
            if kind == "file":
                count, stats = stream(port, source, fps, self.stop, report)
            else:
                count, stats = stream_live(port, kind, source, fps, self.stop, report)
            if not count and kind == "screen":
                text = "Захват отменён."
            elif self.stop.is_set() or kind != "file":
                text = "Передача остановлена."
            else:
                text = "Видео передано."
            if stats["shown"] != count:
                text = f"Показано {stats['shown']} из {count} кадров."
            GLib.idle_add(self.finished, text, count, stats)
        except Exception as error:
            GLib.idle_add(self.finished, f"Ошибка передачи. {error}", None, None)

    def set_preview(self, data):
        texture = Gdk.MemoryTexture.new(WIDTH, HEIGHT, Gdk.MemoryFormat.R8G8B8,
                                        GLib.Bytes.new(data), WIDTH * 3)
        self.preview.set_paintable(texture)

    def set_metrics(self, count, stats):
        self.metrics.set_text(
            f"Отправлено {count}   Показано {stats['shown']}   "
            f"Потеряно {stats['dropped'] + stats['corrupt']}   Паузы {stats['underruns']}"
        )

    def update_view(self):
        with self.lock:
            pending, self.pending = self.pending, None
        if pending:
            count, preview, stats = pending
            self.set_preview(preview)
            self.set_metrics(count, stats)
            if self.worker and not self.stop.is_set():
                self.status.set_text("Передача по USB")
        return True

    def finished(self, message, count, stats):
        self.update_view()
        self.worker = None
        if stats is not None:
            self.set_metrics(count, stats)
        self.status.set_text(message)
        self.buttons()
        if self.closing:
            self.quit()
        return False

    def close(self, *_):
        if not self.worker:
            return False
        self.closing = True
        self.request_stop()
        return True


if __name__ == "__main__":
    raise SystemExit(Player().run())
