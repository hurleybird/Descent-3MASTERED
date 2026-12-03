"""How the renderer lets light fall off as a surface turns from an emitter, against the rule worked out here.

    python facing_check.py <shadowlab.json> <run with the fall-off> <run without it> <power> <emitter size> [picture.png]

Both runs are the same lab case with one emitter and no shadow maps
(-capture-shadow-none), one of them with -no-angle-falloff. Every surface
carries the same texture in both, so one frame over the other is the fall-off
alone: 1-(1-cosine)^p, the cosine taken to the emitter from no nearer the
surface than the emitter's own size, and nothing at all on a face the emitter
stands behind. The power is the run's -light-facing and the size its
-capture-shadow-source; the angles come from the lab's triangles, not from
the renderer.

Whether the emitter stands behind a face is asked of the face's own plane.
The angle is asked of the direction the surface carries: on a rounded solid
built of flat faces that turns across each face, by the crease the run's log
names (FACING_CREASE overrides it; 0 is each face's own plane, as a run with
-no-light-smoothing takes it).
"""
import json, os, re, sys
import numpy as np
from PIL import Image
from bounce_reference import seen, numbers, shading


def main():
    scene = json.load(open(sys.argv[1])); with_, without = sys.argv[2], sys.argv[3]
    log = open(os.path.join(with_, "capture.log"), errors="replace").read().splitlines()
    line = [l for l in log if l.startswith("shadow lab view") and "projection=0" in l][-1]
    view = {key: numbers(line, key) for key in ("position", "right", "up", "forward", "scale", "offset")}
    box = [int(v) for v in numbers(line, "viewport")]
    width, height = box[2], box[3]
    case = {re.search(r"light=(\d+)", l).group(1): l for l in log if l.startswith("shadow lab light")}
    if len(case) != 1: sys.exit("one emitter only: the frames' quotient is one emitter's fall-off")
    position = numbers(list(case.values())[0], "position")
    power, ball = float(sys.argv[4]), float(sys.argv[5])

    built = [l for l in log if l.startswith("shading normals crease=")]
    crease = float(os.environ.get("FACING_CREASE", re.search(r"crease=([\d.]+)", built[-1]).group(1) if built else 0))
    points, normals, struck, _ = seen(scene, view, width, height)
    to = position-points
    distance = np.linalg.norm(to, axis=1)
    above = (normals*to).sum(1)
    carried = shading(scene, crease, points, seen.triangle)
    carried *= np.sign((carried*normals).sum(1))[:, None]
    turned = (carried*to).sum(1)
    lifted = np.maximum(turned, ball)
    cosine = lifted/np.sqrt(np.maximum(distance**2-turned**2, 0)+lifted**2)
    expected = np.where(above < -.1, 0, 1-(1-np.clip(cosine, 0, 1))**power).reshape(height, width)
    print("crease %.1f degrees: the surface's direction is turned from its face's by more than a degree on %.1f%% of the frame" % (
        crease, 100*((carried*normals).sum(1) < .99985)[struck].mean()))
    struck = struck.reshape(height, width)

    def frame(run):
        image = np.asarray(Image.open(os.path.join(run, "SHOT.PNG")).convert("RGB"), dtype=np.float64)
        return image[image.shape[0]-box[1]-box[3]:image.shape[0]-box[1], box[0]:box[0]+box[2]].sum(2)
    lit, plain = frame(with_), frame(without)
    # Bright enough without the fall-off that a display step is under a hundredth, and short of full.
    scored = struck & (plain > 3*50) & (plain < 3*250)
    # An antialiased pixel on an outline mixes two surfaces: leave out any pixel whose neighbours expect otherwise.
    rough = np.zeros_like(scored)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            rough |= np.abs(np.roll(np.roll(expected, dy, 0), dx, 1)-expected) > .02
    scored &= ~rough
    # The emitter's own sprite is drawn over the room.
    offset = position-view["position"]; depth = offset @ view["forward"]
    if depth > 0:
        rows, columns = np.mgrid[0:height, 0:width]
        column = ((offset @ view["right"])/depth*view["scale"][0]+view["offset"][0]+1)/2*width
        row = (1-((offset @ view["up"])/depth*view["scale"][1]+view["offset"][1]))/2*height
        scored &= (columns+.5-column)**2+(rows+.5-row)**2 > (3.5/depth*view["scale"][1]*height/2+1)**2
    measured = lit/np.maximum(plain, 1)
    apart = np.abs(measured-expected)[scored]
    print("fall-off power %.2f, emitter size %.2f: %d pixels scored (%.0f%% of the frame); expected share from %.3f to %.3f, mean %.3f" % (
        power, ball, scored.sum(), 100*scored.mean(), expected[scored].min(), expected[scored].max(), expected[scored].mean()))
    print("measured share against expected: mean difference %.4f, 99th percentile %.4f, largest %.4f; pixels off by more than 0.03: %d" % (
        apart.mean(), np.percentile(apart, 99), apart.max(), (apart > .03).sum()))
    dark = struck & (expected == 0) & (plain > 3*50) & ~rough
    if dark.sum():
        print("faces the emitter stands behind: %d pixels lit without the fall-off, of which lit with it: %d" % (dark.sum(), (lit[dark] > 3).sum()))
    if len(sys.argv) > 6:
        panels = [np.where(scored, expected, 0), np.where(scored, measured, 0), np.where(scored, np.abs(measured-expected)*10, 0)]
        Image.fromarray((np.clip(np.concatenate(panels, 1), 0, 1)*255).astype(np.uint8)).save(sys.argv[6])


if __name__ == "__main__":
    main()
