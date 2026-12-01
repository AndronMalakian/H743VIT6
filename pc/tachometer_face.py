"""Draw the tachometer at the USB display's native video resolution."""
from functools import lru_cache
import math
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont, ImageOps

from video_link import HEIGHT, NATIVE_HEIGHT, WIDTH

MAX_RPM = 9000
REDLINE_RPM = 7000
LIFT_START_RPM = 1500
LIFT_END_RPM = 7500
BOUNCE_TRIGGER_RPM = 7200
BOUNCE_RESET_RPM = 6450
BOUNCE_KEYFRAMES = ((0, 0), (0.045, -0.75), (0.155, 4.25),
                    (0.32, -0.75), (0.50, 0))
BOUNCE_SECONDS = BOUNCE_KEYFRAMES[-1][0]
IDLE_RPM = 900
DEMO_SECONDS = 6

SPRITE_PATH = Path(__file__).with_name("assets") / "tachometer-poses-crop-vneck.png"
POSE_COLUMNS, POSE_ROWS = 4, 2
SCALE = 4
AMBER, RED = "#ffc14d", "#ff5148"


class RpmMotion:
    """Follow the commanded RPM with a time-based rise and fall."""

    def __init__(self, rpm=IDLE_RPM):
        self.rpm = rpm
        self.bounce_elapsed = BOUNCE_SECONDS
        self.bounce_armed = rpm < BOUNCE_TRIGGER_RPM

    def advance(self, target, seconds):
        target = min(MAX_RPM, max(0, target))
        tau = 0.105 if target > self.rpm else 0.165
        seconds = max(0, seconds)
        self.rpm += (target - self.rpm) * -math.expm1(-seconds / tau)
        if abs(target - self.rpm) < 0.5:
            self.rpm = target
        self.bounce_elapsed = min(BOUNCE_SECONDS, self.bounce_elapsed + seconds)
        if self.bounce_armed and self.rpm >= BOUNCE_TRIGGER_RPM:
            self.bounce_elapsed = 0
            self.bounce_armed = False
        elif self.rpm <= BOUNCE_RESET_RPM:
            self.bounce_armed = True
        return self.rpm

    @property
    def top_bounce(self):
        """Tension, release, and settling of the fabric in supersampled pixels."""
        for (start, before), (end, after) in zip(BOUNCE_KEYFRAMES, BOUNCE_KEYFRAMES[1:]):
            if self.bounce_elapsed < end:
                progress = (self.bounce_elapsed - start) / (end - start)
                eased = progress * progress * (3 - 2 * progress)
                return round((before + (after - before) * eased) * SCALE)
        return 0


def demo_rpm(seconds):
    # Raise and lower the revs smoothly through the entire pose range.
    return round(IDLE_RPM + 7800 * (1 - math.cos(seconds * math.tau / DEMO_SECONDS)) / 2)


def _box(*bounds):
    return tuple(value * SCALE for value in bounds)


@lru_cache(maxsize=None)
def _font(size):
    try:
        return ImageFont.truetype("DejaVuSansMono-Bold.ttf", size * SCALE)
    except OSError:
        return ImageFont.load_default(size=size * SCALE)


def _load_poses(path, pose_size):
    with Image.open(path) as source:
        sheet = source.convert("RGBA")
    cell_width = sheet.width / POSE_COLUMNS
    cell_height = sheet.height / POSE_ROWS
    cells, bounds = [], []
    for row in range(POSE_ROWS):
        for col in range(POSE_COLUMNS):
            cell = sheet.crop(tuple(round(value) for value in
                                    (col * cell_width, row * cell_height,
                                     (col + 1) * cell_width, (row + 1) * cell_height)))
            # Ignore faint alpha specks when finding the shared character bounds.
            bbox = cell.getchannel("A").point(lambda alpha: 255 if alpha > 32 else 0).getbbox()
            if bbox is None:
                raise ValueError(f"Пустой кадр анимации ({row + 1}, {col + 1}).")
            cells.append(cell)
            bounds.append(bbox)
    shared = (min(box[0] for box in bounds), min(box[1] for box in bounds),
              max(box[2] for box in bounds), max(box[3] for box in bounds))
    poses = []
    for cell in cells:
        # Use one origin and scale so the head and shoulders stay in place.
        pose = ImageOps.contain(cell.crop(shared), _box(*pose_size), Image.Resampling.LANCZOS)
        poses.append(pose.convert("RGBa"))
    # Reuse one head across poses to keep the outline of the hair stationary.
    head = poses[0].crop((0, 0, poses[0].width, round(poses[0].height * 0.32)))
    for pose in poses[1:]:
        pose.paste(head)
    return poses


def _deform_top(character, bounce):
    """Move the fabric down and out, with fixed edges around the torso."""
    left = round(character.width * 0.20)
    # Keep the motion between the raised shirt and the crop top's lower band.
    top = round(character.height * 0.47)
    bottom = round(character.height * 0.66)
    patch = character.crop((left, top, character.width - left, bottom))
    width, height = patch.size
    columns = (0, width // 5, width // 2, 4 * width // 5, width)
    rows = (0, height // 2, 3 * height // 4, height)
    stretch = bounce / (14 * SCALE)
    vertices = []
    for y, vertical in zip(rows, (0, 1, 0.75, 0)):
        row = []
        for x, horizontal in zip(columns, (0, 0.9, 1, 0.9, 0)):
            weight = vertical * horizontal
            row.append((x + (width / 2 - x) * stretch * weight, y - bounce * weight))
        vertices.append(row)

    mesh = []
    for row, (y0, y1) in enumerate(zip(rows, rows[1:])):
        for col, (x0, x1) in enumerate(zip(columns, columns[1:])):
            upper, lower = vertices[row], vertices[row + 1]
            mesh.append(((x0, y0, x1, y1),
                         (*upper[col], *lower[col], *lower[col + 1], *upper[col + 1])))
    character.paste(patch.transform(patch.size, Image.Transform.MESH, mesh,
                                   Image.Resampling.BICUBIC), (left, top))


class TachometerFace:
    def __init__(self, sprite_path=SPRITE_PATH, *, height=HEIGHT):
        self.height = height
        self.native = height == NATIVE_HEIGHT
        self.radius = height // 2 - 3
        self.center_x = WIDTH // 2
        self.center_y = height // 2 + (1 if self.native else 0)
        self.start_angle, self.sweep_angle = (128, 284) if self.native else (137, 266)
        self.pose_size = (80, 108) if self.native else (37, 52)
        self.poses = _load_poses(sprite_path, self.pose_size)
        self.background = self._background()
        self.palette = self._animation_palette() if self.native else None

    def _animation_palette(self):
        # Quantize the whole RPM range together so the background keeps its color.
        samples = range(0, MAX_RPM + 1, 750)
        atlas = Image.new("RGB", (WIDTH, self.height * len(samples)))
        for row, rpm in enumerate(samples):
            atlas.paste(self.render(rpm), (0, row * self.height))
        return atlas.quantize(colors=256, method=Image.Quantize.MEDIANCUT)

    def _circle(self, radius):
        return _box(self.center_x - radius, self.center_y - radius,
                    self.center_x + radius, self.center_y + radius)

    def _angle(self, rpm):
        return self.start_angle + self.sweep_angle * rpm / MAX_RPM

    def _point(self, radius, angle):
        radians = math.radians(angle)
        return _box(self.center_x + radius * math.cos(radians),
                    self.center_y + radius * math.sin(radians))

    def _stroke(self, draw, start, end, color, width):
        draw.arc(self._circle(self.radius), start, end, fill=color, width=round(width * SCALE))

    def _background(self):
        image = Image.new("RGBA", (WIDTH * SCALE, self.height * SCALE), "#080a0e")
        draw = ImageDraw.Draw(image)
        draw.ellipse(self._circle(self.radius - 11),
                     fill="#19212b", outline="#394756", width=SCALE)
        self._stroke(draw, self.start_angle, self._angle(REDLINE_RPM), "#546778", 1.7)
        self._stroke(draw, self._angle(REDLINE_RPM), self._angle(MAX_RPM), "#b95350", 1.7)
        for rpm in range(0, MAX_RPM + 1, 250 if self.native else 500):
            angle = self._angle(rpm)
            primary = rpm % 1000 == 0
            if rpm >= REDLINE_RPM:
                color = "#ffb6a9" if primary else "#c6817c"
            else:
                color = "#eef4fa" if primary else "#8497aa"
            length = 6.5 if primary else (4 if rpm % 500 == 0 else 3.2)
            draw.line((self._point(self.radius - length, angle), self._point(self.radius - 2.5, angle)),
                      fill=color, width=round((1 if primary else 0.7) * SCALE))
        for rpm in range(0, MAX_RPM + 1, 1000 if self.native else 3000):
            draw.text(self._point(self.radius - 10, self._angle(rpm)), str(rpm // 1000),
                      anchor="mm", font=_font(6.5 if self.native else 5.5),
                      fill="#ffb6a9" if rpm >= REDLINE_RPM else "#f4f8fc")
        return image

    def render(self, rpm, top_bounce=0, *, hud=False, fps=None, output_size=None, show_fps=True):
        rpm = min(MAX_RPM, max(0, rpm))
        fraction = (rpm - LIFT_START_RPM) / (LIFT_END_RPM - LIFT_START_RPM)
        position = min(1, max(0, fraction)) * (len(self.poses) - 1)
        index = int(position)
        pose = self.poses[index]
        if index < len(self.poses) - 1 and position > index:
            blend = position - index
            if index == len(self.poses) - 2:
                # The final tug gathers speed and then settles at the raised pose.
                blend = blend * blend * (3 - 2 * blend)
            pose = Image.blend(pose, self.poses[index + 1], blend)

        image = self.background.copy()
        character = pose.convert("RGBA")
        if top_bounce:
            _deform_top(character, top_bounce)
        space = self.height * SCALE - pose.height
        top = space - 2 * SCALE if self.native else space // 2
        image.alpha_composite(character, (self.center_x * SCALE - pose.width // 2, top))
        draw = ImageDraw.Draw(image)
        angle = self._angle(rpm)
        color = RED if rpm >= REDLINE_RPM else AMBER
        self._stroke(draw, self.start_angle, angle, color, 1.8)
        draw.polygon((self._point(self.radius + 1.3, angle - 2.6),
                      self._point(self.radius + 1.3, angle + 2.6),
                      self._point(self.radius - 5.5, angle)), fill=color)
        if hud:
            text_y = self.height - 10
            if show_fps:
                fps_label = "-- FPS" if fps is None else f"{fps} FPS"
                draw.text(_box(3, text_y), fps_label, fill="#edf3fa", font=_font(8), anchor="lt")
            draw.text(_box(WIDTH - 3, text_y), f"{round(rpm)} RPM",
                      fill=color, font=_font(8), anchor="rt")
        return image.resize(output_size or (WIDTH, self.height), Image.Resampling.LANCZOS).convert("RGB")
