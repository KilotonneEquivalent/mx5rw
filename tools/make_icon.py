#!/usr/bin/env python3
"""Draw the mx5rw icon and write assets/mx5rw.ico.

The mark: a graphite rounded square holding a flash chip, a red arrow flowing
INTO it (write) and a white arrow flowing OUT of it (read). Regenerate with:

    python tools/make_icon.py
"""

from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw

GRAPHITE = (46, 48, 51, 255)
EDGE = (108, 112, 118, 255)
CHIP = (206, 208, 212, 255)
PIN = (150, 153, 158, 255)
RED = (196, 30, 34, 255)  # soul red
WHITE = (242, 243, 244, 255)


def draw_base(size: int) -> Image.Image:
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    s = size / 256.0

    def px(v: float) -> float:
        return v * s

    # tile
    d.rounded_rectangle([px(8), px(8), px(248), px(248)], radius=px(44), fill=GRAPHITE, outline=EDGE, width=max(1, int(px(6))))

    # the chip: a wide flat pack low in the tile, pins down
    chip_l, chip_r, chip_t, chip_b = px(56), px(200), px(150), px(204)
    for i in range(6):
        x = chip_l + (chip_r - chip_l) * (i + 0.5) / 6
        d.rectangle([x - px(6), chip_b, x + px(6), chip_b + px(22)], fill=PIN)
    d.rounded_rectangle([chip_l, chip_t, chip_r, chip_b], radius=px(10), fill=CHIP)
    d.rectangle([px(120), chip_t + px(14), px(136), chip_b - px(14)], fill=GRAPHITE)

    def arrow(cx: float, tip_y: float, tail_y: float, colour) -> None:
        """A fat vertical arrow from tail_y to tip_y (direction implied)."""
        w_shaft, w_head = px(22), px(46)
        head = px(34) if tip_y < tail_y else -px(34)
        d.polygon(
            [
                (cx - w_shaft, tail_y),
                (cx - w_shaft, tip_y + head),
                (cx - w_head, tip_y + head),
                (cx, tip_y),
                (cx + w_head, tip_y + head),
                (cx + w_shaft, tip_y + head),
                (cx + w_shaft, tail_y),
            ],
            fill=colour,
        )

    # write: red, down into the chip; read: white, up and out of it
    arrow(px(96), px(138), px(40), RED)
    arrow(px(160), px(46), px(144), WHITE)
    return img


def draw_small(size: int) -> Image.Image:
    """16 and 32 px: the chip detail turns to mush, so keep only the two arrows.

    A 16 px icon has ~250 pixels to say "read and write" with; pins and a chip
    body spend them on texture nobody can resolve.
    """
    img = Image.new("RGBA", (size * 8, size * 8), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    s = size * 8 / 256.0

    def px(v: float) -> float:
        return v * s

    d.rounded_rectangle([px(4), px(4), px(252), px(252)], radius=px(40), fill=GRAPHITE)

    def arrow(cx: float, tip_y: float, tail_y: float, colour) -> None:
        w_shaft, w_head = px(26), px(62)
        head = px(56) if tip_y < tail_y else -px(56)
        d.polygon(
            [
                (cx - w_shaft, tail_y),
                (cx - w_shaft, tip_y + head),
                (cx - w_head, tip_y + head),
                (cx, tip_y),
                (cx + w_head, tip_y + head),
                (cx + w_shaft, tip_y + head),
                (cx + w_shaft, tail_y),
            ],
            fill=colour,
        )

    arrow(px(80), px(212), px(44), RED)  # write: down
    arrow(px(176), px(44), px(212), WHITE)  # read: up
    return img.resize((size, size), Image.LANCZOS)


def main() -> int:
    out = Path(__file__).resolve().parent.parent / "assets" / "mx5rw.ico"
    large = draw_base(1024)
    frames = [
        large.resize((256, 256), Image.LANCZOS),
        large.resize((64, 64), Image.LANCZOS),
        large.resize((48, 48), Image.LANCZOS),
        draw_small(32),
        draw_small(16),
    ]
    frames[0].save(out, sizes=[(256, 256), (64, 64), (48, 48), (32, 32), (16, 16)], append_images=frames[1:])
    print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
