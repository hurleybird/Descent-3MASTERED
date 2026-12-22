"""Checks what a moving emitter's light gives by way of the walls, in the empty shadow lab room.

    python bounce_radiosity.py <shadowlab.json> <run with the emitter> <the same without it> [exposure]

Both runs are captures of the lab made with solids "lamp,colours" and the
switches -scene-shading-debug 12 -bounce-looks -capture-shadow-lab. The room
is an empty box, where every place sees every other, so its light is solved
here outright: squares of one unit, each square's share of every other's
view, and as many bounces as it takes. The emitter's place, reach and colour
come from the capture log. Its light is made to show as it is, and what
shows is the root of what there is, so it counts by its square.
"""
import json, os, re, sys
import numpy as np
from PIL import Image

def numbers(line, key): return [float(v) for v in re.search(key+r"=([-\d.,e]+)", line).group(1).split(",")]

scene, run, without = sys.argv[1:4]
exposure = float(sys.argv[4]) if len(sys.argv) > 4 else 1.1
log = open(os.path.join(run, "capture.log")).read().splitlines()
view = [l for l in log if l.startswith("shadow lab view") and "projection=0" in l][-1]
slots = [l for l in log if l.startswith("shadow slot=")]
lab = json.load(open(scene))
low, high = (np.array(v) for v in lab["room"])
looks = {int(re.search(r"polygon=(\d+)", l).group(1)): numbers(l, "gives") for l in log if l.startswith("bounce look")}
place, facing, gives, area, start, shape = [], [], [], [], {}, {}
for index, face in enumerate(lab["faces"][:6]):
    normal = np.array(face["normal"], float); axis = int(np.argmax(np.abs(normal)))
    a, b = [i for i in range(3) if i != axis]
    u, v = (np.arange(low[i]+.5, high[i], 1.) for i in (a, b))
    grid = np.zeros((len(u)*len(v), 3)); grid[:, a] = np.repeat(u, len(v)); grid[:, b] = np.tile(v, len(u)); grid[:, axis] = face["corners"][0][axis]
    start[index], shape[index] = sum(len(p) for p in place), (axis, a, b, len(u), len(v))
    place.append(grid); facing.append(np.tile(normal, (len(grid), 1))); gives.append(np.tile(looks[index], (len(grid), 1)))
place, facing, gives = (np.concatenate(v).astype(np.float32) for v in (place, facing, gives))
direct = np.zeros_like(place)
for slot in slots:
    offset = place-np.array(numbers(slot, " position"), np.float32)
    away, reach = np.linalg.norm(offset, axis=1), numbers(slot, "radius")[0]
    if "source=2" in slot: continue
    cosine = np.maximum(-(offset*facing).sum(1)/away, 0)
    shown = np.maximum(1-away/reach, 0)**numbers(slot, "falloff")[0]*cosine
    cone = numbers(slot, "cone")[0]
    if cone > -2: shown *= np.maximum(((offset*np.array(numbers(slot, "toward"), np.float32)).sum(1)/away-cone)/(1-cone), 0)
    direct += (shown[:, None]*np.array(numbers(slot, "color"), np.float32))**2/exposure**2
    print("emitter at %s reach %.1f colour %s" % (numbers(slot, " position"), reach, numbers(slot, "color")))
share = np.zeros((len(place), len(place)), np.float32)
for i in range(0, len(place), 512):
    offset = place[None]-place[i:i+512, None]
    square = np.maximum((offset**2).sum(2), 1e-6)
    share[i:i+512] = np.maximum((offset*facing[i:i+512, None]).sum(2), 0)*np.maximum(-(offset*facing[None]).sum(2), 0)/square**2
share /= share.sum(1, keepdims=True)  # a closed room: all it sees is these
bounced = np.zeros_like(direct)
for _ in range(12): bounced = share @ (gives*(direct+bounced))

pictures = [(np.asarray(Image.open(os.path.join(r, "SHOT.PNG")).convert("RGB")).astype(np.float32)/255)**2 for r in (run, without)]
ours = pictures[0]-pictures[1]
h, w = ours.shape[:2]
right, up, forward, eye, scale = (np.array(numbers(view, k)) for k in ("right", "up", "forward", "position", "scale"))
x, y = np.meshgrid((np.arange(w)+.5)/w*2-1, 1-(np.arange(h)+.5)/h*2)
way = forward+right*(x/scale[0])[..., None]+up*(y/scale[1])[..., None]
with np.errstate(divide="ignore"): far = np.where(way > 0, (high-eye)/way, (low-eye)/way)
hit_axis = far.argmin(2); at = eye+way*far.min(2)[..., None]
theirs = np.zeros_like(ours); wall = np.full((h, w), -1)
for index, (axis, a, b, nu, nv) in shape.items():
    corner = lab["faces"][index]["corners"][0][axis]
    on = (hit_axis == axis) & (np.abs(at[..., axis]-corner) < 1e-3)
    iu, iv = np.clip((at[on][:, a]-low[a]).astype(int), 0, nu-1), np.clip((at[on][:, b]-low[b]).astype(int), 0, nv-1)
    theirs[on] = bounced[start[index]+iu*nv+iv]; wall[on] = index
judged = theirs.max(2) > .1*theirs.max()
print("mean light: direct %.4f bounced %.4f (solved)" % (direct.mean(), bounced.mean()))
print("bounced, game against solved: total %.3f of it (red %.3f green %.3f blue %.3f), correlation %.4f, mean difference %.1f%% of the mean" % (
    ours[judged].mean()/theirs[judged].mean(), *(ours[judged][:, c].mean()/theirs[judged][:, c].mean() for c in range(3)),
    np.corrcoef(ours[judged].ravel(), theirs[judged].ravel())[0, 1], 100*np.abs(ours-theirs)[judged].mean()/theirs[judged].mean()))
for index, face in enumerate(lab["faces"][:6]):
    on = (wall == index) & judged
    if on.sum() > 500: print("  %-7s game %s solved %s" % (face["name"], np.round(ours[on].mean(0), 4), np.round(theirs[on].mean(0), 4)))
