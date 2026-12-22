"""Writes the shadow lab: one sealed, unlit room holding a few plain solids.

Every baked lightmap texel is black, so any light in a frame of this level
comes from a dynamic emitter and any darkness inside an emitter's reach is a
shadow. The same solids are written as triangles for the ray-traced
prediction and the Blender reference, so the game, the prediction and the
reference all describe one scene.

    python make_level.py <output directory> [ambient 0..1] [solids]

Writes shadowlab.d3l, shadowlab.msn and shadowlab.json. Solids is a comma
separated choice of pillar, slab, wall, post and wedge ("none" empties the
room); all five stand when it is left out. A sixth, column, stands only when
it is named: a round column built of twelve flat sides, for how light is
carried round a curve made of faces. Naming "lamp" hangs a white lamp panel
from the middle of the ceiling, and "colours" makes one long wall red and the
other blue and the floor pale: what the walls give one another then shows.
"marked", "plain" and "holes" each stand one and the same broad screen in the
room: in a texture the game marks as able to have holes that has none, in an
ordinary one, and in one that is mostly holes. The first two must cast alike.
"""
import json, math, os, re, struct, sys

VERSION = 132
FF_LIGHTMAP, FF_NOT_SHELL = 0x0001, 0x0800
OBJ_PLAYER = 4
ROOM = ((-20.0, -8.0, -22.0), (20.0, 8.0, 22.0))
TEXTURES = ["CED_Concrete_floor", "CED_Concrete01", "LightGreyMetalPanels", "RedBase", "BlueBase", "WhiteConII", "CED White Lamp", "AdvEnergyBar"]
FLOOR, WALL, SOLID, RED, BLUE, PALE, LAMP, HOLES = range(8)
LAMP_MULTIPLE = 12  # a lamp face shines with a quarter of this times its texture's light


def sub(a, b): return (a[0]-b[0], a[1]-b[1], a[2]-b[2])
def cross(a, b): return (a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0])
def dot(a, b): return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]


class Scene:
    def __init__(self):
        self.faces = []  # (corners, normal, texture, flags, name)

    def face(self, corners, normal, texture, flags, name):
        # The loader takes a face's normal from its first three corners.
        if dot(cross(sub(corners[1], corners[0]), sub(corners[2], corners[1])), normal) < 0:
            corners = corners[::-1]
        self.faces.append((corners, normal, texture, flags, name))

    def box(self, low, high, name, inward=False, skip=(), textures=None):
        (x0, y0, z0), (x1, y1, z1) = low, high
        sides = {
            "-x": ([(x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0)], (-1, 0, 0)),
            "+x": ([(x1, y0, z0), (x1, y0, z1), (x1, y1, z1), (x1, y1, z0)], (1, 0, 0)),
            "-y": ([(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)], (0, -1, 0)),
            "+y": ([(x0, y1, z0), (x1, y1, z0), (x1, y1, z1), (x0, y1, z1)], (0, 1, 0)),
            "-z": ([(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0)], (0, 0, -1)),
            "+z": ([(x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)], (0, 0, 1)),
        }
        for side, (corners, normal) in sides.items():
            if side in skip: continue
            if inward: normal = tuple(-c for c in normal)
            texture = textures[side] if textures else SOLID
            self.face(corners, normal, texture, 0 if inward else FF_NOT_SHELL, name+side)

    def prism(self, outline, y0, y1, name):
        # A solid standing on the floor with an arbitrary convex outline in x,z.
        centre = (sum(p[0] for p in outline)/len(outline), sum(p[1] for p in outline)/len(outline))
        for i, a in enumerate(outline):
            b = outline[(i+1) % len(outline)]
            normal = (b[1]-a[1], 0, a[0]-b[0])
            if normal[0]*((a[0]+b[0])/2-centre[0])+normal[2]*((a[1]+b[1])/2-centre[1]) < 0:
                normal = tuple(-c for c in normal)
            self.face([(a[0], y0, a[1]), (b[0], y0, b[1]), (b[0], y1, b[1]), (a[0], y1, a[1])],
                      normal, SOLID, FF_NOT_SHELL, "%s.side%d" % (name, i))
        self.face([(p[0], y1, p[1]) for p in outline], (0, 1, 0), SOLID, FF_NOT_SHELL, name+".top")


def build(keep=None):
    scene = Scene()
    low, high = ROOM
    coloured = keep is not None and "colours" in keep
    scene.box(low, high, "room", inward=True,
              textures={"-y": PALE if coloured else FLOOR, "+y": PALE if coloured else WALL, "-x": RED if coloured else WALL,
                        "+x": BLUE if coloured else WALL, "-z": WALL, "+z": WALL})
    if keep is not None and "lamp" in keep:
        y = high[1]-.05
        scene.face([(-1.5, y, -1.5), (1.5, y, -1.5), (1.5, y, 1.5), (-1.5, y, 1.5)], (0, -1, 0), LAMP, FF_NOT_SHELL, "lamp")
    floor, ceiling = low[1], high[1]
    scene.box((-11, floor, 3), (-8, ceiling, 6), "pillar", skip=("-y", "+y"))
    scene.box((3, 0, 2), (11, 1, 8), "slab")
    scene.box((-4, floor, 10), (2, -4, 11), "wall", skip=("-y",))
    scene.box((5.6, floor, -4), (6.2, -1, -3.4), "post", skip=("-y",))
    scene.prism([(-4.5, -3.0), (-1.0, -5.0), (-2.0, 0.5)], floor, -3, "wedge")
    for name, texture in (("marked", RED), ("plain", SOLID), ("holes", HOLES)):
        if keep is not None and name in keep:
            scene.box((-9, floor, 5), (9, 3, 5.5), name, skip=("-y",), textures=dict.fromkeys(("-x", "+x", "+y", "-z", "+z"), texture))
    if keep is not None and "column" in keep:
        scene.prism([(3*math.cos(math.radians(30*side+15)), -2+3*math.sin(math.radians(30*side+15))) for side in range(12)],
                    floor, -1, "column")
    if keep is not None:
        scene.faces = [face for face in scene.faces if re.match("[a-z]+", face[4]).group(0) in keep | {"room"}]
    return scene


def text(value): return value.encode("ascii")+b"\0"
def vector(v): return struct.pack("<3f", *v)


def chunk(name, body):
    body += b"\0"*(-(len(body)+4) % 4)
    return name+struct.pack("<i", len(body)+4)+body


def level(scene, ambient=0.0):
    faces = scene.faces
    # One lightmap of a single value (black unless a demonstration asks for a faint grey), and one placement of it per face.
    side = 8
    grey = max(0, min(31, round(ambient*31)))
    texel = 0x8000 | grey << 10 | grey << 5 | grey
    maps = struct.pack("<i", 1)+struct.pack("<hhB", side, side, 0)+struct.pack("<%dH" % (side*side), *([texel]*(side*side)))
    maps += struct.pack("<i", len(faces))
    for corners, normal, _, _, _ in faces:
        length = dot(normal, normal)**.5
        maps += struct.pack("<hhhBhhBB", 0, side, side, 0, 0, 0, 1, 1)+vector(corners[0])+vector(tuple(c/length for c in normal))

    room = struct.pack("<iii", sum(len(f[0]) for f in faces), len(faces), 0)+text("lab")+vector((0, 3, -14))
    for corners, _, _, _, _ in faces:
        for corner in corners: room += vector(corner)
    first = 0
    for index, (corners, normal, texture, flags, _) in enumerate(faces):
        count = len(corners)
        room += struct.pack("<B", count)+struct.pack("<%dh" % count, *range(first, first+count))
        # Texture coordinates from the two axes the face spans most.
        axes = sorted(range(3), key=lambda axis: abs(normal[axis]))[:2]
        for corner in corners:
            room += struct.pack("<ffB", corner[min(axes)]/8, corner[max(axes)]/8, 255)
        room += struct.pack("<hBh", flags | FF_LIGHTMAP, 0xff, texture)
        room += struct.pack("<H", index)
        for corner in range(count):
            room += struct.pack("<ff", (.25, .75, .75, .25)[corner % 4], (.25, .25, .75, .75)[corner % 4])
        room += struct.pack("<BB", LAMP_MULTIPLE if texture == LAMP else 4, 0)
        first += count
    room += struct.pack("<iBBh", 0, 0, 0, -1)       # flags, pulse time and offset, mirror face
    room += struct.pack("<B", 0)                    # no volume lights
    room += struct.pack("<4f", 100, 0, 0, 0)        # fog depth and colour (unused: the room is not fogged)
    room += text("")+struct.pack("<B", 0)           # ambient sound, reverb
    room += struct.pack("<fB", 0, 0)                # damage
    rooms = struct.pack("<5i", 1, sum(len(f[0]) for f in faces), len(faces), sum(len(f[0]) for f in faces), 0)
    rooms += struct.pack("<h", 0)+room

    start = struct.pack("<iBh", 0x800, OBJ_PLAYER, 0)+text("")+struct.pack("<ii", 0, 0)
    start += vector((0, 0, -18))+struct.pack("<9f", 1, 0, 0, 0, 1, 0, 0, 0, 1)
    start += struct.pack("<bBBf", -1, 0, 0, 0)+struct.pack("<BBB", 0, 0, 0)

    names = struct.pack("<i", len(TEXTURES))+b"".join(text(name) for name in TEXTURES)
    info = text("Shadow Lab")+text("")+text("")+text("Unlit room for dynamic shadow verification")
    info += struct.pack("<fiif", -32.2, 0, 0, 0)

    data = b"D3LV"+struct.pack("<i", VERSION)
    data += chunk(b"NLMP", maps)
    data += chunk(b"PSTR", struct.pack("<hi", 1, 0))
    data += chunk(b"TXNM", names)
    data += chunk(b"ROOM", rooms)
    data += chunk(b"OBJS", struct.pack("<i", 1)+start)
    data += chunk(b"INFO", info)
    return data


def triangles(scene):
    result = []
    for corners, normal, _, _, name in scene.faces:
        for i in range(1, len(corners)-1):
            result.append({"face": name, "points": [corners[0], corners[i], corners[i+1]], "normal": normal})
    return result


def main():
    target = sys.argv[1]
    os.makedirs(target, exist_ok=True)
    scene = build(set(sys.argv[3].split(",")) if len(sys.argv) > 3 else None)
    ambient = float(sys.argv[2]) if len(sys.argv) > 2 else 0.0
    with open(os.path.join(target, "shadowlab.d3l"), "wb") as out: out.write(level(scene, ambient))
    with open(os.path.join(target, "shadowlab.msn"), "w", newline="\r\n") as out:
        out.write("NAME Shadow Lab\nAUTHOR renderer verification\nNUMLEVELS 1\nLEVEL 1\nMINE shadowlab.d3l\n")
    with open(os.path.join(target, "shadowlab.json"), "w") as out:
        json.dump({"room": ROOM, "faces": [{"name": f[4], "corners": f[0], "normal": f[1], "shell": not f[3], "texture": TEXTURES[f[2]]} for f in scene.faces],
                   "triangles": triangles(scene)}, out)
    print("faces=%d triangles=%d" % (len(scene.faces), len(triangles(scene))))


if __name__ == "__main__":
    main()
