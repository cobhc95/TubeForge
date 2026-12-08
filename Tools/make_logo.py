"""Draw the TubeForge logo (a glowing valve) as PNG and ICO files.

    python Tools/make_logo.py

Writes Resources/logo/: tubeforge-<size>.png, tubeforge.ico, gate.ico and gate-256.png.
The vector original is Resources/logo/tubeforge.svg (the plugin header draws that one);
this script repeats its shapes with Pillow so no SVG renderer is needed.
Small sizes (32 px and below) use a simpler drawing: the glass, the base and the glow.
"""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter

OUT = Path(__file__).resolve().parent.parent / "Resources" / "logo"

GLASS, GLASS_EDGE = (26, 30, 38), (203, 213, 225)
BASE, PINS = (44, 51, 66), (148, 163, 184)


def draw(size, glow, glow_hot, simple):
    ss = 8                       # supersampling
    W = size * ss
    k = W / 64.0
    img = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    def P(v):
        return v * k

    sw = 2.5 if not simple else (4.0 if size <= 16 else 3.2)

    def envelope(grow, colour):
        # glass: a round-topped tube, x 19..45, dome centre (32, 25) radius 13, down to y 50
        r = 13 + grow
        d.pieslice([P(32 - r), P(25 - r), P(32 + r), P(25 + r)], 180, 360, fill=colour)
        d.rectangle([P(19 - grow), P(25), P(45 + grow), P(50 + grow)], fill=colour)

    envelope(sw / 2, GLASS_EDGE)
    envelope(-sw / 2, GLASS)

    # the glow behind the filament
    halo = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    hd = ImageDraw.Draw(halo)
    hr = 9 if not simple else 10
    hd.ellipse([P(32 - hr), P(35 - hr), P(32 + hr), P(35 + hr)], fill=glow + (150,))
    halo = halo.filter(ImageFilter.GaussianBlur(P(4)))
    img = Image.alpha_composite(img, halo)
    d = ImageDraw.Draw(img)

    if not simple:
        # plate
        d.rounded_rectangle([P(25), P(22), P(39), P(44)], radius=P(2), outline=glow, width=round(P(2.5)))
    cr = 4.5 if not simple else 6
    d.ellipse([P(32 - cr), P(35 - cr), P(32 + cr), P(35 + cr)], fill=glow)
    hr2 = 2 if not simple else 2.8
    d.ellipse([P(32 - hr2), P(35 - hr2), P(32 + hr2), P(35 + hr2)], fill=glow_hot)

    # base and pins
    d.rounded_rectangle([P(15), P(50), P(49), P(57)], radius=P(2), fill=BASE)
    if not simple:
        for x in (24, 32, 40):
            w = P(2.5)
            d.rounded_rectangle([P(x) - w / 2, P(57) - w / 2, P(x) + w / 2, P(62) + w / 2], radius=w / 2, fill=PINS)
    else:
        for x in (24, 40):
            w = P(4)
            d.rectangle([P(x) - w / 2, P(57), P(x) + w / 2, P(62)], fill=PINS)

    return img.resize((size, size), Image.LANCZOS)


def make(name, glow, hot, sizes_png):
    imgs = {s: draw(s, glow, hot, simple=s <= 32) for s in (16, 20, 24, 32, 48, 64, 128, 256, 512)}
    for s in sizes_png:
        imgs[s].save(OUT / f"{name}-{s}.png")
    big = imgs[256]
    big.save(OUT / f"{name}.ico", sizes=[(s, s) for s in (16, 20, 24, 32, 48, 64, 128, 256)],
             append_images=[imgs[s] for s in (16, 20, 24, 32, 48, 64, 128)])


if __name__ == "__main__":
    OUT.mkdir(parents=True, exist_ok=True)
    make("tubeforge", (249, 115, 22), (253, 186, 116), (16, 32, 48, 64, 128, 256, 512))
    make("gate", (56, 189, 248), (186, 230, 253), (256,))
    print("written to", OUT)
