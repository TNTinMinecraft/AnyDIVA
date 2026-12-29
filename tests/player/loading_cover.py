"""核验 --check-flow 的首帧预热、动画循环和演出覆盖关系。"""

import argparse
from pathlib import Path

from PIL import Image, ImageChops


def rgb(folder, name):
    """只比较呈现给用户的 RGB，忽略驱动对交换链 alpha 的处理。"""
    with Image.open(folder / f"{name}.png") as source:
        return source.convert("RGB")


def verify(folder):
    """纯加载图与同相位预热图必须完全一致，另外确认动画确实在播放。"""
    frames = {tick: rgb(folder, f"loading-{tick}") for tick in (0, 98, 239, 240)}
    if ImageChops.difference(frames[0], frames[240]).getbbox():
        raise ValueError("Loading animation failed to wrap")
    region = ImageChops.difference(frames[0], frames[98]).getbbox()
    if region is None:
        raise ValueError("Frozen loading animation")
    count = 0
    for mode in (1, 2, 3):
        for tick in (0, 98, 239):
            name = f"loading-over-{mode}-{tick}"
            actual = rgb(folder, name)
            expected = frames[tick]
            if actual.size != expected.size:
                raise ValueError(f"{name} changed resolution")
            bounds = ImageChops.difference(expected, actual).getbbox()
            if bounds:
                raise ValueError(f"{name} leaked scene or UI pixels in {bounds}")
            count += 1
    print(f"{folder.name}: {count} covers identical, loop OK, animation bounds {region}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    for path in parser.parse_args().folders:
        verify(path)
