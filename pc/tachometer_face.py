"""Draw the tachometer at the USB display's native video resolution."""
from functools import lru_cache
import math
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageFont

from video_link import HEIGHT, WIDTH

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

SPRITE_PATH = Path(__file__).with_name("assets") / "tachometer-poses.png"
POSE_COLUMNS, POSE_ROWS = 4, 2
SCALE = 4
CENTER_X, CENTER_Y = 41, 40
START_ANGLE, SWEEP_ANGLE = 137, 266
AMBER, RED = "#ffb367", "#ff6857"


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
    return round(IDLE_RPM + 7800 * (1 - math.cos(seconds * math.tau / 6.0)) / 2)


def _point(radius, angle):
    radians = math.radians(angle)
    return ((CENTER_X + radius * math.cos(radians)) * SCALE,
            (CENTER_Y + radius * math.sin(radians)) * SCALE)


def _box(*bounds):
    return tuple(value * SCALE for value in bounds)


@lru_cache(maxsize=None)
def _font(size):
    try:
        return ImageFont.truetype("DejaVuSansMono-Bold.ttf", size * SCALE)
    except OSError:
        return ImageFont.load_default(size=size * SCALE)


def _angle(rpm):
    return START_ANGLE + SWEEP_ANGLE * rpm / MAX_RPM


def _stroke(draw, radius, start, end, color, width):
    draw.arc(_box(CENTER_X - radius, CENTER_Y - radius, CENTER_X + radius, CENTER_Y + radius),
             start, end, fill=color, width=round(width * SCALE))


def _load_poses(path):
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
        pose = cell.crop(shared)
        pose.thumbnail((37 * SCALE, 52 * SCALE), Image.Resampling.LANCZOS)
        poses.append(pose.convert("RGBa"))
    # Reuse one head across poses to keep the outline of the hair stationary.
    head = poses[0].crop((0, 0, poses[0].width, round(poses[0].height * 0.32)))
    for pose in poses[1:]:
        pose.paste(head)
    return poses


def _deform_top(character, bounce):
    """Move the fabric down and out, with fixed edges around the torso."""
    left = round(character.width * 0.20)
    # Start below the orange shirt hem so only the visible top stretches.
    top = round(character.height * 0.47)
    patch = character.crop((left, top, character.width - left, round(character.height * 0.75)))
    width, height = patch.size
    columns = (0, width // 5, width // 2, 4 * width // 5, width)
    rows = (0, 2 * height // 5, 3 * height // 4, height)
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


@lru_cache(maxsize=32)
def _soft_blur_mask(size, displacement):
    width, height = size
    center_y = 0.55 * height + 0.65 * displacement
    mask = Image.new("L", size)
    ImageDraw.Draw(mask).ellipse((0.33 * width, center_y - 3.5 * SCALE,
                                 0.67 * width, center_y + 3.5 * SCALE), fill=255)
    return mask.filter(ImageFilter.GaussianBlur(1.1 * SCALE))


class TachometerFace:
    def __init__(self, sprite_path=SPRITE_PATH):
        self.poses = _load_poses(sprite_path)
        self.background = self._background()

    @staticmethod
    def _background():
        image = Image.new("RGBA", (WIDTH * SCALE, HEIGHT * SCALE), "#0b1118")
        draw = ImageDraw.Draw(image)
        draw.ellipse(_box(15, 14, 67, 66), fill="#141e29", outline="#233342", width=SCALE)
        _stroke(draw, 37, START_ANGLE, _angle(REDLINE_RPM), "#354958", 1.7)
        _stroke(draw, 37, _angle(REDLINE_RPM), _angle(MAX_RPM), "#984b46", 1.7)
        for tick in range(19):
            rpm = tick * 500
            angle = _angle(rpm)
            primary = tick % 2 == 0
            color = ("#f78c79" if rpm >= REDLINE_RPM else "#b1c3cf") if primary else "#586976"
            draw.line((_point(30.5 if primary else 33, angle), _point(34.5, angle)),
                      fill=color, width=round((1 if primary else 0.7) * SCALE))
        for rpm in (0, 3000, 6000, MAX_RPM):
            draw.text(_point(27, _angle(rpm)), str(rpm // 1000), anchor="mm",
                      font=_font(5.5), fill="#aebbc6")
        draw.rounded_rectangle(_box(83, 20, 155, 63), radius=6 * SCALE,
                               fill="#101a24", outline="#2f4354", width=SCALE)
        draw.text(_box(90, 27), "RPM", fill="#a6b8c6", font=_font(7), anchor="lt")
        return image

    def render(self, rpm, top_bounce=0, soft_blur=False):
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
        if soft_blur and position > 5:
            mask = _soft_blur_mask(character.size, top_bounce)
            opacity = min(1, (position - 5) / 1.25)
            if opacity < 1:
                mask = mask.point(lambda alpha: round(alpha * opacity))
            character.paste(character.filter(ImageFilter.GaussianBlur(1.6 * SCALE)), mask=mask)
        image.alpha_composite(character, (CENTER_X * SCALE - pose.width // 2, 14 * SCALE))
        draw = ImageDraw.Draw(image)
        angle = _angle(rpm)
        color = RED if rpm >= REDLINE_RPM else AMBER
        _stroke(draw, 37, START_ANGLE, angle, color, 1.8)
        draw.polygon((_point(38.3, angle - 2.6), _point(38.3, angle + 2.6),
                      _point(31.5, angle)), fill=color)
        draw.text(_box(149, 38), str(round(rpm)), fill=color, font=_font(21), anchor="rt")
        draw.line((_box(90, 58), _box(148, 58)), fill="#344659", width=SCALE)
        draw.line((_box(90, 58), _box(90 + 58 * rpm / MAX_RPM, 58)), fill=color, width=SCALE)
        return image.resize((WIDTH, HEIGHT), Image.Resampling.LANCZOS).convert("RGB")
