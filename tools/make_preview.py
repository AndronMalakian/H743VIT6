#!/usr/bin/env python3
"""Render GIFs with the actual firmware renderer; requires Pillow on the PC."""

import argparse
import io
from pathlib import Path
import subprocess

from PIL import Image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--renderer", type=Path, default=Path("build/host/render-preview"))
    parser.add_argument("--output", type=Path, default=Path("build/preview"))
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    for scene, name in enumerate(("hyperspace", "plasma")):
        frames = []
        for time_ms in range(0, 4000, 66):
            result = subprocess.run(
                [str(args.renderer.resolve()), str(time_ms), str(scene)],
                check=True, capture_output=True,
            )
            with Image.open(io.BytesIO(result.stdout)) as frame:
                frames.append(frame.resize((640, 320), Image.Resampling.NEAREST))
        frames[0].save(args.output / f"{name}.png")
        frames[0].save(
            args.output / f"{name}.gif", save_all=True, append_images=frames[1:],
            duration=66, loop=0, disposal=2,
        )
        print(args.output / f"{name}.gif")


if __name__ == "__main__":
    main()
