"""Renders the shadow lab in Blender (Cycles) as a reference that shares no code with the game.

    blender -b -P blender_reference.py -- <setup.json>

The setup names the scene written by make_level.py, the camera the game logged
and the lights, each a sphere of its stated "source" radius (zero: a point).
Written beside the given prefix:

    <prefix>-shadowed<n>.npy    light n alone, direct light only, linear floats
    <prefix>-unshadowed<n>.npy  the same with shadow rays turned off
    <prefix>-picture.png        every light, shadowed, with a little fill

The ratio of the first two is the share of that light reaching each pixel.
"bounces" above zero lets light reflect that many times in the picture.

Game space is left-handed with y up; Blender's is right-handed with z up, so
y and z are exchanged on the way in.
"""
import bpy, json, os, sys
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
mesh.update()
solid = bpy.data.objects.new("lab", mesh)
scene.collection.objects.link(solid)

material = bpy.data.materials.new("plaster")
material.use_nodes = True
nodes, links = material.node_tree.nodes, material.node_tree.links
nodes.clear()
surface = nodes.new("ShaderNodeOutputMaterial")
diffuse = nodes.new("ShaderNodeBsdfDiffuse")
albedo = setup.get("albedo", .6)
diffuse.inputs["Color"].default_value = (albedo, albedo, albedo, 1)
fill = nodes.new("ShaderNodeEmission")
fill.inputs["Color"].default_value = (albedo, albedo, albedo, 1)
both = nodes.new("ShaderNodeAddShader")
links.new(diffuse.outputs[0], both.inputs[0])
links.new(fill.outputs[0], both.inputs[1])
links.new(both.outputs[0], surface.inputs["Surface"])
mesh.materials.append(material)

lamps = []
for light in setup["lights"]:
    lamp = bpy.data.lights.new("light", "POINT")
    lamp.shadow_soft_size = light.get("source", 0)
    lamp.energy = setup.get("energy", 20000)
    lamp.color = light["color"]
    holder = bpy.data.objects.new("light", lamp)
    holder.location = swap(light["position"])
    scene.collection.objects.link(holder)
    lamps.append(holder)

lens = bpy.data.cameras.new("eye")
lens.sensor_fit = "HORIZONTAL"
lens.sensor_width = 36
lens.lens = 18*setup["scale"][0]  # the game's x scale is 1/tan(half the horizontal field)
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
scene.cycles.samples = setup.get("samples", 16)
scene.cycles.max_bounces = 0
scene.cycles.use_denoising = False
scene.cycles.use_adaptive_sampling = False
scene.cycles.sample_clamp_indirect = 0  # bounced light is measured, not tidied
scene.view_settings.view_transform = "Standard"
scene.render.resolution_x, scene.render.resolution_y = setup["width"], setup["height"]
scene.render.resolution_percentage = 100


def render(name, fill_strength, shadows, only=None, measured=False):
    fill.inputs["Strength"].default_value = fill_strength
    solid.visible_shadow = shadows
    for index, holder in enumerate(lamps): holder.hide_render = only is not None and index != only
    scene.render.image_settings.file_format = "OPEN_EXR" if measured else "PNG"
    scene.render.image_settings.color_depth = "32" if measured else "8"
    path = setup["prefix"]+"-"+name+(".exr" if measured else ".png")
    scene.render.filepath = path
    bpy.ops.render.render(write_still=True)
    if measured:
        # Blender reads its own file back; rows run bottom to top.
        image = bpy.data.images.load(path)
        values = np.empty(image.size[0]*image.size[1]*image.channels, dtype=np.float32)
        image.pixels.foreach_get(values)
        np.save(setup["prefix"]+"-"+name+".npy", values.reshape(image.size[1], image.size[0], image.channels)[::-1, :, :3])
        bpy.data.images.remove(image)
        os.remove(path)


if setup.get("measure", True):
    for index in range(len(lamps)):
        render("shadowed%d" % index, 0, True, index, True)
        render("unshadowed%d" % index, 0, False, index, True)
bounces = setup.get("bounces", 0)
if bounces and setup.get("measure_bounce", False):
    # Light that arrives only after reflecting: everything minus the direct part.
    render("direct", 0, True, None, True)
    scene.cycles.max_bounces = scene.cycles.diffuse_bounces = bounces
    render("bounced", 0, True, None, True)
if setup.get("picture", True):
    scene.cycles.max_bounces = scene.cycles.diffuse_bounces = bounces
    scene.cycles.samples = setup.get("picture_samples", scene.cycles.samples)
    for lamp in bpy.data.lights: lamp.energy = setup.get("picture_energy", lamp.energy)
    render("picture", setup.get("fill", .12), True)
