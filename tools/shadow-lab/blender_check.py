"""Checks a shadow lab capture against Blender's render of the same scene.

    python blender_check.py <shadowlab.json> <visibility run> <lit run> <output prefix> [samples]

The visibility run is a capture made with -scene-shadow-debug (red, green and
blue hold the share of the first three shadowed lights that reaches each
pixel); the lit run is the ordinary frame. The camera, the lights and their
sizes are read from the capture log, so Blender is told only where things are,
never what the game drew.

Blender's share of a light is its shadowed render over its unshadowed one.
Surfaces it lights at under 2% of the frame's brightest (edge-on to the light)
are left out. For point lights the two answers are compared as lit or not,
leaving out pixels within two pixels of an edge in either picture, where the
two rasterisers legitimately differ. For lights with a size the shares are
compared directly.
"""
import json, os, re, subprocess, sys
import numpy as np
from PIL import Image

BLENDER = r"C:\Program Files\Blender Foundation\Blender 3.3\blender.exe"


def numbers(line, key): return [float(v) for v in re.search(key+r"=([-\d.,e]+)", line).group(1).split(",")]


def spread(mask, reach):
    out = mask.copy()
    for _ in range(reach):
        grown = out.copy()
        grown[1:] |= out[:-1]; grown[:-1] |= out[1:]; grown[:, 1:] |= out[:, :-1]; grown[:, :-1] |= out[:, 1:]
        out = grown
    return out


def edges(mask): return spread(mask, 2) & spread(~mask, 2)


def main():
    scene, visibility_run, lit_run, prefix = sys.argv[1:5]
    samples = int(sys.argv[5]) if len(sys.argv) > 5 else None
    log = open(os.path.join(visibility_run, "capture.log")).read().splitlines()
    views = [i for i, line in enumerate(log) if line.startswith("shadow lab view") and "projection=0" in line]
    view = log[views[-1]]
    slots = {}
    for line in log:
        if line.startswith("shadow slot="): slots[int(re.search(r"slot=(\d+)", line).group(1))] = line
    box = [int(v) for v in numbers(view, "viewport")]
    lights = [{"position": numbers(slots[k], " position"), "color": numbers(slots[k], "color"),
               "source": numbers(slots[k], " size")[0] if " size=" in slots[k] else 0} for k in sorted(slots)]
    soft = any(light["source"] > 0 for light in lights)
    setup = {"scene": os.path.abspath(scene), "prefix": os.path.abspath(prefix)+"-blender", "width": box[2], "height": box[3],
             "eye": numbers(view, "position"), "right": numbers(view, "right"), "up": numbers(view, "up"),
             "forward": numbers(view, "forward"), "scale": numbers(view, "scale"), "lights": lights,
             "samples": samples or (192 if soft else 16), "picture_energy": 3000, "fill": .08}
    # The same scene, camera and lights as last time need no second render.
    made = os.path.exists(prefix+"-blender-picture.png") and os.path.exists(prefix+"-blender.json") and         json.load(open(prefix+"-blender.json")) == json.loads(json.dumps(setup))
    if not made:
        with open(prefix+"-blender.json", "w") as out: json.dump(setup, out)
        here = os.path.dirname(os.path.abspath(__file__))
        subprocess.run([BLENDER, "-b", "-P", os.path.join(here, "blender_reference.py"), "--", prefix+"-blender.json"],
                       check=True, stdout=subprocess.DEVNULL)

    game = np.asarray(Image.open(os.path.join(visibility_run, "SHOT.PNG")).convert("RGB"), dtype=np.float32)/255
    for index, slot in enumerate(sorted(slots)[:3]):
        open_ = np.load("%s-blender-unshadowed%d.npy" % (prefix, index)).max(axis=2)
        shut = np.load("%s-blender-shadowed%d.npy" % (prefix, index)).max(axis=2)
        floor = .02*np.percentile(open_, 99)
        theirs = np.where(open_ > floor, np.clip(shut/np.maximum(open_, 1e-9), 0, 1), 0)
        ours = game[:, :, slot]
        judged = ~((open_ > 0) & (open_ <= floor))
        place = ",".join("%.2f" % v for v in lights[index]["position"])
        if lights[index]["source"] > 0:
            apart = np.abs(ours-theirs)
            partly = judged & (theirs > .02) & (theirs < .98)
            print("light %d at %s, radius %.3f: light withheld Blender %.2f%% of the frame, game %.2f%%" % (
                index, place, lights[index]["source"], 100*(1-theirs[judged]).mean(), 100*(1-ours[judged]).mean()))
            print("   mean difference %.4f over the frame, %.4f inside Blender's penumbra (%.1f%% of the frame); "
                  "pixels more than 0.1 apart %.2f%%, more than 0.25 apart %.2f%%" % (
                      apart[judged].mean(), apart[partly].mean() if partly.any() else 0, 100*partly.mean(),
                      100*(apart[judged] > .1).mean(), 100*(apart[judged] > .25).mean()))
            # Both pictures are grainy, each in its own way; averaged over nine
            # pixels square the grain goes and what is left is the difference
            # in where and how wide the soft edges are.
            def smooth(v):
                total = np.cumsum(np.cumsum(np.pad(v, ((5, 4), (5, 4)), mode="edge"), axis=0), axis=1)
                return (total[9:, 9:]-total[:-9, 9:]-total[9:, :-9]+total[:-9, :-9])/81
            steady = np.abs(smooth(ours)-smooth(theirs))
            whole = judged & (smooth(judged.astype(np.float32)) > .999)
            print("   averaged over 9x9 pixels: mean difference %.4f inside the penumbra, largest %.3f" % (
                steady[partly & whole].mean() if (partly & whole).any() else 0, steady[whole].max() if whole.any() else 0))
            bins = np.linspace(0, 1, 11)
            curve = []
            for low, high in zip(bins[:-1], bins[1:]):
                chosen = judged & (theirs >= low) & ((theirs <= high) if high == 1 else (theirs < high))
                curve.append("%.2f" % ours[chosen].mean() if chosen.sum() > 50 else "  - ")
            print("   game's share where Blender's is 0-0.1 ... 0.9-1: "+" ".join(curve))
            signed = np.where(judged, ours-theirs, 0)
            picture = np.full(game.shape, 255, dtype=np.float32)
            picture[:, :, 1] -= 255*np.clip(np.abs(signed)*2, 0, 1)
            picture[:, :, 0] -= 255*np.clip(signed*2, 0, 1)       # blue: the game lets more light through
            picture[:, :, 2] -= 255*np.clip(-signed*2, 0, 1)      # red: the game withholds more
            Image.fromarray(picture.astype(np.uint8)).save("%s-blender-difference%d.png" % (prefix, index))
            Image.fromarray((np.clip(theirs, 0, 1)*255).astype(np.uint8)).save("%s-blender-share%d.png" % (prefix, index))
        else:
            theirs, ours = theirs > .5, ours > .5
            judged &= ~edges(theirs) & ~edges(ours)
            wrong = judged & (theirs != ours)
            print("light %d at %s: Blender shadows %.2f%% of the frame, the game %.2f%%; %d of %d judged pixels differ (%.4f%%)" % (
                index, place, 100*(1-theirs.mean()), 100*(1-ours.mean()), wrong.sum(), judged.sum(), 100*wrong.sum()/max(1, judged.sum())))
            picture = np.zeros(game.shape, dtype=np.uint8)
            picture[theirs & ours] = 255
            picture[theirs & ~ours] = (255, 0, 0)       # Blender lights it, the game shadows it
            picture[~theirs & ours] = (0, 120, 255)     # the game lights it, Blender shadows it
            picture[~judged & (theirs != ours)] //= 3   # disagreement inside the tolerance band
            Image.fromarray(picture).save("%s-blender-difference%d.png" % (prefix, index))
    pair = Image.new("RGB", (box[2]*2, box[3]))
    pair.paste(Image.open(prefix+"-blender-picture.png").convert("RGB"), (0, 0))
    pair.paste(Image.open(os.path.join(lit_run, "SHOT.PNG")).convert("RGB"), (box[2], 0))
    pair.save(prefix+"-blender-pair.png")


if __name__ == "__main__":
    main()
