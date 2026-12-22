"""Checks the light worked out for the ship's cockpit against traced rays.

The renderer states what it holds at each of its points about the pilot
(-capture-cockpit-light). Here each point's light from every emitter is worked
out anew from the case and the lab's triangles alone (make_level.py): the
emitter's fall with distance, the share of its disc the point sees, and the
way it arrives from. The case's emitters are pure red, green and blue, so each
colour the renderer holds answers for one of them.

    python cockpit_check.py <shadowlab.json> <run directory> [emitter size]
"""
import json, re, sys
import numpy as np

scene = json.load(open(sys.argv[1])); log = open(sys.argv[2]+"/capture.log", errors="replace").read()
size = float(sys.argv[3]) if len(sys.argv) > 3 else .3
number = lambda text: np.array([float(v) for v in text.split(",")])
triangles = np.array([t["points"] for t in scene["triangles"]])
# The emitters as the renderer was given them: some processors have every weapon's light reach half as far again.
lights = [(number(p), float(r), number(c)) for r, p, c in sorted(set(
          re.findall(r"shadow slot=.*? radius=(\S+) .*?position=(\S+) .*?color=(\S+)", log)))]
frame = [number(v) for v in re.search(r"cockpit eye=(\S+) right=(\S+) up=(\S+) forward=(\S+)", log).groups()]
points = [(number(p), [number(v) for v in rest.split()]) for p, rest in re.findall(r"cockpit point (\S+) (.*)", log)]


def seen(origin, targets):
    """The share of the targets a point sees."""
    a, b, c = triangles[:, 0], triangles[:, 1], triangles[:, 2]
    way = targets-origin; e1, e2 = b-a, c-a
    p = np.cross(way[:, None], e2[None]); det = (p*e1[None]).sum(-1)
    with np.errstate(divide="ignore", invalid="ignore"):
        t0 = origin-a; u = (p*t0[None]).sum(-1)/det
        q = np.cross(t0, e1); v = (way[:, None]*q[None]).sum(-1)/det; t = (e2*q).sum(-1)[None]/det
        struck = (np.abs(det) > 1e-12) & (u >= 0) & (v >= 0) & (u+v <= 1) & (t > 1e-4) & (t < 1-1e-4)
    return 1-struck.any(1).mean()


turn = np.arange(256); disc = np.sqrt((turn+.5)/256)[:, None]*np.stack([np.cos(turn*2.39996323), np.sin(turn*2.39996323)], 1)*size
errors, wanted, turned = [], [], []
for place, held in points:
    at = frame[0]+frame[1]*place[0]+frame[2]*place[1]+frame[3]*place[2]
    for position, radius, color in lights:
        channel = int(np.argmax(color)); away = np.linalg.norm(position-at); way = (position-at)/away
        side = np.cross(way, [0, 1, 0]); side /= np.linalg.norm(side); up = np.cross(side, way)
        share = seen(at, position+disc[:, :1]*side+disc[:, 1:]*up)
        want = .25*color[channel]*max(0, 1-away/radius)*share
        got = held[3+channel]
        errors.append(got[3]-want); wanted.append(want)
        if want > .02: turned.append(np.degrees(np.arccos(np.clip(np.dot(got[:3], way)/max(np.linalg.norm(got[:3]), 1e-9), -1, 1))))
errors, wanted = np.array(errors).reshape(-1, len(lights)), np.array(wanted).reshape(-1, len(lights))
for i, (position, _, color) in enumerate(lights):
    print(f"emitter {i} at {position}: traced {wanted[:, i].min():.4f} to {wanted[:, i].max():.4f}, "
          f"mean error {np.abs(errors[:, i]).mean():.4f}, worst {np.abs(errors[:, i]).max():.4f}")
print(f"{len(points)} points; the way it arrives from is off by at most {max(turned, default=0):.2f} degrees")
