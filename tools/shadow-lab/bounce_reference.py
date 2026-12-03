"""One bounce of light in the shadow lab, worked out directly.

The lab's surfaces are cut into small patches. Each patch is lit by the
emitters it can see, gives back a fixed share of that light evenly in every
direction, and every point the camera sees gathers what the patches facing it
send, less whatever stands between. Nothing here comes from the renderer.

    python bounce_reference.py validate <blender setup.json> <output prefix>

  checks the gathering itself against Blender: the same scene with a physical
  point light (inverse square, by the cosine), rendered with exactly one
  bounce, against this file's answer for that light.

    python bounce_reference.py game <shadowlab.json> <bounce run> <output prefix> [albedo]

  scores a capture made with -scene-bounce-debug (the frame holds the bounced
  light alone, times the gain the log states) against this file's answer for
  the game's own lights: the game's falloff, and at the first surface either
  no cosine (the game's own rule) or the renderer's fall-off by angle, when
  the run's log says it was on.
"""
import json, os, re, subprocess, sys
import numpy as np
from PIL import Image
from predict import trace

BLENDER = r"C:\Program Files\Blender Foundation\Blender 3.3\blender.exe"


def patches(scene, size):
    """Centres, normals and areas of pieces of the scene's triangles no longer than `size` on a side."""
    centres, normals, areas = [], [], []
    for triangle in scene["triangles"]:
        normal = np.array(triangle["normal"], float); normal /= np.linalg.norm(normal)
        stack = [np.array(triangle["points"], float)]
        while stack:
            t = stack.pop()
            edges = [np.linalg.norm(t[(i+1) % 3]-t[i]) for i in range(3)]
            i = int(np.argmax(edges))
            if edges[i] <= size:
                centres.append(t.mean(0)); normals.append(normal)
                areas.append(.5*np.linalg.norm(np.cross(t[1]-t[0], t[2]-t[0])))
            else:
                a, b, c = t[i], t[(i+1) % 3], t[(i+2) % 3]
                stack += [np.array([a, .5*(a+b), c]), np.array([.5*(a+b), b, c])]
    return np.array(centres), np.array(normals), np.array(areas)


def direct(points, normals, lights, triangles, model, shadowed=True):
    """Light arriving at each point straight from the emitters."""
    total = np.zeros((len(points), 3))
    lifted = points+normals*1e-4
    for light in lights:
        to = light["position"]-lifted
        distance = np.linalg.norm(to, axis=1)
        facing = (normals*to).sum(1)/distance
        if model == "game":
            reach = distance/light["radius"]
            amount = np.where((reach < 1) & (facing > 0), (1-np.minimum(reach, 1))**light["falloff"], 0)
            if light.get("facing", 0) > 0:
                # The renderer's fall-off by angle: 1-(1-cosine)^p, the cosine taken from no nearer the
                # surface than the emitter's own size, and nothing where the emitter stands behind it.
                above = (normals*to).sum(1)
                raised = np.maximum(above, light["ball"])
                cosine = raised/np.sqrt(np.maximum(distance**2-above**2, 0)+raised**2)
                amount = np.where((reach < 1) & (above > -.1), (1-np.minimum(reach, 1))**light["falloff"], 0)
                amount = amount*(1-(1-np.clip(cosine, 0, 1))**light["facing"])
        else:
            amount = np.maximum(facing, 0)/distance**2
        if shadowed:
            _, blocker = trace(lifted, to, triangles, 1e-6, 1-1e-6)
            amount = amount*(blocker < 0)
        total += amount[:, None]*np.asarray(light["color"])
    return total


def gather(points, normals, centres, patch_normals, areas, sent, triangles, occluded=True):
    """Light arriving at each point from patches that each send `sent` evenly over their open side."""
    lit = np.nonzero(sent.max(1) > 1e-9)[0]
    centres, patch_normals, areas, sent = centres[lit], patch_normals[lit], areas[lit], sent[lit]
    lifted = points+normals*1e-4
    sources = centres+patch_normals*1e-4
    out = np.zeros((len(points), 3))
    for begin in range(0, len(points), 200):
        x = lifted[begin:begin+200]; n = normals[begin:begin+200]
        delta = sources[None]-x[:, None]
        square = (delta**2).sum(-1); distance = np.sqrt(square)
        here = (delta*n[:, None]).sum(-1)/distance
        there = -(delta*patch_normals[None]).sum(-1)/distance
        # A patch seen from close by is a disc, not a point: its share levels off.
        share = np.where((here > 0) & (there > 0), here*there*areas[None]/(np.pi*square+areas[None]), 0)
        if occluded:
            rows, columns = np.nonzero(share > 0)
            _, blocker = trace(x[rows], delta[rows, columns], triangles, 1e-6, 1-1e-6)
            share[rows[blocker >= 0], columns[blocker >= 0]] = 0
        out[begin:begin+200] = share @ sent
    return out


def seen(scene, view, width, height):
    """Where the camera's pixels land: points, normals and a mask of those that land on anything."""
    triangles = np.array([t["points"] for t in scene["triangles"]], dtype=np.float64)
    normals = np.array([t["normal"] for t in scene["triangles"]], dtype=np.float64)
    normals /= np.linalg.norm(normals, axis=1)[:, None]
    offset = view.get("offset", np.zeros(2))
    x = ((np.arange(width)+.5)/width*2-1-offset[0])/view["scale"][0]
    y = (1-(np.arange(height)+.5)/height*2-offset[1])/view["scale"][1]
    x, y = np.meshgrid(x, y)
    directions = (x[..., None]*view["right"]+y[..., None]*view["up"]+view["forward"]).reshape(-1, 3)
    origins = np.broadcast_to(view["position"], directions.shape)
    distance, triangle = trace(origins, directions, triangles, 1e-6, np.inf)
    struck = triangle >= 0
    seen.triangle = triangle
    points = origins+directions*np.where(struck, distance, 0)[:, None]
    return points, normals[np.maximum(triangle, 0)], struck, triangles


def smoothed(scene, crease):
    """The direction each corner of each triangle is taken to face for the angle light meets it at.

    As the game works it out, from the faces and not from the game: where two faces share an edge and are
    turned from one another by no more than the crease (in degrees), their corners at each end of it are
    one, and a corner takes the normals of all the faces it is made one with, each weighed by the angle it
    fills there. One row of three directions per triangle.
    """
    faces = [(np.array(f["corners"], dtype=np.float64), np.array(f["normal"], dtype=np.float64)) for f in scene["faces"]]
    faces = [(corners, normal/np.linalg.norm(normal)) for corners, normal in faces]
    place = lambda p: tuple(np.round(p*32).astype(int))
    one, weighed, edges = {}, {}, {}
    for index, (corners, normal) in enumerate(faces):
        for j in range(len(corners)):
            a, b = corners[j-1]-corners[j], corners[(j+1) % len(corners)]-corners[j]
            one[index, j] = (index, j)
            weighed[index, j] = normal*np.arctan2(np.linalg.norm(np.cross(a, b)), a @ b)
            ends = (place(corners[j]), place(corners[(j+1) % len(corners)]))
            low, high = ((index, j), (index, (j+1) % len(corners))) if ends[0] < ends[1] else ((index, (j+1) % len(corners)), (index, j))
            edges.setdefault(tuple(sorted(ends)), []).append((low, high, normal))

    def root(corner):
        while one[corner] != corner: corner = one[corner]
        return corner
    limit = np.cos(np.radians(crease))
    for sharing in edges.values():
        for i, (low, high, normal) in enumerate(sharing):
            for other_low, other_high, other in sharing[i+1:]:
                if crease > 0 and normal @ other >= limit:
                    one[root(low)] = root(other_low); one[root(high)] = root(other_high)
    sums = {}
    for corner, direction in weighed.items():
        sums[root(corner)] = sums.get(root(corner), 0)+direction
    result = []
    for index, (corners, normal) in enumerate(faces):
        turned = [sums[root((index, j))] for j in range(len(corners))]
        turned = [t/np.linalg.norm(t) if np.linalg.norm(t) > 1e-9 else normal for t in turned]
        for i in range(1, len(corners)-1):
            result.append([turned[0], turned[i], turned[i+1]])
    return np.array(result)


def shading(scene, crease, points, triangle):
    """Those directions carried across each triangle to the points struck on it, as a rasteriser carries them."""
    triangles = np.array([t["points"] for t in scene["triangles"]], dtype=np.float64)[np.maximum(triangle, 0)]
    corners = smoothed(scene, crease)[np.maximum(triangle, 0)]
    a, b, c = triangles[:, 0], triangles[:, 1], triangles[:, 2]
    area = np.cross(b-a, c-a)
    size = (area*area).sum(1)
    u = (np.cross(b-points, c-points)*area).sum(1)/size
    v = (np.cross(c-points, a-points)*area).sum(1)/size
    carried = corners[:, 0]*u[:, None]+corners[:, 1]*v[:, None]+corners[:, 2]*(1-u-v)[:, None]
    return carried/np.linalg.norm(carried, axis=1)[:, None]


def bounced(scene, view, lights, width, height, model, albedo, size=1.0, occluded=True):
    points, normals, struck, triangles = seen(scene, view, width, height)
    centres, patch_normals, areas = patches(scene, size)
    sent = albedo*direct(centres, patch_normals, lights, triangles, model)
    light = gather(points[struck], normals[struck], centres, patch_normals, areas, sent, triangles, occluded)
    image = np.zeros((height*width, 3)); image[struck] = light
    first = np.zeros((height*width, 3)); first[struck] = direct(points[struck], normals[struck], lights, triangles, model, shadowed=False)
    return image.reshape(height, width, 3), first.reshape(height, width, 3), struck.reshape(height, width)


def shrink(image, factor):
    h, w = image.shape[0]//factor*factor, image.shape[1]//factor*factor
    return image[:h, :w].reshape(h//factor, factor, w//factor, factor, -1).mean((1, 3))


def report(name, ours, theirs, mask):
    apart = np.abs(ours-theirs)[mask]
    level = theirs[mask].mean()
    slope = (ours[mask]*theirs[mask]).sum()/max((theirs[mask]**2).sum(), 1e-30)
    match = np.corrcoef(ours[mask].ravel(), theirs[mask].ravel())[0, 1]
    print("%s: reference mean %.5f, compared mean %.5f; mean difference %.5f (%.1f%% of the reference mean); "
          "best single scale %.3f; correlation %.4f" % (name, level, ours[mask].mean(), apart.mean(), 100*apart.mean()/level, slope, match))


def picture(path, panels, gain):
    rows = [np.clip(panel*gain, 0, 1) for panel in panels]
    Image.fromarray((np.concatenate(rows, 1)*255).astype(np.uint8)).resize((rows[0].shape[1]*len(rows)*4, rows[0].shape[0]*4), Image.NEAREST).save(path)


def validate():
    setup = json.load(open(sys.argv[2])); prefix = sys.argv[3]
    width, height = 160, 90
    setup.update({"prefix": os.path.abspath(prefix)+"-blender", "width": width, "height": height, "samples": 2048,
                  "bounces": 1, "measure_bounce": True, "picture": False, "energy": 20000})
    setup["lights"] = [dict(setup["lights"][0], source=0, color=[1, 1, 1])]
    albedo = setup.setdefault("albedo", .6)
    if not os.path.exists(prefix+"-blender-bounced.npy"):
        with open(prefix+"-blender.json", "w") as out: json.dump(setup, out)
        here = os.path.dirname(os.path.abspath(__file__))
        subprocess.run([BLENDER, "-b", "-P", os.path.join(here, "blender_reference.py"), "--", prefix+"-blender.json"],
                       check=True, stdout=subprocess.DEVNULL)
    scene = json.load(open(setup["scene"]))
    view = {"position": np.array(setup["eye"]), "right": np.array(setup["right"]), "up": np.array(setup["up"]),
            "forward": np.array(setup["forward"]), "scale": np.array(setup["scale"])}
    lights = [{"position": np.array(l["position"]), "color": np.ones(3)} for l in setup["lights"]]
    open_ = np.load(prefix+"-blender-unshadowed0.npy").mean(2)
    extra = (np.load(prefix+"-blender-bounced.npy")-np.load(prefix+"-blender-direct.npy")).mean(2)
    for size in (2.0, 1.0):
        light, first, struck = bounced(scene, view, lights, width, height, "physical", albedo, size)
        ours = light.mean(2)/np.maximum(first.mean(2), 1e-12)
        mask = struck & (open_ > .02*np.percentile(open_, 99)) & (first.mean(2) > .02*np.percentile(first.mean(2), 99))
        theirs = extra/np.maximum(open_, 1e-12)
        report("patches of %.1f: bounced over direct, this file against Blender" % size, ours, theirs, mask)
    picture(prefix+"-validate.png", [np.repeat((theirs*mask)[..., None], 3, 2), np.repeat((ours*mask)[..., None], 3, 2),
                                    np.repeat((np.abs(ours-theirs)*mask)[..., None], 3, 2)], 1/max(np.percentile(theirs[mask], 99), 1e-9))


def numbers(line, key): return np.array([float(v) for v in re.search(key+r"=([-\d.,e]+)", line).group(1).split(",")])


def game():
    scene = json.load(open(sys.argv[2])); run = sys.argv[3]; prefix = sys.argv[4]
    albedo = float(sys.argv[5]) if len(sys.argv) > 5 else .5
    log = open(os.path.join(run, "capture.log"), errors="replace").read().splitlines()
    line = [l for l in log if l.startswith("shadow lab view") and "projection=0" in l][-1]
    view = {key: numbers(line, key) for key in ("position", "right", "up", "forward", "scale", "offset")}
    box = [int(v) for v in numbers(line, "viewport")]
    slots = {}
    for l in log:
        if l.startswith("shadow slot="): slots[int(re.search(r"slot=(\d+)", l).group(1))] = l
    lights = [{"position": numbers(slots[k], " position"), "color": numbers(slots[k], "color"),
               "radius": float(re.search(r" radius=([\d.]+)", slots[k]).group(1)),
               "falloff": float(re.search(r"falloff=([\d.]+)", slots[k]).group(1))} for k in sorted(slots)]
    # A run with the fall-off by angle has a reference of its own, kept beside the plain one.
    for light, k in zip(lights, sorted(slots)):
        power = re.search(r" facing=([\d.]+)", slots[k])
        if power and float(power.group(1)) > 0:
            light["facing"] = float(power.group(1)); light["ball"] = float(re.search(r" ball=([\d.]+)", slots[k]).group(1))
    if "facing" in lights[0]: prefix += "-facing%g" % lights[0]["facing"]
    gain = float(re.search(r"scene bounce debug gain=([\d.]+)", " ".join(log)).group(1))
    frame = np.asarray(Image.open(os.path.join(run, "SHOT.PNG")).convert("RGB"), dtype=np.float64)/255/gain
    # Smaller patches and more pixels cost minutes each: BOUNCE_PATCH and BOUNCE_FACTOR trade them for speed.
    factor = int(os.environ.get("BOUNCE_FACTOR", 16)); size = float(os.environ.get("BOUNCE_PATCH", 1.0))
    width, height = box[2]//factor, box[3]//factor
    theirs = shrink(frame, factor)
    # The reference takes minutes and depends only on the scene, the camera and the lights: keep it.
    stamp = json.dumps([scene["triangles"], {k: v.round(4).tolist() for k, v in view.items()},
                        [{k: np.round(v, 4).tolist() for k, v in l.items()} for l in lights], width, height, size], sort_keys=True)
    kept = {}
    if os.path.exists(prefix+"-reference.json") and open(prefix+"-reference.json").read() == stamp:
        kept = {name: np.load("%s-reference-%s.npy" % (prefix, name)) for name in ("blocked", "open", "first")}
        struck = np.load(prefix+"-reference-struck.npy")
    else:
        for name, occluded in (("blocked", True), ("open", False)):
            kept[name], _, struck = bounced(scene, view, lights, width, height, "game", 1.0, size, occluded)
            np.save("%s-reference-%s.npy" % (prefix, name), kept[name])
        points, normals, _, triangles = seen(scene, view, width, height)
        kept["first"] = direct(points, normals, lights, triangles, "game").reshape(height, width, 3)
        np.save(prefix+"-reference-first.npy", kept["first"]); np.save(prefix+"-reference-struck.npy", struck)
        open(prefix+"-reference.json", "w").write(stamp)
    # The emitters' own sprites are drawn over the room: leave their pixels out.
    rows, columns = np.mgrid[0:height, 0:width]
    scored = struck.copy()
    for light in lights:
        offset = light["position"]-view["position"]
        depth = offset @ view["forward"]
        if depth <= 0: continue
        column = ((offset @ view["right"])/depth*view["scale"][0]+view["offset"][0]+1)/2*width
        row = (1-((offset @ view["up"])/depth*view["scale"][1]+view["offset"][1]))/2*height
        scored &= (columns+.5-column)**2+(rows+.5-row)**2 > (3.5/depth*view["scale"][1]*height/2+1)**2
    shadowed = scored & (kept["first"].max(2) < 1e-6)
    for name, words in (("blocked", "the reference"), ("open", "the reference with nothing standing in the bounce's way")):
        light = kept[name]*albedo
        report("game against %s, every surface" % words, theirs, light, np.repeat(scored[..., None], 3, 2))
        if shadowed.sum() > 20:
            report("game against %s, where no emitter is seen (%.1f%% of the frame)" % (words, 100*shadowed.mean()),
                   theirs, light, np.repeat(shadowed[..., None], 3, 2))
    light = kept["blocked"]*albedo
    top = 1/max(np.percentile(light, 99.5), 1e-9)
    picture(prefix+"-bounce.png", [light, theirs*scored[..., None], np.abs(light-theirs)*scored[..., None]], top)


if __name__ == "__main__":
    {"validate": validate, "game": game}[sys.argv[1]]()
