"""Draws the pictures of the README: python3 docs/draw.py. Each one has a day and a night version.

Everything is plain SVG, so it stays sharp and small, and moves without a video. All movement shares one clock of 14 seconds,
which is why `python3 docs/draw.py 6.5 FOLDER` can write the pictures as they look after 6.5 seconds.
"""
import math
import random
import sys
from pathlib import Path

LOOP = 14
MONO = "ui-monospace, SFMono-Regular, Menlo, Consolas, 'Liberation Mono', monospace"
SANS = "-apple-system, BlinkMacSystemFont, 'Segoe UI', Helvetica, Arial, sans-serif"

DAY = dict(sand="#f6e3bb", sand2="#eccf98", ripple="#d9b374", speck="#a97c42", wet="#cfa468", wet2="#b0844c", ink="#5b3c17", groove="#c99c5c", groove2="#a87a3e",
           rim="#fff5da", shadow="#6b4a1f", shade=.30, sea=("#b4ede4", "#74d8cf", "#31b2b4", "#178695", "#0c5f75"), foam="#ffffff", line="#ffffff", white="#fffaf0",
           card="#fffdf7", cardink="#2c2417", cardsoft="#7b6a50", weed=("#6f7434", "#4f5a2a", "#8a5a34"), shell=("#f7d9c9", "#eeb7a0", "#fff1df"), crab="#e2563c", glow=0)
NIGHT = dict(sand="#33465c", sand2="#25374c", ripple="#4b6079", speck="#7f95ad", wet="#1c2d41", wet2="#142334", ink="#dcebf2", groove="#63e3ee", groove2="#101c2a",
             rim="#51687f", shadow="#050c15", shade=.55, sea=("#1b5f78", "#124a63", "#0c354c", "#082539", "#051827"), foam="#7ff6ff", line="#54dff0", white="#dfe7ee",
             card="#0e1c2b", cardink="#eaf4f8", cardsoft="#8fa8ba", weed=("#4b5b4a", "#34463f", "#5a4a4a"), shell=("#a9b7c6", "#8796a8", "#cfd9e2"), crab="#c4553f", glow=1)
CORAL, TEAL, GOLD, BLUE, PLUM = "#e0694a", "#1f8a86", "#efb02e", "#3b7dd8", "#8d5bb5"


def n(value):
    return f"{value:.1f}".removesuffix(".0")


def tag(name, inside="", **attributes):
    text = "".join(f' {key.rstrip("_").replace("_", "-")}="{n(value) if isinstance(value, float) else value}"' for key, value in attributes.items() if value is not None)
    return f"<{name}{text}>{inside}</{name}>" if inside else f"<{name}{text}/>"


def group(*parts, **attributes):
    return tag("g", "".join(parts), **attributes)


def smooth(points):
    """A soft curve through points that lie next to each other from left to right."""
    out = f"M{n(points[0][0])} {n(points[0][1])}"
    for (x0, y0), (x1, y1) in zip(points, points[1:]):
        m = (x0 + x1) / 2
        out += f"C{n(m)} {n(y0)} {n(m)} {n(y1)} {n(x1)} {n(y1)}"
    return out


# The title, as somebody would write it with a finger: centre lines on a height of 100 for small letters.
LETTERS = {
    "S": (90, "M84-121C74-141 60-150 44-150C18-150 4-132 4-113C4-88 24-81 46-75C70-69 90-60 90-37C90-14 70 0 46 0C24 0 8-10 0-28"),
    "t": (54, "M24-138V-32C24-8 36 0 54-1M0-98H52"),
    "r": (46, "M4-98V0M4-56C6-84 22-98 46-97"),
    "a": (92, "M92-49C92-78 72-98 46-98C20-98 0-78 0-49C0-20 20 0 46 0C72 0 92-20 92-49M92-98V0"),
    "n": (86, "M4-98V0M4-52C4-82 22-98 46-98C72-98 86-82 86-54V0"),
    "d": (92, "M92-49C92-78 72-98 46-98C20-98 0-78 0-49C0-20 20 0 46 0C72 0 92-20 92-49M92-154V0"),
    "l": (8, "M4-154V0"),
    "i": (8, "M4-98V0M4-137v.1"),
    "e": (90, "M3-51H90C90-80 70-98 46-98C20-98 0-78 0-49C0-18 20 0 48 0C66 0 80-8 88-23"),
}


def carved(word, x, y, scale, c):
    """Letters pressed into the sand: a dark edge on the side of the sun, a light one opposite."""
    rnd, at, shapes = random.Random(4), 0, []
    for i, letter in enumerate(word):
        width, path = LETTERS[letter]
        shapes.append(f'<path d="{path}" pathLength="1" transform="translate({n(at)} {n(rnd.uniform(-3, 3))}) rotate({n(rnd.uniform(-1.6, 1.6))})" style="--n:{i}"/>')
        at += width + 38
    letters = "".join(shapes)
    layers = [(4, 5, 26, c["rim"], .95), (-2, -3, 24, c["groove2"], .9), (0, 0, 22, c["groove2"], 1), (2, 3, 16.5, c["groove"], 1)]
    return tag("defs", group(letters, id="word", class_="write")) + group(
        *[tag("use", href="#word", transform=f"translate({dx} {dy})", stroke=colour, stroke_width=width, opacity=o) for dx, dy, width, colour, o in layers],
        transform=f"translate({x} {y}) scale({scale})", fill="none", stroke_linecap="round", stroke_linejoin="round"), at * scale


def umbrella(x, y, r, colour, c, turn=0, class_=None, other=None):
    """From above, eight panels. The shadow falls to the lower right, as from a late morning sun."""
    other = other or c["white"]
    point = lambda angle, radius: (radius * math.cos(angle), radius * math.sin(angle))
    panels, edge = [], ""
    for i in range(8):
        a, b = math.radians(turn + i * 45), math.radians(turn + i * 45 + 45)
        (x0, y0), (x1, y1), (mx, my) = point(a, r), point(b, r), point((a + b) / 2, r * .985)
        path = f"L{n(x0)} {n(y0)}Q{n(mx)} {n(my)} {n(x1)} {n(y1)}"
        edge += (f"M{n(x0)} {n(y0)}" if not edge else "") + f"Q{n(mx)} {n(my)} {n(x1)} {n(y1)}"
        light = math.cos((a + b) / 2) * -.6 + math.sin((a + b) / 2) * -.8
        panels.append(tag("path", d=f"M0 0{path}Z", fill=other if i % 2 else colour))
        panels.append(tag("path", d=f"M0 0{path}Z", fill="#fff" if light > 0 else "#1b1020", opacity=round(abs(light) * (.16 if light > 0 else .24), 2)))
    glow = tag("circle", r=r * 2.1, fill="url(#lamp)") if c["glow"] else ""
    shade = tag("path", d=edge + "Z", fill=c["shadow"], opacity=c["shade"], transform=f"translate({n(r * .36)} {n(r * .46)})")
    top = group(*panels, tag("circle", r=r * .075, fill=c["white"]), tag("circle", r=r * .04, fill=colour))
    inside = glow + shade + top
    return group(group(inside, class_=class_) if class_ else inside, transform=f"translate({x} {y})")


def towel(x, y, turn, colour, c, folder=BLUE, w=74, h=138):
    stripes = "".join(tag("rect", x=-w / 2, y=n(-h / 2 + t), width=w, height=9, fill=colour) for t in (12, 28, h - 37, h - 21))
    paper = tag("path", d="M-27-17q0-5 5-5h13l6 6h25q5 0 5 5v27q0 5-5 5h-44q-5 0-5-5z", fill=folder) + tag("path", d="M-27-6h54v22q0 5-5 5h-44q-5 0-5-5z", fill="#fff", opacity=.22)
    return group(tag("rect", x=-w / 2 + 5, y=-h / 2 + 7, width=w, height=h, rx=5, fill=c["shadow"], opacity=c["shade"] * .8),
                 tag("rect", x=-w / 2, y=-h / 2, width=w, height=h, rx=5, fill=c["white"]), stripes, group(paper, transform="translate(0 6)"), transform=f"translate({x} {y}) rotate({turn})")


def label(x, y, name, note, c, dot, class_=None):
    """A name tag, centred on x."""
    width = max(len(name) * 11.1 + 26, len(note) * 8.7) + 30
    inside = tag("rect", x=-width / 2 + 3, y=5, width=width, height=56, rx=13, fill=c["shadow"], opacity=c["shade"] * .7) + tag("rect", x=-width / 2, y=0, width=width, height=56, rx=13, fill=c["card"])
    inside += tag("circle", cx=-width / 2 + 21, cy=20, r=5.5, fill=dot)
    inside += tag("text", name, x=-width / 2 + 34, y=26, font_size=18.5, font_weight=700, fill=c["cardink"], textLength=n(len(name) * 11.1), lengthAdjust="spacingAndGlyphs")
    inside += tag("text", note, x=-width / 2 + 15, y=46, font_size=14.5, fill=c["cardsoft"], textLength=n(len(note) * 8.7), lengthAdjust="spacingAndGlyphs")
    return group(group(inside, class_=class_) if class_ else inside, transform=f"translate({n(x)} {n(y)})", font_family=MONO)


def steps(points, c, class_=None, size=1.0):
    """Footprints along a line of points, left and right in turn."""
    out, walked, side = [], 0, 1
    for (x0, y0), (x1, y1) in zip(points, points[1:]):
        length, angle = math.dist((x0, y0), (x1, y1)), math.atan2(y1 - y0, x1 - x0)
        while walked < length:
            x, y = x0 + (x1 - x0) * walked / length - math.sin(angle) * 8 * side * size, y0 + (y1 - y0) * walked / length + math.cos(angle) * 8 * side * size
            foot = "M-10 0C-10-5-4-5 1-4C6-6 11-4 11 0C11 4 6 5 1 3C-4 4-10 4-10 0Z"
            out.append(group(tag("path", d=foot, fill=c["rim"], opacity=.8, transform="translate(1.6 2)"), tag("path", d=foot, fill=c["groove2"], opacity=.75),
                             transform=f"translate({n(x)} {n(y)}) rotate({n(math.degrees(angle))}) scale({size})", class_=class_, style=f"--n:{len(out)}" if class_ else None))
            walked, side = walked + 27 * size, -side
        walked -= length
    return "".join(out)


def wave(seed, y, slope, swing, width=1280, step=40):
    rnd = random.Random(seed)
    phases = [(rnd.uniform(0, 6.3), rnd.uniform(.7, 1.3)) for _ in range(3)]
    return [(x, y + slope * x / width + swing * (math.sin(x / 210 * phases[0][1] + phases[0][0]) + .5 * math.sin(x / 90 * phases[1][1] + phases[1][0]) + .22 * math.sin(x / 41 * phases[2][1] + phases[2][0])))
            for x in range(-160, width + 161, step)]


def foam(line, rnd, c, size, gaps=0.0):
    """The white edge of a wave: thick here and thin there, with holes. `gaps` lets it tear where it is thin."""
    waves = [(rnd.uniform(0, 6.3), rnd.uniform(.8, 1.2)) for _ in range(6)]
    noise = lambda x, k, length: math.sin(x / length * waves[k][1] + waves[k][0])
    top, low, holes = [], [], ""
    for (x0, y0), (x1, y1) in zip(line, line[1:]):
        for k in range(3):
            t = k / 3
            x, y = x0 + (x1 - x0) * t, y0 + (y1 - y0) * (3 * t * t - 2 * t * t * t)
            thick = size * max(.12, 1 + .75 * noise(x, 0, 61) + .55 * noise(x, 1, 27) + .35 * noise(x, 2, 14) - gaps)
            top.append((x, y - size * .35 * noise(x, 3, 19) - thick * .3)), low.append((x, y + thick))
            for _ in range(2 if thick > size else 0):
                r = rnd.uniform(.12, .3) * thick
                holes += bubble(x + rnd.uniform(-9, 9), y + rnd.uniform(.05, .62) * thick, r, r * .7)
    back = smooth(low[::-1]).replace("M", "L", 1)
    lace = "".join(bubble(x + rnd.uniform(-20, 20), y + size * rnd.uniform(1.6, 5.5), r, r * rnd.uniform(.5, .8)) for x, y in low for r in [size * rnd.choice((.2, .3, .3, .5, .9))] if rnd.random() < .62 - gaps * .4)
    return tag("path", d=lace, fill="none", stroke=c["foam"], stroke_width=n(max(1.2, size * .17)), opacity=.55) + tag("path", d=smooth(top) + back + "Z" + holes, fill=c["foam"], fill_rule="evenodd")


def bubble(x, y, a, b):
    return f"M{n(x - a)} {n(y)}a{n(a)} {n(b)} 0 1 0 {n(2 * a)} 0a{n(a)} {n(b)} 0 1 0 {n(-2 * a)} 0"


def sea(c, shore, height, width=1280, size=12, seed=1, reach=1.0):
    """Five layers of water, each with a rhythm of its own. The first one runs up to the strandline and no further."""
    rnd, out, top, slope = random.Random(seed), [], shore[4][1], (shore[-5][1] - shore[4][1])
    glow = lambda line, w: tag("path", d=smooth(line), fill="none", stroke=c["line"], stroke_width=w, opacity=.16) if c["glow"] else ""
    for i, (colour, down, swing, opacity) in enumerate(zip(c["sea"], (0, 46, 92, 142, 196), (17, 21, 19, 15, 11), (.82, .88, .93, .95, 1))):
        down, swing = down * reach, swing * reach
        line = wave(seed * 10 + i, top + down, slope * (1 - i * .15), swing, width) if i else [(x, y + 24 * reach + 5 * math.sin(x / 47)) for x, y in shore]
        body = tag("path", d=smooth(line) + f"V{height + 420}H-160Z", fill=colour, opacity=opacity)
        edge = glow(line, 34 * reach) + glow(line, 18 * reach) + foam(line, rnd, c, size) if i == 0 else foam(line, rnd, c, size * (.75, .5)[i - 1], (.45, .8)[i - 1]) if i < 3 else tag("path", d=smooth(line), fill="none", stroke=c["foam"], stroke_width=2, opacity=.35)
        out.append(group(body, edge, class_=f"w{i}"))
    return "".join(out)


def wrack(line, c, seed, amount=1.0):
    """What the last high tide left: weed, shells and pebbles along a line."""
    rnd, out = random.Random(seed), []
    for (x0, y0), (x1, y1) in zip(line, line[1:]):
        for _ in range(round(rnd.choice((2, 4, 5, 7)) * amount)):
            t = rnd.random()
            x, y, turn, kind = x0 + (x1 - x0) * t, y0 + (y1 - y0) * t + rnd.gauss(0, 5), rnd.uniform(0, 360), rnd.random()
            if kind < .66:
                a, b = rnd.uniform(7, 19), rnd.uniform(-9, 9)
                shape = tag("path", d=f"M{n(-a)} 0q{n(a / 2)} {n(b)} {n(a)} 0t{n(a)} {n(b / 3)}", fill="none", stroke=rnd.choice(c["weed"]), stroke_width=n(rnd.uniform(1.6, 4)), stroke_linecap="round")
            elif kind < .84:
                shape = tag("ellipse", rx=n(rnd.uniform(2, 5)), ry=n(rnd.uniform(1.6, 3.4)), fill=rnd.choice(("#8b8174", "#b7aa97", "#6f6a66") if not c["glow"] else ("#5c6c7c", "#74879a", "#44525f")))
            else:
                shape = shell(c, rnd.choice(c["shell"]), rnd.uniform(.42, .72))
            out.append(group(shape, transform=f"translate({n(x)} {n(y)}) rotate({n(turn)})"))
    return "".join(out)


def shell(c, colour, scale=1.0):
    ribs = "".join(f"M0 9L{n(15 * math.sin(math.radians(a)))} {n(-13 * math.cos(math.radians(a)) + 1)}" for a in (-56, -28, 0, 28, 56))
    return group(tag("path", d="M-4 10C-18 4-18-13 0-14C18-13 18 4 4 10Z", fill=c["shadow"], opacity=c["shade"], transform="translate(2.5 3.5)"),
                 tag("path", d="M-4 10C-18 4-18-13 0-14C18-13 18 4 4 10Z", fill=colour), tag("path", d=ribs, stroke=c["shadow"], stroke_width=1.3, opacity=.35, fill="none"), transform=f"scale({n(scale) if scale == 1 else round(scale, 2)})")


def crab(c):
    legs = "".join(f"M{s * 13} {y}q{s * 10} {-5 + y / 2} {s * 15} {5 + y / 2}" for s in (-1, 1) for y in (-3, 3, 8))
    claws = "".join(tag("path", d=f"M{s * 12}-7q{s * 9}-3 {s * 9}-12q{s * -1}-7 {s * -6}-6q{s * 3} 4 {s * -1} 7q{s * 5} 3 {s * -5} 8z", fill=c["crab"]) for s in (-1, 1))
    return group(tag("ellipse", cx=5, cy=9, rx=19, ry=12, fill=c["shadow"], opacity=c["shade"]), tag("path", d=legs, fill="none", stroke=c["crab"], stroke_width=3, stroke_linecap="round", class_="legs"), claws,
                 tag("ellipse", rx=16.0, ry=11.5, fill=c["crab"]), tag("ellipse", cx=-4, cy=-4, rx=8, ry=4, fill="#fff", opacity=.2),
                 *[tag("circle", cx=s * 5, cy=-12, r=3, fill="#fff") + tag("circle", cx=s * 5, cy=-12.5, r=1.5, fill="#111") for s in (-1, 1)])


def sand(c, width, height, seed, top=0, ripples=9):
    rnd = random.Random(seed)
    out = tag("rect", width=width, height=height, fill="url(#sand)")
    for i in range(ripples):
        line = wave(seed + i, top + i * height / ripples * .8, rnd.uniform(-30, 30), 9, width, 80)
        out += tag("path", d=smooth(line), fill="none", stroke=c["ripple"], stroke_width=n(rnd.uniform(2, 9)), opacity=round(rnd.uniform(.10, .24), 2))
    dots = "".join(f"M{rnd.randrange(width)} {rnd.randrange(height)}h.1" for _ in range(width * height // 1900))
    return out + tag("path", d=dots, stroke=c["speck"], stroke_width=2.2, stroke_linecap="round", opacity=.38) + tag("path", d="".join(f"M{rnd.randrange(width)} {rnd.randrange(height)}h.1" for _ in range(width * height // 3800)), stroke=c["rim"], stroke_width=2.6, stroke_linecap="round", opacity=.6)


MOVES = f"""
.w0{{animation:w0 {LOOP}s var(--t,0s) infinite}} .w1{{animation:w1 {LOOP}s var(--t,0s) infinite}} .w2{{animation:w2 {LOOP}s var(--t,0s) infinite}}
.w3{{animation:w3 {LOOP}s var(--t,0s) ease-in-out infinite}} .w4{{animation:w3 {LOOP}s var(--t,0s) ease-in-out infinite reverse}}
@keyframes w0{{0%{{transform:translate(0,74px);animation-timing-function:cubic-bezier(.16,.7,.3,1)}} 17%{{transform:translate(-14px,24px);animation-timing-function:cubic-bezier(.5,0,.6,1)}}
 42%{{transform:translate(6px,82px);animation-timing-function:cubic-bezier(.14,.75,.25,1)}} 64%{{transform:translate(-22px,0);animation-timing-function:cubic-bezier(.5,0,.6,1)}} 100%{{transform:translate(0,74px)}}}}
@keyframes w1{{0%{{transform:translate(0,40px);animation-timing-function:cubic-bezier(.2,.6,.3,1)}} 14%{{transform:translate(18px,10px);animation-timing-function:ease-in-out}} 38%{{transform:translate(-8px,46px);animation-timing-function:cubic-bezier(.2,.6,.3,1)}}
 60%{{transform:translate(24px,-8px);animation-timing-function:ease-in-out}} 100%{{transform:translate(0,40px)}}}}
@keyframes w2{{0%,100%{{transform:translate(0,18px)}} 30%{{transform:translate(-26px,-4px)}} 52%{{transform:translate(-8px,16px)}} 74%{{transform:translate(16px,-12px)}}}}
@keyframes w3{{0%,100%{{transform:translate(-30px,6px)}} 50%{{transform:translate(34px,-8px)}}}}
"""
SHARED = f"""
.step{{animation:step {LOOP}s calc(var(--t,0s) + var(--n)*.22s) infinite}} @keyframes step{{0%,8%{{opacity:0}} 9%,84%{{opacity:1}} 90%,100%{{opacity:0}}}}
.open{{animation:open {LOOP}s var(--t,0s) infinite}} @keyframes open{{0%,24%{{transform:scale(0) rotate(-120deg);animation-timing-function:cubic-bezier(.2,1.5,.4,1)}} 31%,91%{{transform:none;animation-timing-function:ease-in}} 95%,100%{{transform:scale(0) rotate(80deg)}}}}
.name{{animation:name {LOOP}s var(--t,0s) infinite}} @keyframes name{{0%,30%{{opacity:0;transform:translateY(8px)}} 34%,90%{{opacity:1;transform:none}} 93%,100%{{opacity:0}}}}
.stop{{animation:stop {LOOP}s var(--t,0s) infinite}} @keyframes stop{{0%,58%{{opacity:0;transform:scale(.7);animation-timing-function:cubic-bezier(.2,1.6,.4,1)}} 62%,84%{{opacity:1;transform:none}} 87%,100%{{opacity:0;transform:none}}}}
"""
STILL = "@media (prefers-reduced-motion:reduce){*{animation-play-state:paused!important;animation-delay:-9s!important}}"


def svg(width, height, title, c, moves, *parts):
    gradients = tag("linearGradient", tag("stop", offset=0, stop_color=c["sand"]) + tag("stop", offset=1, stop_color=c["sand2"]), id="sand", x1=0, y1=0, x2=.35, y2=1)
    gradients += tag("linearGradient", tag("stop", offset=0, stop_color=c["wet"], stop_opacity=0) + tag("stop", offset=.12, stop_color=c["wet"], stop_opacity=.85) + tag("stop", offset=1, stop_color=c["wet2"]), id="wet", x1=0, y1=0, x2=0, y2=1)
    gradients += tag("radialGradient", tag("stop", offset=0, stop_color="#ffd27a", stop_opacity=.62) + tag("stop", offset=.45, stop_color="#ffb84d", stop_opacity=.2) + tag("stop", offset=1, stop_color="#ffb84d", stop_opacity=0), id="lamp")
    clock = f"svg{{--t:-{AT}s}} *{{animation-play-state:paused!important}}" if AT is not None else STILL
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" role="img" font-family="{SANS}"><title>{title}</title><style>{MOVES}{SHARED}{moves}{clock}</style><defs>{gradients}'
            f'<clipPath id="frame"><rect width="{width}" height="{height}" rx="22"/></clipPath></defs>' + group(*parts, clip_path="url(#frame)") + "</svg>\n")


def hero(c):
    line = wave(77, 452, 88, 15)
    title, _ = carved("Strandline", 76, 214, .71, c)
    moves = f"""
.write path{{stroke-dasharray:1.02 1.02;animation:write .55s calc(.25s + var(--n)*.17s) ease-in-out backwards}} @keyframes write{{from{{stroke-dashoffset:1.03;opacity:0}} 5%{{opacity:1}} to{{stroke-dashoffset:0}}}}
.rm{{animation:rm {LOOP}s var(--t,0s) infinite}} @keyframes rm{{0%,38%{{opacity:0;transform:translate(0,84px);animation-timing-function:cubic-bezier(.14,.75,.25,1)}} 46%{{opacity:1}} 64%,86%{{opacity:1;transform:none;animation-timing-function:ease-in}} 94%,100%{{opacity:0;transform:translate(0,60px)}}}}
.crab{{animation:crab {LOOP}s var(--t,0s) infinite}} @keyframes crab{{0%,4%{{transform:translate(-90px,-14px)}} 20%{{transform:translate(120px,2px)}} 27%{{transform:translate(120px,2px)}} 42%{{transform:translate(330px,26px)}} 50%{{transform:translate(330px,26px)}} 74%,100%{{transform:translate(470px,230px)}}}}
.legs{{animation:legs .22s infinite alternate}} @keyframes legs{{from{{transform:scale(1,.86)}} to{{transform:scale(1.07,1.08)}}}}
"""
    if AT is not None:
        moves += ".write path{animation:none}"
    here = group(
        sand(c, 1280, 720, 5),
        tag("path", d=smooth([(x, y - 14 + 7 * math.sin(x / 70)) for x, y in line]) + "V740H-160Z", fill="url(#wet)"),
        steps([(1016, -20), (992, 40), (950, 96)], c), steps([(1300, 196), (1250, 226), (1190, 262)], c), steps([(516, 262), (560, 300), (640, 336)], c, "step"),
        title,
        tag("text", "Know which AI sits where,", x=80, y=280, font_size=34, font_weight=650, fill=c["ink"], letter_spacing=-.4),
        tag("text", "before the tide comes in.", x=80, y=323, font_size=34, font_weight=650, fill=c["ink"], letter_spacing=-.4),
        wrack(line, c, 8),
        group(group(crab(c), class_="crab"), transform="translate(0 452)"),
        sea(c, line, 720, seed=3),
        towel(886, 206, 24, CORAL, c), umbrella(950, 146, 86, CORAL, c, 12), label(934, 276, "claude-checkout", "~/Projects/shop", c, CORAL),
        towel(1100, 370, -30, TEAL, c), umbrella(1168, 312, 78, TEAL, c, 30), label(1150, 424, "codex-trailer", "~/Projects/film", c, TEAL),
        group(towel(640, 372, 62, GOLD, c), class_="name"), umbrella(700, 346, 66, GOLD, c, 5, "open"), label(706, 424, "hermes-library", "just sat down", c, GOLD, "name"),
        umbrella(1262, 34, 74, PLUM, c, 20),
        group(group(tag("text", "rm -rf ~/Projects/film/renders", font_size=24, font_weight=700, fill="#fff", stroke=c["sea"][3], stroke_width=5, stroke_linejoin="round", paint_order="stroke", textLength=432, lengthAdjust="spacingAndGlyphs"), class_="rm"),
              transform="translate(782 622)", font_family=MONO),
        group(group(stamp("In use. Ask before you delete it.", 318), class_="stop"), transform="translate(998 668)"),
    )
    return svg(1280, 720, "A beach from above. Each AI has an umbrella with its name on it. A wave with the words rm -rf rolls in and stops at the strandline: In use, ask before you delete it.", c, moves, here)


def stamp(text, width, colour="#d9482b"):
    return tag("rect", x=-width / 2 - 22, y=-20, width=width + 44, height=40, rx=20, fill=colour) + tag("text", text, x=-width / 2, y=7, font_size=20, font_weight=700, fill="#fff", textLength=width, lengthAdjust="spacingAndGlyphs")


def note(x, y, text, c, dot, class_=None):
    width = len(text) * 10.2 + 46
    inside = tag("rect", x=2.5, y=4, width=width, height=36, rx=18, fill=c["shadow"], opacity=c["shade"] * .7) + tag("rect", width=width, height=36, rx=18, fill=c["card"]) + tag("circle", cx=19, cy=18, r=5.5, fill=dot)
    inside += tag("text", text, x=33, y=24, font_size=17, font_weight=600, fill=c["cardink"], textLength=n(len(text) * 10.2), lengthAdjust="spacingAndGlyphs")
    return group(group(inside, class_=class_) if class_ else inside, transform=f"translate({n(x)} {n(y)})", font_family=MONO)


def castle(x, y, size, c, flag=None):
    """A sandcastle from above: a wall with a tower at each corner, and the keep in the middle."""
    base, wall, top = (c["wet"], c["sand2"], c["sand"]) if not c["glow"] else ("#1d2f43", "#3c526a", "#52708c")
    round_ = lambda cx, cy, r, colour: tag("circle", cx=cx, cy=cy, r=r, fill=colour)
    corners = [(a * 44, b * 44) for a in (-1, 1) for b in (-1, 1)]
    shade = tag("path", d="M-46-46H46V46H-46Z" + "".join(bubble(a, b, 21, 21) for a, b in corners), fill=c["shadow"], opacity=round(c["shade"] * .8, 2), transform="translate(13 17)")
    body = tag("circle", r=92, fill=base, opacity=.55) + shade + tag("rect", x=-52, y=-52, width=104, height=104, rx=8, fill=wall) + tag("rect", x=-36, y=-36, width=72, height=72, rx=6, fill=base)
    towers = "".join(round_(a + 5, b + 6, 21, c["shadow"]).replace("/>", f' opacity="{c["shade"] * .6:.2f}"/>') + round_(a, b, 21, wall) + round_(a - 1, b - 1, 14, top) + round_(a, b, 6, base) for a, b in corners + [(0, 0)])
    pole = tag("path", d="M0 0L30-40", stroke=c["shadow"], stroke_width=3, stroke_linecap="round") + tag("path", d="M30-40q14-10 26-2q-4 10-1 18q-12-6-26 2z", fill=flag) if flag else ""
    return group(body, towers, pole, transform=f"translate({x} {y}) scale({size})")


def paper(x, y, turn, c, class_=None):
    lines = tag("path", d="M-14-8H8M-14 0H14M-14 8H14M-14 16H4", stroke=c["cardsoft"], stroke_width=2.4, stroke_linecap="round", opacity=.7)
    inside = tag("path", d="M-22-28H10L22-16V28H-22Z", fill=c["shadow"], opacity=c["shade"], transform="translate(5 7)") + tag("path", d="M-22-28H10L22-16V28H-22Z", fill=c["white"]) + tag("path", d="M10-28V-16H22Z", fill="#c9c2b4") + lines.replace(c["cardsoft"], "#8b8171")
    return group(group(inside, class_=class_) if class_ else inside, transform=f"translate({x} {y}) rotate({turn})")


def ring(x, y, r, c):
    path = f"M{r} 0A{r} {r * .94:.1f} 0 1 1 {r * .97:.1f}-7"
    return group(*[tag("path", d=path, pathLength=1, class_="ring", stroke=colour, stroke_width=w, transform=f"translate({dx} {dy})") for dx, dy, colour, w in ((2, 3, c["rim"], 9), (0, 0, c["groove"] if c["glow"] else c["groove2"], 6.5))],
                 transform=f"translate({x} {y}) rotate(-60)", fill="none", stroke_linecap="round")


def scene(c, title, seed, moves, on_sand, on_top="", shore=262, slope=26, high=None):
    """One of the small pictures: the same beach, seen from closer."""
    line = wave(seed, shore, slope, 8, 620)
    water = group(sea(c, high or line, 340, 620, 9, seed, .5), class_="surf")
    return svg(620, 340, title, c, moves, sand(c, 620, 340, seed, ripples=5), tag("path", d=smooth([(x, y - 8) for x, y in line]) + "V360H-160Z", fill="url(#wet)"), wrack(line, c, seed + 1, .7), on_sand, water, on_top)


def sit(c):
    parts = steps([(-10, 40), (50, 60), (90, 96)], c) + steps([(330, -20), (316, 30), (312, 60)], c) + steps([(640, 30), (590, 60), (540, 90)], c, "step")
    parts += umbrella(112, 112, 62, CORAL, c, 12) + umbrella(312, 98, 62, TEAL, c, 32)
    parts += label(118, 186, "claude-shop", "new checkout", c, CORAL) + label(320, 172, "codex-film", "trailer, scene 2", c, TEAL)
    parts += umbrella(506, 118, 62, GOLD, c, 5, "open") + label(506, 192, "hermes-docs", "sorting papers", c, GOLD, "name")
    return scene(c, "Three umbrellas with name tags. The third one opens while you watch.", 21, "", parts, shore=284)


def check(c):
    moves = "".join(f".tag{i}{{animation:tag{i} {LOOP}s var(--t,0s) infinite}} @keyframes tag{i}{{0%,{at}%{{opacity:0;transform:translateX(-14px)}} {at + 4}%,92%{{opacity:1;transform:none}} 96%,100%{{opacity:0}}}}" for i, at in enumerate((10, 24, 38)))
    parts = steps([(-10, 210), (60, 190), (110, 170)], c) + castle(172, 134, 1.08, c, TEAL)
    top = note(300, 46, "ffmpeg has a file open", c, BLUE, "tag0") + note(300, 94, "codex-film sits here", c, TEAL, "tag1") + note(300, 142, "changed this hour", c, GOLD, "tag2")
    return scene(c, "A sandcastle with a flag. Three reasons not to touch it appear, then the answer: In use.", 34, moves, parts, top + group(group(stamp("In use. Ask first.", 172), class_="stop"), transform="translate(414 214)"), shore=276)


def changes(c):
    moves = f"""
.took{{animation:took {LOOP}s var(--t,0s) infinite}} @keyframes took{{0%,13%{{opacity:1;transform:none}} 19%,96%{{opacity:0;transform:translate(10px,70px) rotate(40deg)}} 97%{{opacity:0;transform:none}} 100%{{opacity:1;transform:none}}}}
.took2{{animation:took2 {LOOP}s var(--t,0s) infinite}} @keyframes took2{{0%,22%{{opacity:0;transform:translateY(8px)}} 26%,92%{{opacity:1;transform:none}} 96%,100%{{opacity:0}}}}
.brought{{animation:brought {LOOP}s var(--t,0s) infinite}} @keyframes brought{{0%,56%{{opacity:0;transform:translate(-10px,70px) rotate(-50deg);animation-timing-function:ease-out}} 65%,94%{{opacity:1;transform:none}} 98%,100%{{opacity:0;transform:none}}}}
.brought2{{animation:brought2 {LOOP}s var(--t,0s) infinite}} @keyframes brought2{{0%,69%{{opacity:0;transform:translateY(8px)}} 73%,92%{{opacity:1;transform:none}} 96%,100%{{opacity:0}}}}
.surf{{animation:surf {LOOP}s var(--t,0s) ease-in-out infinite}} @keyframes surf{{0%,8%{{transform:none}} 17%{{transform:translateY(-112px)}} 32%,48%{{transform:none}} 63%{{transform:translateY(-112px)}} 80%,100%{{transform:none}}}}"""
    print_ = tag("path", d="M-22-28H10L22-16V28H-22Z", fill=c["groove2"], opacity=.32, transform="translate(170 176) rotate(-14)")
    parts = print_ + paper(170, 176, -14, c, "took") + paper(446, 186, 18, c, "brought")
    return scene(c, "A wave takes a file away and leaves its print in the sand. The next wave brings a new one.", 47, moves, parts, note(52, 66, "-21 MB dump.sql", c, CORAL, "took2") + note(338, 80, "+61 MB scene.mov", c, TEAL, "brought2"), shore=262)


def big(c):
    parts = castle(140, 142, 1.25, c, CORAL) + castle(352, 158, .84, c) + castle(510, 172, .5, c)
    parts += note(66, 18, "film 109 MB", c, CORAL) + note(276, 42, "shop 48 MB", c, TEAL) + note(436, 98, "blog 9 MB", c, GOLD)
    return scene(c, "Three sandcastles, from large to small, with the size of each folder.", 58, "", parts, shore=288)


def copies(c):
    moves = f".ring{{stroke-dasharray:1.02 1.02;animation:ring {LOOP}s var(--t,0s) infinite}} @keyframes ring{{0%,14%{{stroke-dashoffset:1.03;opacity:0}} 15%{{opacity:1}} 27%,90%{{stroke-dashoffset:0;opacity:1}} 96%,100%{{stroke-dashoffset:0;opacity:0}}}}"
    put = lambda x, y, turn, size, colour: group(shell(c, colour, size), transform=f"translate({x} {y}) rotate({turn})")
    pale, rose, cream = c["shell"]
    same, twins = "#ef8a62", [(196, 142, -20), (424, 170, 24)]
    parts = "".join(put(*shape) for shape in ((66, 78, 40, 1.5, cream), (108, 196, -50, 1.2, rose), (300, 74, 160, 1.3, cream), (308, 204, 70, 1.6, pale), (520, 84, -30, 1.45, rose), (560, 206, 110, 1.25, cream), (54, 236, 10, .9, pale), (410, 60, 80, .8, pale)))
    parts += "".join(put(x, y, turn, 2.0, same) + ring(x, y, 54, c) for x, y, turn in twins)
    return scene(c, "Many shells on the sand. Two of them are exactly the same, and a circle is drawn around each.", 63, moves, parts, note(210, 20, "2 times, 90 kB", c, CORAL, "stop"), shore=290)


def quiet(c):
    moves = f"""
.walk{{animation:walk {LOOP}s calc(var(--t,0s) + var(--n)*.24s) infinite}} @keyframes walk{{0%,1%{{opacity:0}} 2%,34%{{opacity:1}} 36%,100%{{opacity:0}}}}
.surf{{animation:tide {LOOP}s var(--t,0s) ease-in-out infinite}} @keyframes tide{{0%,34%{{transform:none}} 52%,56%{{transform:translateY(-300px)}} 84%,100%{{transform:none}}}}"""
    return scene(c, "Footprints cross the beach. A wave comes, and nothing of them is left.", 71, moves, steps([(-10, 190), (120, 150), (260, 164), (420, 110), (640, 92)], c, "walk", 1.5), shore=280)


AT = float(sys.argv[1]) if len(sys.argv) > 1 else None
if __name__ == "__main__":
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else Path(__file__).parent
    for name, draw in {"hero": hero, "sit": sit, "check": check, "changes": changes, "big": big, "copies": copies, "quiet": quiet}.items():
        for end, colours in {"": DAY, "-night": NIGHT}.items():
            (out / f"{name}{end}.svg").write_text(draw(colours))
