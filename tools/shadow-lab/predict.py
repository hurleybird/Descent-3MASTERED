"""Predicts a shadow lab frame by tracing rays, and scores the game against it.

Nothing here comes from the renderer but the camera it reports. For every
pixel a ray is traced into the lab's triangles (make_level.py), and from the
point it strikes a second ray is traced to each emitter: struck anything on
the way, the emitter is hidden. That yields

  * each emitter's visibility image, compared with the renderer's inspection
    view (-scene-shadow-debug: red, green and blue are slots 0, 1 and 2), and
  * the lit frame, as the renderer's own frame without shadows multiplied by
    the fraction of its light that the traced visibility lets through,
    compared with the renderer's frame with shadows.

    python predict.py <shadowlab.json> <case> <debug run> <lit run> <unshadowed run> <output prefix>

A run is a directory holding shot.png and capture.log.
"""
import json, re, sys
import numpy as np
from PIL import Image, ImageDraw


def load_case(path):
    lights = []
    for line in open(path):
        part = line.split()
        if part and part[0] == "eye": eye = np.array([float(v) for v in part[1:4]])
        if part and part[0] == "light":
            x, y, z, radius, r, g, b = map(float, part[1:8])
            lights.append({"position": np.array([x, y, z]), "radius": radius, "color": np.array([r, g, b])})
    return lights, eye


def numbers(text): return np.array([float(v) for v in text.split(",")])


def load_run(directory):
    log = open(directory+"/capture.log", errors="replace").read()
    views = []
    for line in log.splitlines():
        if line.startswith("shadow lab view"):
            fields = dict(item.split("=", 1) for item in line.split()[3:])
            fields = {key: numbers(value) for key, value in fields.items()}
            if fields["projection"][0] == 0: views.append(fields)  # perspective
    slots = {}
    for line in log.splitlines():
        if line.startswith("shadow slot="):
            fields = dict(item.split("=", 1) for item in line.split()[1:] if "=" in item)
            slots[int(fields["slot"])] = {"position": numbers(fields["position"]), "falloff": float(fields["falloff"]),
                                         "radius": float(fields["radius"]), "color": numbers(fields["color"]),
                                         "facing": float(fields.get("facing", 0)), "ball": float(fields.get("ball", 0))}
    image = np.asarray(Image.open(directory+"/shot.png").convert("RGB")).astype(np.float64)/255
    return views, slots, image


def trace(origins, directions, triangles, near, far):
    """Nearest crossing of each ray with any triangle, either side: distance along the ray and triangle, or inf and -1."""
    v0 = triangles[:, 0]; e1 = triangles[:, 1]-v0; e2 = triangles[:, 2]-v0
    best = np.full(len(origins), np.inf); which = np.full(len(origins), -1)
    for begin in range(0, len(origins), 30000):
        o = origins[begin:begin+30000, None, :]; d = directions[begin:begin+30000, None, :]
        p = np.cross(d, e2[None]); det = (e1[None]*p).sum(-1)
        ok = np.abs(det) > 1e-12
        inverse = 1/np.where(ok, det, 1)
        s = o-v0[None]
        u = (s*p).sum(-1)*inverse
        q = np.cross(s, e1[None])
        v = (d*q).sum(-1)*inverse
        t = (e2[None]*q).sum(-1)*inverse
        far_here = far if np.isscalar(far) else far[begin:begin+30000, None]
        ok &= (u >= -1e-9) & (v >= -1e-9) & (u+v <= 1+1e-9) & (t > near) & (t < far_here)
        t = np.where(ok, t, np.inf)
        index = t.argmin(1); nearest = t[np.arange(len(index)), index]
        best[begin:begin+30000] = nearest; which[begin:begin+30000] = np.where(np.isfinite(nearest), index, -1)
    return best, which


def predict(scene, view, lights, width, height):
    triangles = np.array([t["points"] for t in scene["triangles"]], dtype=np.float64)
    normals = np.array([t["normal"] for t in scene["triangles"]], dtype=np.float64)
    normals /= np.linalg.norm(normals, axis=1)[:, None]
    x = ((np.arange(width)+.5)/width*2-1-view["offset"][0])/view["scale"][0]
    y = (1-(np.arange(height)+.5)/height*2-view["offset"][1])/view["scale"][1]
    x, y = np.meshgrid(x, y)
    directions = (x[..., None]*view["right"]+y[..., None]*view["up"]+view["forward"]).reshape(-1, 3)
    origins = np.broadcast_to(view["position"], directions.shape)
    distance, triangle = trace(origins, directions, triangles, 1e-6, np.inf)
    struck = triangle >= 0
    points = origins+directions*np.where(struck, distance, 0)[:, None]
    lifted = points+normals[np.maximum(triangle, 0)]*1e-4
    visible, light_at, turned = [], [], []
    for light in lights:
        to_light = light["position"]-lifted
        _, blocker = trace(lifted, to_light, triangles, 1e-6, 1-1e-6)
        visible.append((blocker < 0) & struck)
        reach = np.linalg.norm(light["position"]-points, axis=1)/light["radius"]
        light_at.append(np.where(reach < 1, (1-np.minimum(reach, 1))**light["falloff"], 0))
        share = np.ones(len(points))
        if light.get("facing", 0) > 0:
            # The renderer's fall-off by angle, when the run had it on: 1-(1-cosine)^p, the cosine taken
            # from no nearer the surface than the emitter's own size. It dims the lit frame; which
            # emitters are asked for their visibility goes by reach alone.
            to = light["position"]-points
            above = (normals[np.maximum(triangle, 0)]*to).sum(1)
            raised = np.maximum(above, light["ball"])
            cosine = raised/np.sqrt(np.maximum((to**2).sum(1)-above**2, 0)+raised**2)
            share = np.where(above > -.1, 1-(1-np.clip(cosine, 0, 1))**light["facing"], 0)
        turned.append(share)
    shape = (height, width)
    predict.turned = np.array(turned).reshape((-1,)+shape)
    return (np.array(visible).reshape((-1,)+shape), np.array(light_at).reshape((-1,)+shape),
            struck.reshape(shape), lifted.reshape(shape+(3,)), triangles, triangle.reshape(shape))


def beside_edge(points, light, triangles, texels, side=1024, spread=1.02):
    """True where the traced answer changes within `texels` shadow-map texels of each point, as the emitter sees them."""
    to_light = light["position"]-points
    distance = np.linalg.norm(to_light, axis=1)
    step = distance*2*spread/side*texels
    axis = to_light/distance[:, None]
    other = np.where(np.abs(axis[:, :1]) < .9, np.array([[1., 0, 0]]), np.array([[0, 1., 0]]))
    u = np.cross(axis, other); u /= np.linalg.norm(u, axis=1)[:, None]
    v = np.cross(axis, u)
    _, blocker = trace(points, to_light, triangles, 1e-6, 1-1e-6)
    here = blocker < 0
    changes = np.zeros(len(points), bool)
    for angle in np.arange(16)*np.pi/8:
        for scale in (.5, 1):
            moved = points+(u*np.cos(angle)+v*np.sin(angle))*(step*scale)[:, None]
            _, blocker = trace(moved, light["position"]-moved, triangles, 1e-6, 1-1e-6)
            changes |= (blocker < 0) != here
    return changes


def near_edge(mask, pixels):
    """True within `pixels` of a change in mask."""
    edge = np.zeros(mask.shape, bool)
    edge[:, 1:] |= mask[:, 1:] != mask[:, :-1]; edge[:, :-1] |= mask[:, 1:] != mask[:, :-1]
    edge[1:] |= mask[1:] != mask[:-1]; edge[:-1] |= mask[1:] != mask[:-1]
    for _ in range(pixels):
        grown = edge.copy()
        grown[:, 1:] |= edge[:, :-1]; grown[:, :-1] |= edge[:, 1:]; grown[1:] |= edge[:-1]; grown[:-1] |= edge[1:]
        edge = grown
    return edge


def label(image, text):
    picture = Image.fromarray((np.clip(image, 0, 1)*255).astype(np.uint8))
    draw = ImageDraw.Draw(picture)
    draw.rectangle([0, 0, 9+7*len(text), 20], fill=(0, 0, 0)); draw.text((6, 4), text, fill=(255, 255, 255))
    return np.asarray(picture).astype(np.float64)/255


def main():
    scene = json.load(open(sys.argv[1])); lights, eye = load_case(sys.argv[2])
    views, slots, debug = load_run(sys.argv[3])
    _, _, lit = load_run(sys.argv[4]); _, _, plain = load_run(sys.argv[5])
    prefix = sys.argv[6]
    height, width = debug.shape[:2]
    # The world view is the perspective view that stands where the case put the viewer.
    view = min(views, key=lambda v: np.linalg.norm(v["position"]-eye))
    if np.linalg.norm(view["position"]-eye) > 1: sys.exit("no view stands at the case's eye")
    # Each slot's emitter, matched to the case by position; reach and falloff as the renderer reports them.
    order = {}
    if not lights:  # a case that fires its own: the emitters are whatever the game reports
        lights = [dict(record) for _, record in sorted(slots.items())]
    for slot, record in slots.items():
        nearest = min(range(len(lights)), key=lambda i: np.linalg.norm(lights[i]["position"]-record["position"]))
        if np.linalg.norm(lights[nearest]["position"]-record["position"]) > .01: sys.exit("slot %d is not one of the case's lights" % slot)
        order[slot] = nearest
        lights[nearest]["falloff"] = record["falloff"]
        lights[nearest]["facing"] = record["facing"]; lights[nearest]["ball"] = record["ball"]
        # The game scales a definition's reach before it becomes a light: take the reach it reports.
        if np.abs(lights[nearest]["color"]-record["color"]).max() > .01: sys.exit("slot %d reports a different colour than the case states" % slot)
        lights[nearest]["radius"] = record["radius"]
    if sorted(order.values()) != list(range(len(lights))): sys.exit("not every light of the case holds a shadow slot: %s" % order)
    visible, light_at, struck, lifted, triangles, triangle = predict(scene, view, lights, width, height)
    # A pixel on the outline of a solid blends two surfaces' samples; one ray through its centre cannot speak for it.
    names = sorted(set(t["face"] for t in scene["triangles"]))
    face = np.array([names.index(t["face"]) for t in scene["triangles"]]+[-1])[triangle]
    outline = near_edge(face, 1)

    # The emitters' own sprites are drawn over the room: leave their pixels out.
    marker = np.zeros((height, width), bool)
    rows, columns = np.mgrid[0:height, 0:width]
    for light in lights:
        offset = light["position"]-view["position"]
        depth = offset @ view["forward"]
        if depth <= 0: continue
        column = ((offset @ view["right"])/depth*view["scale"][0]+view["offset"][0]+1)/2*width
        row = (1-((offset @ view["up"])/depth*view["scale"][1]+view["offset"][1]))/2*height
        marker |= (columns-column)**2+(rows-row)**2 < (2.2/depth*view["scale"][1]*height/2)**2
    scored = struck & ~marker

    print("camera position=%s scale=%s  pixels scored=%d of %d" % (view["position"], view["scale"], scored.sum(), width*height))
    predicted_debug = np.ones((height, width, 3))
    stray = np.zeros((height, width), bool)
    for slot, index in sorted(order.items()):
        light = lights[index]
        reaches = light_at[index]*np.abs(light["color"]).max() > .002
        expected = np.where(reaches, visible[index], 1.0)
        if slot < 3: predicted_debug[..., slot] = expected
        else: continue
        game = debug[..., slot]
        # Pixels on the wrong side of half visibility, by how far they lie from any predicted shadow edge.
        leak = (game > .5) & (expected < .5) & scored; false = (game < .5) & (expected > .5) & scored
        shadow = (expected < .5) & scored & reaches
        beyond = []
        for margin in (0, 1, 2, 3, 4, 6, 8, 12):
            keep = ~near_edge(expected > .5, margin) if margin else np.ones_like(scored)
            beyond.append("%d:%d/%d" % (margin, (leak & keep).sum(), (false & keep).sum()))
        interior = scored & ~near_edge(expected > .5, 4)
        wrong = np.nonzero(((leak | false) & ~outline).ravel())[0]
        far = {}
        for texels in (3, 5, 7):
            far[texels] = wrong[~beside_edge(lifted.reshape(-1, 3)[wrong], light, triangles, texels)] if len(wrong) else wrong
        stray.ravel()[far[7]] = True
        print("slot %d light %d at %s reach %.1f: predicted shadow covers %.2f%% of the frame" % (slot, index, light["position"], light["radius"], 100*shadow.mean()))
        print("   wrong side of half visibility, farther than N px from a predicted edge, as N:lit-where-shadow-predicted/shadow-where-lit-predicted")
        print("   "+"  ".join(beyond))
        print("   wrong side, farther from any predicted edge than 3 / 5 / 7 shadow texels: %d / %d / %d of %d scored pixels (wrong at all, off the solids' outlines: %d)" % (
            len(far[3]), len(far[5]), len(far[7]), (scored & ~outline).sum(), len(wrong)))
        print("   farther than 4 px from predicted edges: mean |game-predicted| = %.5f, pixels off by more than 0.1 = %d of %d" % (
            np.abs(game-expected)[interior].mean(), (np.abs(game-expected)[interior] > .1).sum(), interior.sum()))
    # The lit frame: the unshadowed frame scaled by the share of light that gets through.
    total = np.zeros((height, width, 3)); through = np.zeros((height, width, 3))
    for index, light in enumerate(lights):
        falls = light_at[index]*predict.turned[index]
        total += falls[..., None]*light["color"]; through += (falls*visible[index])[..., None]*light["color"]
    total = np.clip(total, 0, 1); through = np.clip(through, 0, 1)
    share = np.where(total > 1e-6, through/np.maximum(total, 1e-6), 1)
    predicted_lit = np.where(marker[..., None], lit, plain*share)
    interior = scored.copy()
    for index in range(len(lights)): interior &= ~near_edge(visible[index], 4)
    error = np.abs(lit-predicted_lit)
    print("lit frame, farther than 4 px from predicted edges: mean |game-predicted| = %.5f of 1.0, pixels off by more than 0.05 = %d of %d, max = %.3f" % (
        error[interior].mean(), (error[interior].max(-1) > .05).sum(), interior.sum(), error[interior].max()))
    darkened = (share.min(-1) < .5) & scored
    print("lit frame: shadows remove %.1f%% of the light in the frame (unshadowed sum %.0f, with shadows %.0f, predicted %.0f)" % (
        100*(1-lit[scored].sum()/max(plain[scored].sum(), 1e-9)), plain[scored].sum(), lit[scored].sum(), predicted_lit[scored].sum()))

    gain = 1/max(np.quantile(plain, .999), 1e-3)
    difference = np.clip(np.abs(lit-predicted_lit)*8, 0, 1)
    debug_difference = np.clip(np.abs(debug-predicted_debug), 0, 1)*scored[..., None]
    rows = [
        [label(plain*gain, "game, shadows off"), label(lit*gain, "game, shadows on"), label(predicted_lit*gain, "prediction: ray traced")],
        [label(debug, "game: visibility per light (R,G,B)"), label(predicted_debug, "prediction: visibility per light"),
         label(np.maximum(debug_difference, difference), "difference (lit x8, visibility x1)")],
    ]
    sheet = np.concatenate([np.concatenate(row, 1) for row in rows], 0)
    Image.fromarray((np.clip(sheet, 0, 1)*255).astype(np.uint8)).save(prefix+"-sheet.png")
    Image.fromarray((np.clip(predicted_debug, 0, 1)*255).astype(np.uint8)).save(prefix+"-predicted-visibility.png")
    Image.fromarray((np.clip(predicted_lit, 0, 1)*255).astype(np.uint8)).save(prefix+"-predicted-lit.png")
    pair = np.concatenate([label(lit*gain, "game, shadows on"), label(predicted_lit*gain, "prediction: ray traced")], 1)
    Image.fromarray((np.clip(pair, 0, 1)*255).astype(np.uint8)).save(prefix+"-pair.png")


if __name__ == "__main__":
    main()
