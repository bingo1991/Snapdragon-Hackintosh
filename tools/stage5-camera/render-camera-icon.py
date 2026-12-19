#!/usr/bin/env python3
"""Render the X1E Camera.app macOS-style icon and write a PNG/ICNS pair."""
from __future__ import annotations

import argparse
import io
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageOps


SIZE = 2048


def vertical_gradient(top: str, bottom: str) -> Image.Image:
    gradient = Image.linear_gradient("L").resize((SIZE, SIZE), Image.Resampling.BICUBIC)
    return ImageOps.colorize(gradient, black=top, white=bottom).convert("RGBA")


def radial_gradient(center: str, middle: str, edge: str, diameter: int) -> Image.Image:
    gradient = Image.radial_gradient("L").resize((diameter, diameter), Image.Resampling.BICUBIC)
    return ImageOps.colorize(gradient, black=center, white=edge, mid=middle).convert("RGBA")


def rounded_mask(box: tuple[int, int, int, int], radius: int) -> Image.Image:
    mask = Image.new("L", (SIZE, SIZE), 0)
    ImageDraw.Draw(mask).rounded_rectangle(box, radius=radius, fill=255)
    return mask


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--assets",
        type=Path,
        default=Path(__file__).resolve().parent / "assets",
        help="directory for X1ECamera.icns and x1e-camera-icon.png",
    )
    args = parser.parse_args()
    args.assets.mkdir(parents=True, exist_ok=True)

    icon = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))

    shadow = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).rounded_rectangle(
        (184, 204, 1864, 1884), radius=376, fill=(0, 0, 0, 105)
    )
    icon.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(26)))

    tile_mask = rounded_mask((184, 184, 1864, 1864), 376)
    tile = vertical_gradient("#2b4668", "#09121f")
    sheen = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    ImageDraw.Draw(sheen).polygon(
        [(184, 184), (1864, 184), (1864, 780), (184, 1080)],
        fill=(255, 255, 255, 20),
    )
    tile.alpha_composite(sheen)
    tile.putalpha(tile_mask)
    icon.alpha_composite(tile)

    outline = ImageDraw.Draw(icon)
    outline.rounded_rectangle(
        (198, 198, 1850, 1850), radius=362, outline=(225, 242, 255, 42), width=7
    )

    body_mask = rounded_mask((452, 716, 1596, 1476), 172)
    body = vertical_gradient("#ffffff", "#98aec5")
    body.putalpha(body_mask)
    icon.alpha_composite(body)

    housing_mask = rounded_mask((724, 548, 1054, 788), 80)
    housing = vertical_gradient("#ffffff", "#a9bccf")
    housing.putalpha(housing_mask)
    icon.alpha_composite(housing)

    detail = ImageDraw.Draw(icon)
    detail.rounded_rectangle(
        (484, 748, 1564, 1444), radius=140, outline=(77, 99, 124, 112), width=9
    )
    detail.rounded_rectangle(
        (520, 784, 1528, 1408), radius=106, fill=(242, 248, 255, 46)
    )
    detail.rounded_rectangle((1334, 812, 1484, 872), radius=30, fill=(39, 57, 79, 255))
    detail.ellipse((1354, 828, 1378, 852), fill=(98, 221, 255, 255))
    detail.ellipse((1404, 822, 1436, 854), fill=(255, 243, 196, 255))
    detail.ellipse(
        (1398, 816, 1442, 860), outline=(255, 255, 255, 105), width=6
    )

    cx, cy = SIZE // 2, 1094
    for radius, color in (
        (254, (34, 54, 79, 255)),
        (232, (70, 94, 121, 255)),
        (202, (24, 40, 65, 255)),
    ):
        detail.ellipse((cx - radius, cy - radius, cx + radius, cy + radius), fill=color)

    lens_d = 372
    lens_xy = (cx - lens_d // 2, cy - lens_d // 2)
    lens_mask = Image.new("L", (lens_d, lens_d), 0)
    ImageDraw.Draw(lens_mask).ellipse((0, 0, lens_d - 1, lens_d - 1), fill=255)
    lens = radial_gradient("#35456d", "#0d1932", "#02050b", lens_d)
    lens.putalpha(lens_mask)
    icon.alpha_composite(lens, dest=lens_xy)

    glass_d = 272
    glass = radial_gradient("#d8fbff", "#4aa5ff", "#153d83", glass_d)
    glass.putalpha(glass.getchannel("A").point(lambda a: int(a * 0.30)))
    glass_mask = Image.new("L", (glass_d, glass_d), 0)
    ImageDraw.Draw(glass_mask).ellipse((0, 0, glass_d - 1, glass_d - 1), fill=255)
    glass.putalpha(glass_mask.point(lambda v: int(v * 0.34)))
    icon.alpha_composite(glass, dest=(cx - glass_d // 2, cy - glass_d // 2))

    glint = Image.new("RGBA", (172, 92), (0, 0, 0, 0))
    ImageDraw.Draw(glint).ellipse((0, 0, 171, 91), fill=(255, 255, 255, 176))
    glint = glint.rotate(-28, resample=Image.Resampling.BICUBIC, expand=True)
    icon.alpha_composite(glint, dest=(cx - 132, cy - 144))

    accent = ImageDraw.Draw(icon)
    accent.ellipse((cx + 82, cy + 58, cx + 116, cy + 92), fill=(84, 211, 255, 210))
    accent.arc(
        (612, 1350, 1436, 1438),
        start=18,
        end=162,
        fill=(255, 255, 255, 60),
        width=12,
    )

    final = icon.resize((1024, 1024), Image.Resampling.LANCZOS)
    final.save(args.assets / "x1e-camera-icon.png", format="PNG", optimize=True)

    chunk_types = (
        ("icp4", 16),
        ("icp5", 32),
        ("icp6", 64),
        ("ic07", 128),
        ("ic08", 256),
        ("ic09", 512),
        ("ic10", 1024),
        ("ic11", 32),
        ("ic12", 64),
        ("ic13", 256),
        ("ic14", 512),
    )
    chunks = []
    for kind, size in chunk_types:
        image = final if size == 1024 else final.resize((size, size), Image.Resampling.LANCZOS)
        stream = io.BytesIO()
        image.save(stream, format="PNG", optimize=True)
        payload = stream.getvalue()
        chunks.append(kind.encode("ascii") + struct.pack(">I", len(payload) + 8) + payload)
    icns = b"icns" + struct.pack(">I", 8 + sum(len(chunk) for chunk in chunks)) + b"".join(chunks)
    (args.assets / "X1ECamera.icns").write_bytes(icns)

    print(f"wrote {args.assets / 'x1e-camera-icon.png'}")
    print(f"wrote {args.assets / 'X1ECamera.icns'}")


if __name__ == "__main__":
    main()
