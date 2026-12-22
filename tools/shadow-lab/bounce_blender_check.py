"""Checks the game's bounced lamp light against Blender's, over one lamp-lit shadow lab room.

    python bounce_blender_check.py <shadowlab.json> <run> <output prefix> [samples] [bounces]

The run is a capture of the lab made with solids "lamp,colours,..." and the
switches -scene-shading-debug 12 -bounce-looks -capture-shadow-lab. Blender is
told the camera, the lamp's place and what each face gives back; how bright
its lamp is comes from the direct light alone, set to the game's own formula,
so nothing about the bounced light is fitted.
"""
import json, os, re, subprocess, sys
import numpy as np
from PIL import Image, ImageDraw

BLENDER = r"C:\Program Files\Blender Foundation\Blender 3.3\blender.exe"
def numbers(line, key): return [float(v) for v in re.search(key+r"=([-\d.,e]+)", line).group(1).split(",")]

scene, run, prefix = sys.argv[1:4]
samples, bounces = int(sys.argv[4]) if len(sys.argv) > 4 else 256, int(sys.argv[5]) if len(sys.argv) > 5 else 6
log = open(os.path.join(run, "capture.log")).read().splitlines()
view = [line for line in log if line.startswith("shadow lab view") and "projection=0" in line][-1]
fixture = [line for line in log if line.startswith("fixture rank=0")][-1]
lab = json.load(open(scene))
looks = [[0, 0, 0] for _ in lab["faces"]]
for line in log:
    if line.startswith("bounce look"): looks[int(re.search(r"polygon=(\d+)", line).group(1))] = \
        [v*(1-numbers(line, "open")[0]) for v in numbers(line, "gives")]  # with nothing behind it, a hole gives back nothing
panel = next(face for face in lab["faces"] if face["name"] == "lamp")["corners"]
side = max(c[0] for c in panel)-min(c[0] for c in panel)
box = [int(v) for v in numbers(view, "viewport")]
lamp = [0, panel[0][1]-.25, 0]
setup = {"scene": os.path.abspath(scene), "prefix": os.path.abspath(prefix), "width": box[2]//2, "height": box[3]//2,
         "eye": numbers(view, "position"), "right": numbers(view, "right"), "up": numbers(view, "up"), "forward": numbers(view, "forward"),
         "scale": numbers(view, "scale"), "looks": looks, "lamp": lamp, "lamp_side": side, "samples": samples, "bounces": bounces}
if not (os.path.exists(prefix+"-place.npy") and os.path.exists(prefix+".json") and json.load(open(prefix+".json")) == json.loads(json.dumps(setup))):
    with open(prefix+".json", "w") as out: json.dump(setup, out)
    subprocess.run([BLENDER, "-b", "-P", os.path.join(os.path.dirname(os.path.abspath(__file__)), "bounce_blender.py"), "--", prefix+".json"],
                   check=True, stdout=subprocess.DEVNULL)
direct, bounced, place = (np.load("%s-%s.npy" % (prefix, name)) for name in ("direct", "bounced", "place"))
# The lamp's strength: over the floor, where nothing hides it, what the game's formula gives against what Blender shows.
scale = float(re.search(r"scale=([\d.]+)", [l for l in log if l.startswith("fixture lights lit")][-1]).group(1))
strength, area = scale*np.array(numbers(fixture, "colour")), side*side
from_lamp = place-np.array([lamp[0], lamp[2], lamp[1]])
square, drop = (from_lamp**2).sum(2), -from_lamp[:, :, 2]
given = area*(drop**2/np.maximum(square, 1e-6))/(np.pi*square+area)
floor = np.abs(place[:, :, 2]-lab["room"][0][1]) < .01
shown = direct.max(2)
seen = floor & (shown > .5*np.percentile(shown[floor], 95))
k = np.median(given[seen]/shown[seen])
print("lamp strength %s; Blender's direct light against the formula: spread %.1f%%" % (np.round(strength, 2), 100*np.std(given[seen]/shown[seen])/k))
theirs = bounced*k*strength
game = np.asarray(Image.open(os.path.join(run, "SHOT.PNG")).convert("RGB")).astype(np.float32)/255
h, w = theirs.shape[:2]
ours = (game**2)[:h*2, :w*2].reshape(h, 2, w, 2, 3).mean((1, 3))
def tidy(x, s=5):  # Blender's grain out
    h, w = x.shape[0]//s*s, x.shape[1]//s*s
    return x[:h, :w].reshape(h//s, s, w//s, s, 3).mean((1, 3))
a, b = tidy(ours), tidy(theirs)
judged = (b.max(2) < .95) & (b.max(2) > .002)
print("bounced light, game against Blender: total %.3f of it (red %.3f green %.3f blue %.3f); mean difference %.1f%% of the mean, "
      "correlation %.4f; shown on screen %.1f of 255 apart on average" % (a[judged].mean()/b[judged].mean(),
      *(a[judged][:, c].mean()/b[judged][:, c].mean() for c in range(3)), 100*np.abs(a-b)[judged].mean()/b[judged].mean(),
      np.corrcoef(a[judged].ravel(), b[judged].ravel())[0, 1], 255*np.abs(np.sqrt(a)-np.sqrt(np.maximum(b, 0)))[judged].mean()))
out = Image.new("RGB", (w*2, h+22)); draw = ImageDraw.Draw(out)
for i, (name, x) in enumerate((("game", ours), ("Blender", theirs))):
    out.paste(Image.fromarray((np.sqrt(np.clip(x, 0, 1))*255).astype(np.uint8)), (i*w, 22)); draw.text((i*w+6, 4), name+": bounced light alone", fill="white")
out.save(prefix+"-pair.png")
