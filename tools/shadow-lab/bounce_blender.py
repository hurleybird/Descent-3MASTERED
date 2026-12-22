"""The shadow lab's lamp-lit room in Blender (Cycles): what light its walls give one another.

    blender -b -P bounce_blender.py -- <setup.json>

The setup names the scene written by make_level.py, the camera the game
logged, the share of light each face gives back as the game logged it, the
lamp's place and size, and how many times light may bounce. Written beside
the prefix, linear floats, each with the surface's own colour divided out:

    <prefix>-direct.npy    light straight from the lamp
    <prefix>-bounced.npy   light by way of the walls
    <prefix>-place.npy     where in the world each pixel is

Game space is left-handed with y up; Blender's is right-handed with z up, so
y and z are exchanged on the way in.
"""
import bpy, glob, json, os, sys
import numpy as np
from mathutils import Matrix, Vector

setup = json.load(open(sys.argv[sys.argv.index("--")+1]))
lab = json.load(open(setup["scene"]))
def swap(v): return (v[0], v[2], v[1])

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
points, polygons = [], []
for face in lab["faces"]:
    polygons.append(list(range(len(points), len(points)+len(face["corners"]))))
    points += [swap(corner) for corner in face["corners"]]
mesh = bpy.data.meshes.new("lab")
mesh.from_pydata(points, [], polygons)
for index, look in enumerate(setup["looks"]):
    material = bpy.data.materials.new("face%d" % index)
    material.use_nodes = True
    nodes = material.node_tree.nodes
    nodes.clear()
    surface, diffuse = nodes.new("ShaderNodeOutputMaterial"), nodes.new("ShaderNodeBsdfDiffuse")
    diffuse.inputs["Color"].default_value = (*look, 1)
    material.node_tree.links.new(diffuse.outputs[0], surface.inputs["Surface"])
    mesh.materials.append(material)
    mesh.polygons[index].material_index = index
mesh.update()
scene.collection.objects.link(bpy.data.objects.new("lab", mesh))

lamp = bpy.data.lights.new("lamp", "AREA")
lamp.shape, lamp.size, lamp.energy = "SQUARE", setup["lamp_side"], 1000
holder = bpy.data.objects.new("lamp", lamp)  # shines along its own -z, which is down
holder.location = swap(setup["lamp"])
scene.collection.objects.link(holder)

lens = bpy.data.cameras.new("eye")
lens.sensor_fit, lens.sensor_width, lens.lens = "HORIZONTAL", 36, 18*setup["scale"][0]
lens.clip_start, lens.clip_end = .05, 1000
eye = bpy.data.objects.new("eye", lens)
right, up, forward = (Vector(swap(setup[name])) for name in ("right", "up", "forward"))
placement = Matrix((right, up, -forward)).transposed().to_4x4()
placement.translation = Vector(swap(setup["eye"]))
eye.matrix_world = placement
scene.collection.objects.link(eye)
scene.camera = eye

scene.render.engine = "CYCLES"
scene.cycles.device = "CPU"
scene.cycles.samples = setup["samples"]
scene.cycles.max_bounces = scene.cycles.diffuse_bounces = setup["bounces"]
scene.cycles.use_denoising = scene.cycles.use_adaptive_sampling = False
scene.cycles.sample_clamp_indirect = 0
scene.render.resolution_x, scene.render.resolution_y, scene.render.resolution_percentage = setup["width"], setup["height"], 100
layer = bpy.context.view_layer
layer.use_pass_diffuse_direct = layer.use_pass_diffuse_indirect = layer.use_pass_position = True
scene.use_nodes = True
tree = scene.node_tree
tree.nodes.clear()
source = tree.nodes.new("CompositorNodeRLayers")
folder, stem = os.path.split(setup["prefix"])
for name, socket in (("direct", "DiffDir"), ("bounced", "DiffInd"), ("place", "Position")):
    out = tree.nodes.new("CompositorNodeOutputFile")
    out.base_path, out.format.file_format, out.format.color_depth = folder, "OPEN_EXR", "32"
    out.file_slots[0].path = stem+"-"+name+"-"
    tree.links.new(source.outputs[socket], out.inputs[0])
scene.render.filepath = setup["prefix"]+"-whole"
bpy.ops.render.render()
for name in ("direct", "bounced", "place"):
    path = glob.glob(setup["prefix"]+"-"+name+"-*.exr")[0]
    image = bpy.data.images.load(path)
    image.colorspace_settings.name = "Non-Color"
    values = np.empty(image.size[0]*image.size[1]*image.channels, dtype=np.float32)
    image.pixels.foreach_get(values)
    np.save(setup["prefix"]+"-"+name+".npy", values.reshape(image.size[1], image.size[0], image.channels)[::-1, :, :3])
    bpy.data.images.remove(image)
    os.remove(path)
