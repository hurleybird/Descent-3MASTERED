// Descent 3MASTERED - GPL-3.0-or-later
#include "gl_local.h"
#include "gl_readback.h"
#include "SceneView.h"
#include "SceneCompositing.h"
#include "SceneGeometry.h"
#include "SceneLighting.h"
#include "SceneImages.h"
#include "SceneTerrain.h"
#include "SceneFog.h"
#include "SceneFogShaders.h"
#include "SceneDisplayFog.h"
#include "SceneMotion.h"
#include "SceneRasterTrail.h"
#include "SceneDeformation.h"
#include "gameloop.h"
#include "args.h"
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <string>
#include <set>
#include <algorithm>
#include <tuple>
extern int Last_texel_unit_set;

namespace {
constexpr size_t SceneDrawRecordWords = 100;
bool DisplayFogRequested() {
    static const bool requested=FindArg("-scene-display-fog")!=0;
    return requested;
}
bool SceneInlineLightsEnabled() {
    static const bool enabled = !FindArg("-scene-indirect-light-indices-reference");
    return enabled;
}
constexpr size_t SceneLightRecordBytes = 16*sizeof(float);
// How many lights a constant block holds: 256 on any card, and four times that where the card takes the larger block, as
// nearly all do. Every lamp within reach is a light, so a hall can pass 256; a level that passes what the block holds is
// lit by other programs, and the change from one set to the other must not come up in the middle of a flight.
size_t SceneUniformLightCapacity() {
    static const size_t capacity = [] {
        GLint bytes = 0; glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE,&bytes);
        const size_t most = FindArg("-capture-frame") && FindArg("-scene-small-light-block-reference") ? 256 : 1024;
        return std::max(size_t(256),std::min(size_t(std::max(bytes,0))/SceneLightRecordBytes,most));
    }();
    return capacity;
}
size_t SceneUniformLightBytes() { return SceneUniformLightCapacity()*SceneLightRecordBytes; }
int SceneFogGroupRows() {
    return FindArg("-scene-fog-row-group-reference") ? 1 : SceneFogFieldRows;
}
constexpr int FogDepthSlices(bool scalar) { return scalar ? SceneFogFieldSlices/2 : SceneFogFieldSlices; }
bool SceneFogFieldEnabled(const d3scene::Camera& camera) {
    const bool exact = FindArg("-scene-fog-exact") != 0;
    const bool field = FindArg("-scene-fog-field") != 0;
    if (exact && field) Error("Choose only one scene fog reference mode");
    const bool supported = (RendererOpenGLMajorVersion > 4 ||
        (RendererOpenGLMajorVersion == 4 && RendererOpenGLMinorVersion >= 3)) &&
        glDispatchCompute && glBindImageTexture && glMemoryBarrier;
    const auto request = exact ? d3scene::FogIntegrationMode::Exact :
        (field ? d3scene::FogIntegrationMode::Field : d3scene::FogIntegrationMode::Automatic);
    return d3scene::chooseFogIntegration(request,supported,camera.projection.orthographic_depth_scale != 0) ==
        d3scene::FogIntegrationMode::Field;
}
const std::string& FogFieldDefinitions() {
    static const std::string text="\n#define SCENE_FOG_TILE_SIDE "+std::to_string(d3scene::FogFieldTileSide)+
        "\n#define SCENE_FOG_HEADER_WORDS "+std::to_string(d3scene::FogFieldHeaderWords)+
        "\n#define SCENE_FOG_TRIANGLE_WORDS "+std::to_string(d3scene::FogFieldTriangleWords)+"\n";
    return text;
}
static_assert(static_cast<int>(d3scene::OcclusionClass::Default) == RENDERER_AO_CLASS_DEFAULT &&
    static_cast<int>(d3scene::OcclusionClass::Terrain) == RENDERER_AO_CLASS_TERRAIN &&
    static_cast<int>(d3scene::OcclusionClass::Model) == RENDERER_AO_CLASS_POLYOBJECT &&
    static_cast<int>(d3scene::OcclusionClass::MineRock) == RENDERER_AO_CLASS_MINE_ROCK &&
    static_cast<int>(d3scene::OcclusionClass::Mine) == RENDERER_AO_CLASS_MINE,"Canvas AO class adapter differs from scene contract");
const char* SceneLightingShader = R"GLSL(#version 330 core
layout(std140) uniform SceneViewBlock { vec4 view_params[16]; uvec4 deformer_keys; ivec4 view_options; };
#define eye (view_params[0].xyz)
#define near_distance (view_params[0].w)
#define camera_right (view_params[1].xyz)
#define orthographic_depth_scale (view_params[1].w)
#define camera_up (view_params[2].xyz)
#define camera_forward (view_params[3].xyz)
#define world_clip_plane (view_params[4])
#define fog_path_plane (view_params[5])
#define projection (view_params[6])
#define raster_pixel_scale (view_params[7].xy)
#define scene_raster_extent (view_params[7].zw)
#define previous_view_projection mat4(view_params[8],view_params[9],view_params[10],view_params[11])
#define exterior_fog_color (view_params[12].xyz)
#define exterior_fog_range (view_params[13].xy)
#define current_deformation (view_params[14].xyz)
#define previous_deformation (view_params[15].xyz)
#define lighting_per_pixel (view_options.x)
#define fog_volume_count (view_options.y)
#define fog_volume_offset (view_options.z)
layout(std140) uniform SceneDrawBlock { vec4 draw_params[23]; uvec4 draw_identity; ivec4 draw_light_indices; };
#define model_position (draw_params[0].xyz)
#define effect_depth_offset (draw_params[0].w)
#define model_right (draw_params[1].xyz)
#define use_instance_positions (int(draw_params[1].w))
#define model_up (draw_params[2].xyz)
#define instance_position_offset (int(draw_params[2].w))
#define model_forward (draw_params[3].xyz)
#define use_instance_uvs (int(draw_params[3].w))
#define previous_position (draw_params[4].xyz)
#define instance_uv_offset (int(draw_params[4].w))
#define previous_right (draw_params[5].xyz)
#define use_texture_uvs (int(draw_params[5].w))
#define previous_up (draw_params[6].xyz)
#define texture_uv_offset (int(draw_params[6].w))
#define previous_forward (draw_params[7].xyz)
#define use_reflection_normals (int(draw_params[7].w))
#define ambient_color (draw_params[8].xyz)
#define reflection_normal_offset (int(draw_params[8].w))
#define ambient_direction (draw_params[9].xyz)
#define use_reflection_field (int(draw_params[9].w))
#define base_color (draw_params[10].xyz)
#define reflection_field_offset (int(draw_params[10].w))
#define color_modulation (draw_params[11].xyz)
#define directional_ambient (int(draw_params[11].w))
#define raster_stripe (draw_params[12].xyz)
#define material_alpha (draw_params[12].w)
#define specular_response (draw_params[13].xyzw)
#define texture_scale (draw_params[14].xy)
#define texture_offset (draw_params[14].zw)
#define light_scale (draw_params[15].xy)
#define influence_offset (int(draw_params[15].z))
#define influence_count (int(draw_params[15].w))
#define static_specular_strength (draw_params[16].x)
#define lighting_modulation (draw_params[16].y)
#define occlusion_class (draw_params[16].z)
#define soft_depth_range (draw_params[16].w)
#if SCENE_UNLIT_PASS
#define unlit 1
#else
#define unlit (int(draw_params[17].x))
#endif
#define fog_enabled (int(draw_params[17].y))
#define fog_additive (int(draw_params[17].z) == 1 ? 1 : 0)
#define premultiplied_material (int(draw_params[17].z) == 2)
#define multiply_material (int(draw_params[17].w))
#define fog_exterior (int(draw_params[18].x))
#define use_texture (int(draw_params[18].y))
#define use_lightmap (int(draw_params[18].z))
#define use_texture_alpha (int(draw_params[18].w))
#define alpha_cutoff (draw_params[19].x)
#define reflection_offset (int(draw_params[19].y))
#define reflection_count (int(draw_params[19].z))
#define planar_material (int(draw_params[19].w))
#define planar_image (int(draw_params[20].x))
#define raster_stroke_side (draw_params[20].yz)
#define raster_stroke_width (draw_params[20].w)
#define motion_identity (draw_identity.x)
#define motion_valid (int(draw_identity.y&1u))
#define polygon_light_table (int(draw_identity.z))
#define deformation_response (draw_params[21].xy)
#define trail_reference_length (draw_params[21].z)
#define raster_trail (draw_params[22])
// A trail's length is stated only for what leaves one. A room leaves none,
// and in the same place says where its faces' patches of the kept lamp light
// start in the table of them, plus one.
#define lamp_kept_table (raster_trail.y > 0.0 ? 0 : int(draw_params[21].z))
#define deformation_identity (draw_identity.w)
uniform samplerBuffer scene_lights;
#if SCENE_UNIFORM_LIGHT_STORAGE
layout(std140) uniform SceneLightBlock { vec4 uniform_light_records[SCENE_UNIFORM_LIGHT_RECORDS]; };
vec4 sceneLight(int index) { return uniform_light_records[index]; }
#else
vec4 sceneLight(int index) { return texelFetch(scene_lights,index); }
#endif
uniform isamplerBuffer scene_influences;
// Not zero where the level's lamps are left out of something that shows by
// its baked light, which already holds theirs: above nothing, of the whole
// view; below it, of what is outdoors only, which keeps its baked light
// until there is a sun to light it. Its size is one more than the record
// the lamps start at; they close the table and every face's list.
uniform float scene_lamps_off;
// What is outdoors says so in the half its receiving code carries.
bool sceneOutdoors() { return fract(draw_params[21].w) != 0.0; }
// The record at which this draw's emitters end.
int sceneLampsFrom() {
    if (scene_lamps_off > 0.0 || (scene_lamps_off < 0.0 && sceneOutdoors())) return int(abs(scene_lamps_off))-1;
    return 2147483647;
}
#if SCENE_SHADOW_RECEIVER || SCENE_COCKPIT
// Where the level's lamps light, light adds up as light does, and is shown as
// a screen shows it: by about its square root. That is what the baked light
// was, too: over the retail levels it goes as the root of what the lamps give,
// so shown straight they leave everything dim black. The size of this is one
// more than the record the lamps start at; below nothing it is for what is
// indoors only; nothing shows light straight, cut off at full. The ship's
// beam, weapon fire, the light a panel was given and the rest are as they are
// to show already: it is the squares of what each shows that add up, so one
// that lights alone looks as it always did, and none ever darkens another.
uniform float scene_light_response;
// One where this face is itself a lit panel (trial).
float scene_panel = 0.0;
bool sceneLightResponds() { return scene_light_response > 0.0 || (scene_light_response < 0.0 && !sceneOutdoors()); }
float sceneLightShown(float light) { return SCENE_LIGHT_EXPOSURE*(sqrt(light+SCENE_LIGHT_TOE)-sqrt(SCENE_LIGHT_TOE)); }
// The lamps' whole colour goes by its brightest part, so that they keep their own.
vec3 sceneLampsShown(vec3 light) {
    float most = max(light.r,max(light.g,light.b));
    return most > 0.0 ? light*(sceneLightShown(most)/most) : vec3(0.0);
}
// What is past the knee closes in on full instead of being cut off there, hue
// and all, and what it was past it by turns it toward white, as a light too
// bright to look at is. What gives light itself is left as bright as it was
// made, up to full.
vec3 sceneLightRounded(vec3 color) {
    float most = max(color.r,max(color.g,color.b));
    float knee = scene_panel != 0.0 ? 1.0 : SCENE_LIGHT_KNEE;
    if (most <= knee) return color;
    float shown = knee < 1.0 ? 1.0-(1.0-knee)*exp((knee-most)/(1.0-knee)) : 1.0;
    return mix(vec3(shown),color*(shown/most),1.0/(1.0+SCENE_LIGHT_SPILL*(most-shown)));
}
#endif
int sceneInfluenceLight(ivec2 influences,int index) {
#if SCENE_INLINE_LIGHTS
    if(polygon_light_table==0 && influences.y<=4) return draw_light_indices[index]*4;
#endif
    return texelFetch(scene_influences,influences.x+index).r*4;
}

// What an emitter gives a point before the surface there is asked which way
// it faces. The parts of the emitter's record read on the way are handed back,
// so that whatever is asked of it afterwards reads none of them again: its
// place and reach, its colour and falloff, and its traits (whether it shines
// one way, its size, its highlight's strength, its map).
float sceneEmitterAttenuation(int light,vec3 world_position,out vec3 incident,
    out vec4 position_radius,out vec4 color_falloff,out vec4 traits) {
    color_falloff = vec4(0); traits = vec4(0);
    position_radius = sceneLight(light);
    vec3 delta = world_position-position_radius.xyz;
    float distance = length(delta);
    incident = distance > .000001 ? delta/distance : vec3(0);
    // Most of a face's emitters do not reach any one point of it: no more of such a one's record is read.
    if (distance >= position_radius.w) return 0;
    color_falloff = sceneLight(light+1);
    float attenuation;
    if (color_falloff.w < 0.0) {
        if (light >= sceneLampsFrom()) return 0;
        // A lit panel, its area carried as a falloff below nothing. What it
        // gives a point thins as area/(pi*distance^2+area), which is a matte
        // disc's light and stays finite at the panel; it is eased to nothing
        // over the last of its reach.
        float part = distance/position_radius.w;
        part *= part; part = 1.0-part*part;
        attenuation = -color_falloff.w/(3.14159265*distance*distance-color_falloff.w)*part*part;
    } else attenuation = pow(1.0-distance/position_radius.w,color_falloff.w);
    traits = sceneLight(light+3);
    if (traits.x != 0) {
        vec4 direction_cone = sceneLight(light+2);
        float cone = distance > .000001 ? dot(incident,direction_cone.xyz) : 1.0;
        attenuation *= max(0.0,(cone-direction_cone.w)/max(.000001,1.0-direction_cone.w));
    }
    return attenuation;
}
)GLSL" R"GLSL(#if SCENE_SHADOW_RECEIVER
// A shadowed emitter's record carries slot+1, plus half its fade weight, in
// its spare component. A slot is a cube around the emitter: six layers.
uniform sampler2DArrayShadow scene_shadow_maps;
uniform sampler2DArray scene_shadow_depths;  // the same maps, read as stored depth
// Scales every emitter's size for its shadows' edges: at zero each is a point.
uniform float scene_shadow_softness;
// How an emitter's light falls off as a surface turns from it. At zero it
// does not, which is the game's own rule: a face turned a hair toward an
// emitter is lit in full, its neighbour turned a hair away not at all, and
// the edge between them shows as a step. Otherwise this is the power p in
// 1-(1-cosine)^p: at 1 the cosine itself, as light falls on a matte surface.
uniform float scene_light_facing;
// One when that angle is taken from each flat face's own plane, so that the
// light steps at the edges of a rounded surface's faces; zero when it is
// taken from the direction the surface carries, which turns across them.
uniform float scene_light_faceted;
// Points of a unit disc: x and y, then the distance from the centre.
// Each holds two sets: the full one, then one of half as many for an emitter that gives a point little.
const vec3 scene_shadow_search[SCENE_SHADOW_SEARCH+SCENE_SHADOW_SEARCH_FEW] =
    vec3[SCENE_SHADOW_SEARCH+SCENE_SHADOW_SEARCH_FEW](SCENE_SHADOW_SEARCH_POINTS,SCENE_SHADOW_SEARCH_FEW_POINTS);
const vec3 scene_shadow_taps[SCENE_SHADOW_TAPS+SCENE_SHADOW_TAPS_FEW] =
    vec3[SCENE_SHADOW_TAPS+SCENE_SHADOW_TAPS_FEW](SCENE_SHADOW_TAPS_POINTS,SCENE_SHADOW_TAPS_FEW_POINTS);
vec3 scene_shadow_normal;    // unit geometric normal of this fragment's triangle, toward the viewer
vec3 scene_shading_normal;   // unit direction the surface is taken to face here, on the same side
#if SCENE_SHADING_DEBUG == 4
vec3 scene_facing_trace = vec3(0.0);
#endif
#if SCENE_SHADING_DEBUG == 7 || SCENE_SHADING_DEBUG == 8
vec3 scene_count_trace = vec3(0.0);
#endif
#if SCENE_SHADING_DEBUG == 9 || SCENE_SHADING_DEBUG == 10
vec3 scene_mover_trace = vec3(0.0);
#endif
vec3 scene_shadow_position;  // this fragment's place in the world, inside its own triangle
// The same for every emitter of a fragment, and set before they are gone
// over: the maps' side in texels, and the turn the fragment gives a sized
// emitter's pattern of directions. The pattern turns from pixel to pixel: a
// fixed one shows as bands.
float scene_shadow_side = 1.0;
vec4 scene_shadow_spin = vec4(1.0,0.0,0.0,1.0);
// Where the level's lamps' light on the mine's own surfaces is kept rather
// than worked out for each pixel, one more than the record the lamps start
// at; otherwise nothing. A face with a patch of the sheets reads its lamps'
// light there, and goes over none of them but for their highlights.
uniform float scene_lamps_kept;
uniform sampler2DArray scene_lamp_cache;
uniform samplerBuffer scene_lamp_faces;
int scene_lamp_face = -1;  // the record of this fragment's face's patch, where it has one; below that, where a moving thing's bounced light stands
// What the mine's surfaces give one another of that light, on a grid far
// coarser than the sheets, and not in what they hold. One where it is shown.
uniform sampler2D scene_lamp_bounce;
uniform float scene_lamp_bounced;
vec3 scene_bounced = vec3(0.0);
vec3 sceneLampsKept(vec4 origin) {
    vec4 across = texelFetch(scene_lamp_faces,scene_lamp_face+1), up = texelFetch(scene_lamp_faces,scene_lamp_face+2);
    vec3 from = scene_shadow_position-origin.xyz;
    vec2 at = vec2(dot(from,across.xyz)+across.w,dot(from,up.xyz)+up.w);
    if (scene_lamp_bounced != 0.0) {
        vec4 grid = texelFetch(scene_lamp_faces,scene_lamp_face+3);
        scene_bounced = textureLod(scene_lamp_bounce,at*grid.xy+grid.zw,0.0).rgb;
    }
    vec4 kept = texture(scene_lamp_cache,vec3(at,origin.w));
    // A texel that holds nothing counts for nothing in what is read between texels. Light taken out again can leave a hair less than none.
    return kept.a > 0.0 ? max(kept.rgb/kept.a,vec3(0.0)) : vec3(0.0);
}
#if SCENE_SHADOW_DEBUG
// Inspection view: red, green and blue are the visibility of the emitters in
// slots 0, 1 and 2; any further slot dims all three.
vec3 scene_shadow_trace = vec3(1.0);
float sceneShadowTrace(float code,float visible) {
    int slot = int(code)-1;
    if (slot < 3) scene_shadow_trace[slot] = min(scene_shadow_trace[slot],visible);
    else scene_shadow_trace *= .5+.5*visible;
    return visible;
}
#else
#define sceneShadowTrace(code,visible) (visible)
#endif
// The cube face a direction from the emitter falls in: map coordinate, face,
// and the direction's extent along that face's axis.
vec4 sceneShadowFace(vec3 d) {
    vec3 a = abs(d);
    float major = max(a.x,max(a.y,a.z));
    float face; vec2 st;
    if (a.x >= a.y && a.x >= a.z) { face = d.x > 0.0 ? 0.0 : 1.0; st = vec2(d.x > 0.0 ? -d.z : d.z,-d.y); }
    else if (a.y >= a.z) { face = d.y > 0.0 ? 2.0 : 3.0; st = vec2(d.x,d.y > 0.0 ? d.z : -d.z); }
    else { face = d.z > 0.0 ? 4.0 : 5.0; st = vec2(d.z > 0.0 ? d.x : -d.x,-d.y); }
    return vec4(st/(major*SCENE_SHADOW_SPREAD)*.5+.5,face,major);
}
// A direction from the emitter, and a surface's own, as that face sees them: to its right, down it, and along its axis.
void sceneShadowSeen(vec3 d,vec3 normal,out float face,out vec3 seen,out vec3 faced) {
    vec3 a = abs(d);
    if (a.x >= a.y && a.x >= a.z) {
        float s = d.x > 0.0 ? 1.0 : -1.0; face = d.x > 0.0 ? 0.0 : 1.0;
        seen = vec3(-s*d.z,-d.y,a.x); faced = vec3(-s*normal.z,-normal.y,s*normal.x);
    } else if (a.y >= a.z) {
        float s = d.y > 0.0 ? 1.0 : -1.0; face = d.y > 0.0 ? 2.0 : 3.0;
        seen = vec3(d.x,s*d.z,a.y); faced = vec3(normal.x,s*normal.z,s*normal.y);
    } else {
        float s = d.z > 0.0 ? 1.0 : -1.0; face = d.z > 0.0 ? 4.0 : 5.0;
        seen = vec3(s*d.x,-d.y,a.z); faced = vec3(s*normal.x,-normal.y,s*normal.z);
    }
}
float sceneShadowDepth(float major,float reach) {
    return .5*((reach+SCENE_SHADOW_NEAR)-2.0*reach*SCENE_SHADOW_NEAR/max(major,1.e-6))/(reach-SCENE_SHADOW_NEAR)+.5;
}
// The share of an emitter's light a surface takes for the angle it is met at.
// An emitter is a ball of some size, and is never taken to stand nearer a
// surface than that: one lying on a wall, or sunk a little into it, lights
// the wall as one resting against it would. A body is lit from within by
// what it carries, so which side of its faces the emitter is on is not asked.
// A sprite has no facing.
float sceneEmitterFacing(vec4 position_radius,vec4 traits) {
    float receiver = floor(draw_params[21].w);
    if (scene_light_facing <= 0.0 || receiver == 0.0 || receiver == 2.0) return 1.0;
    vec3 p = scene_shadow_position-position_radius.xyz;
    // Whether the emitter stands behind the face is asked of the face's own
    // plane, as its shadow is; the angle its light arrives at is asked of the
    // direction the surface carries, which does not step from face to face.
    if (receiver != 3.0 && -dot(scene_shadow_normal,p) < -SCENE_SHADOW_EMBEDDED) return 0.0;
    float height = -dot(scene_shading_normal,p);
    if (receiver == 3.0) height = abs(height);
    float lifted = max(height,traits.y);
    float cosine = lifted*inversesqrt(max(max(dot(p,p)-height*height,0.0)+lifted*lifted,1.e-12));
    return 1.0-pow(1.0-clamp(cosine,0.0,1.0),scene_light_facing);
}
)GLSL" R"GLSL(// The weight is what the emitter would give this point unshadowed, as a share
// of full display brightness. A shadow can show no more than that, so the
// less it is, the fewer reads of the map are spent on the shadow's edge.
float sceneEmitterVisibility(vec4 position_radius,vec4 traits,float weight) {
    float code = traits.w;
    float receiver = floor(draw_params[21].w);
    if (code < 1.0 || receiver == 0.0) return 1.0;
    float strength = min(1.0,fract(code)*2.0);
    // No emitter is set apart by where it stands: one at this view's own eye,
    // as the ship's beam is, is asked of its map like any other.
    vec3 p = scene_shadow_position-position_radius.xyz;
    float side = scene_shadow_side;
    vec3 a = abs(p);
    // World size of one shadow texel at this receiver, per unit of depth.
    float texel = 2.0*SCENE_SHADOW_SPREAD/side;
    float source = traits.y*scene_shadow_softness;
    // An emitter that gives this point very little is asked once, as a point
    // of light: its shadow's edge is then as wide as the map's own grain,
    // and too faint for that to show.
    bool once = weight < SCENE_SHADOW_DIM;
    if (once) source = 0.0;
    float clearance = texel*(source > 0.0 || once ? SCENE_SHADOW_SOFT_BIAS_TEXELS : SCENE_SHADOW_BIAS_TEXELS);
    if (receiver != 2.0) {
        // The mine's own surfaces are sealed: seen from this side, a wall with
        // the emitter behind its plane is hidden from it. The map cannot be
        // asked, because beside the edge where such a wall meets a lit one the
        // two lie closer together than the map resolves. An emitter lying in
        // the wall itself, as a blast or a resting flare does, still lights it.
        // A body is not held to this: the emitter it carries sits inside it,
        // behind every one of its faces, and lights them all the same.
        if (receiver == 1.0 && dot(scene_shadow_normal,p) > SCENE_SHADOW_EMBEDDED)
            return sceneShadowTrace(code,1.0-strength);
        // Compare from a point stepped off the surface, toward this view, by
        // the filter's reach. Depth across one texel of a plane changes
        // without bound as the light grazes it; a step along the normal clears
        // the plane at any angle, where a depth offset alone cannot. A face
        // turned away from the emitter steps away from it, behind whatever
        // lit front stands before it.
        p += scene_shadow_normal*(max(a.x,max(a.y,a.z))*clearance);
    } else {
        // Camera-facing sprites have no plane; step toward the emitter.
        p *= 1.0-clearance;
    }
    float reach = position_radius.w;
    float first = (floor(code)-1.0)*6.0;
    if (source > 0.0) {
        // An emitter of some size. Seen from this point it is a disc, and
        // whatever stands inside the cone from this point to that disc hides
        // part of it. The map holds what the disc's centre sees in each
        // direction, so a direction a little aside from this one answers for
        // a part of the disc a little aside the other way: by how much
        // depends on where along the cone the caster stands. A caster a
        // fraction z of the way here from the emitter, seen aside by tangent
        // t, covers the disc at t*z*range/(range-z) from its centre. First
        // find how far in front the casters stand, then test across the
        // directions that casters at that distance could hide the disc from.
        //
        // The cone is also the test for what counts as a caster. A wall that
        // meets this surface at a crease, or the lit side of a post standing
        // on it, is nearer the emitter than this surface carried on beyond
        // the crease, yet stands outside the cone and hides nothing: only
        // what is nearer than the cone's own edge in a direction counts.
        //
        // All of this is worked out on the one face of the emitter's cube the
        // point is seen in. There one over the distance along the face's axis
        // goes evenly across a flat surface, and so does stored depth: what a
        // neighbouring direction is to be compared with is a sum of two
        // products, whichever way the surface lies, and never a division.
        float face; vec3 seen, faced;
        sceneShadowSeen(p,scene_shadow_normal,face,seen,faced);
        float near = 1.0/seen.z;                 // one over the distance, here
        vec2 here = seen.xy*near;                // this direction, as tangents on the face
        float stretch = 1.0+dot(here,here), longer = sqrt(stretch), range = seen.z*longer;
        vec2 rounded = here*(near/stretch);      // how that goes across the face at one distance from the emitter
        // Each neighbouring direction is followed to this surface's own plane
        // and compared there. Compared at this point's distance instead, a
        // tilted surface would find half of its own neighbourhood in front.
        float plane = dot(scene_shadow_normal,p);
        vec2 along = receiver != 2.0 && abs(plane) > .02*range ? faced.xy/plane : rounded;
        // The fragment's own turn of the pattern, as a disc seen on the face: longer the way that leads from its middle.
        vec2 across = longer*(scene_shadow_spin.xy+here*(dot(here,scene_shadow_spin.xy)/(1.0+longer)));
        vec2 upward = longer*(scene_shadow_spin.zw+here*(dot(here,scene_shadow_spin.zw)/(1.0+longer)));
        float deep = reach*SCENE_SHADOW_NEAR/(reach-SCENE_SHADOW_NEAR), far_off = .5*(reach+SCENE_SHADOW_NEAR)/(reach-SCENE_SHADOW_NEAR)+.5;
        // Within two texels of this direction the map cannot tell directions
        // apart, and the cone's edge is taken to start there.
        float core = 2.0*texel;
        float narrow = range/(source*SCENE_SHADOW_SLACK);
        // Casters nearer the emitter than one unit are taken as one unit away.
        float cone = clamp(source*(1.0-1.0/range),core,SCENE_SHADOW_CONE);
        // One that gives it little is asked in half as many directions, from
        // sets made for that count: what is lost is evenness in a penumbra
        // too faint to show it.
        int search_from = 0, search_to = SCENE_SHADOW_SEARCH, taps_from = 0, taps_to = SCENE_SHADOW_TAPS;
        if (weight < SCENE_SHADOW_MID) {
            search_from = search_to; search_to += SCENE_SHADOW_SEARCH_FEW;
            taps_from = taps_to; taps_to += SCENE_SHADOW_TAPS_FEW;
        }
        float layer = first+face, edge = SCENE_SHADOW_SPREAD-texel;
        float casters = 0.0, nearer = 0.0, covered = 0.0;
        for (int i = search_from; i < search_to; ++i) {
            vec3 point = scene_shadow_search[i];
            vec2 to = clamp(here+(across*point.x+upward*point.y)*cone,vec2(-edge),vec2(edge)), aside = to-here;
            float stored = (far_off-textureLod(scene_shadow_depths,vec3(to*(.5/SCENE_SHADOW_SPREAD)+.5,layer),0.0).r)/deep;
            float meets = clamp(near+dot(along,aside),.5*near,2.0*near), level = near+dot(rounded,aside);
            if (stored > meets) {
                covered += 1.0;
                if (stored > level*(1.0+narrow*max(point.z*cone-core,0.0))) { casters += 1.0; nearer += stored/level; }
            }
        }
        float lit = 1.0;
        // Every direction covered: deep in shadow, with nothing left to find.
        if (covered == float(search_to-search_from)) lit = 0.0;
        else if (casters > 0.0) {
            lit = 0.0;
            // How many times nearer the emitter than this point the casters stand gives the width of the edge.
            float spread = clamp(source*(nearer/casters-1.0)/range,1.5*texel,SCENE_SHADOW_CONE);
            for (int i = taps_from; i < taps_to; ++i) {
                vec3 point = scene_shadow_taps[i];
                vec2 to = clamp(here+(across*point.x+upward*point.y)*spread,vec2(-edge),vec2(edge)), aside = to-here;
                float meets = max(clamp(near+dot(along,aside),.5*near,2.0*near),(near+dot(rounded,aside))*(1.0+narrow*max(point.z*spread-core,0.0)));
                lit += texture(scene_shadow_maps,vec4(to*(.5/SCENE_SHADOW_SPREAD)+.5,layer,far_off-deep*meets));
            }
            lit *= 1.0/float(taps_to-taps_from);
        }
        return sceneShadowTrace(code,mix(1.0,lit,strength));
    }
    vec4 at = sceneShadowFace(p);
    float depth = sceneShadowDepth(at.w,reach);
    if (once) return sceneShadowTrace(code,mix(1.0,texture(scene_shadow_maps,vec4(at.xy,first+at.z,depth)),strength));
    if (weight < SCENE_SHADOW_MID) {
        // Four, half a texel to each side: a smooth two-texel edge.
        float few = 0.0;
        for (int y = 0; y <= 1; ++y) for (int x = 0; x <= 1; ++x)
            few += texture(scene_shadow_maps,vec4(at.xy+(vec2(x,y)-.5)/side,first+at.z,depth));
        return sceneShadowTrace(code,mix(1.0,few*.25,strength));
    }
    // Nine bilinear comparisons, one texel apart: a smooth four-texel edge.
    float lit = 0.0;
    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x)
        lit += texture(scene_shadow_maps,vec4(at.xy+vec2(x,y)/side,first+at.z,depth));
    return sceneShadowTrace(code,mix(1.0,lit*(1.0/9.0),strength));
}
)GLSL" R"GLSL(
// Whether this point sees an emitter at all, asked of the emitter's map once.
float sceneEmitterSeen(vec4 position_radius,vec4 traits) {
    float code = traits.w;
    float receiver = floor(draw_params[21].w);
    if (code < 1.0 || receiver == 0.0) return 1.0;
    vec3 p = scene_shadow_position-position_radius.xyz;
    vec3 a = abs(p);
    float clearance = 2.0*SCENE_SHADOW_SPREAD/scene_shadow_side*SCENE_SHADOW_SOFT_BIAS_TEXELS;
    if (receiver != 2.0) {
        if (receiver == 1.0 && dot(scene_shadow_normal,p) > SCENE_SHADOW_EMBEDDED) return 0.0;
        p += scene_shadow_normal*(max(a.x,max(a.y,a.z))*clearance);
    } else p *= 1.0-clearance;
    vec4 at = sceneShadowFace(p);
    float seen = texture(scene_shadow_maps,vec4(at.xy,(floor(code)-1.0)*6.0+at.z,sceneShadowDepth(at.w,position_radius.w)));
    return mix(1.0,seen,min(1.0,fract(code)*2.0));
}
// What moves is left out of a lamp's own map where the lamp's light is kept
// (gl_scene_mover_shadows.cpp), and throws its shadow of that light by a
// small map of its own: the thing alone as the lamp sees it, in a frame
// fitted about it. The space about the watcher is cut into cells, and each
// cell names the shadows that pass through it. A point asks only those, and
// of those only the ones whose cone from the lamp about the thing it lies
// in, and behind a part of that frame the thing shows in. Light that is worked out here is then held back by what the thing's
// map says, as by the lamp's own; light that is kept has what the thing
// hides of it taken off again.
uniform sampler2DShadow scene_mover_maps;  // every such map, side by side on one sheet
uniform sampler2D scene_mover_depths;      // the same sheet, read as stored depth
uniform sampler2D scene_mover_cover;       // the same sheet at half its size and ever smaller: how much of a texel the thing covers, and its depth by that much
uniform samplerBuffer scene_mover_table;   // six records to a shadow
uniform usamplerBuffer scene_mover_cells;  // for each cell, where its list starts and how many it names; then the lists: a shadow's records, and its lamp's
uniform vec4 scene_mover_grid;             // the cells' low corner, and one over a cell's side
// One more than the record the level's lamps start at while such shadows are thrown; otherwise nothing.
uniform float scene_mover_lamps;
float sceneMoverDepth(float along,float nearest,float farthest) {
    return .5*((farthest+nearest)-2.0*farthest*nearest/max(along,1.e-6))/(farthest-nearest)+.5;
}
#if SCENE_MOVER_COVER
// How much of a patch of a thing's map the thing covers, and its depth by
// that much. to: the patch's middle, as a place in the map; wide: its
// width, as a share of the map's. Past the map's own edge there is nothing.
vec2 sceneMoverCovered(vec2 to,float wide,vec2 tile,float row,float side,float levels) {
    float level = clamp(log2(wide*side),0.0,levels);
    float half_texel = .5*exp2(ceil(level))/side;
    vec2 held = clamp(to,vec2(half_texel),vec2(1.0-half_texel));
    vec2 within = max(1.0-abs(to-held)/(2.0*half_texel),vec2(0.0));
    return textureLod(scene_mover_cover,(tile+held)/row,level).rg*(within.x*within.y);
}
// The share of a lamp's light a thing lets through to a point that lies
// behind all of it. There a direction is hidden wherever the thing shows in
// it at all, however deep it stands, so how much of the lamp's disc the
// thing hides is how much of a patch of its map it covers. That is read off
// copies of the map each half the size of the last, in a handful of reads
// where asking the map itself direction by direction takes two dozen; and
// it is as even as those copies are, where so few directions leave grain.
// at: the point's place in the map; along: how far it is along the way.
float sceneMoverBehind(vec2 at,float along,vec4 map,float source,float weight,float row) {
    float side = float(textureSize(scene_mover_cover,0).x)/row, levels = log2(side)-2.0;
    vec2 tile = vec2(mod(map.x,row),floor(map.x/row));
    float texel = map.w/side, scale = .5/map.w;  // half a texel of these copies, which is one of the map's, as a tangent; a tangent as a share of the map
    // First whether the thing shows anywhere in the widest patch that could matter, and how deep it stands there.
    float reach = clamp(source*(along-map.y)/(along*map.y),2.0*texel,.5*map.w)*scale;
    vec2 found = sceneMoverCovered(at,2.0*reach,tile,row,side,levels);
    if (found.x <= 0.0) return 1.0;
    // Stored depth goes evenly with one over the distance, and it is that which the edge's width goes by.
    float depth = 2.0*found.y/found.x-1.0;
    float nearness = ((map.z+map.y)-depth*(map.z-map.y))/(2.0*map.z*map.y);
    float spread = clamp(source*(nearness-1.0/along),1.5*texel,.5*map.w)*scale;
    // A single patch of the disc's own spread; or, where it can be seen, four that together have the disc's.
    if (weight < SCENE_SHADOW_MID) return 1.0-min(sceneMoverCovered(at,spread,tile,row,side,levels).x,1.0);
    float covered = 0.0;
    for (int y = -1; y <= 1; y += 2) for (int x = -1; x <= 1; x += 2)
        covered += sceneMoverCovered(at+vec2(x,y)*(.357*spread),.7*spread,tile,row,side,levels).x;
    return 1.0-min(.25*covered,1.0);
}
#endif
// The share of a lamp's light one moving thing lets through to a point.
// p: the point from the lamp. axis: the way from the lamp to the thing. map:
// its place on the sheet, the nearest and farthest it comes to the lamp
// along that way, and the tangent of half its frame; across and upward, the
// frame's own two directions. source: the lamp's size. weight: what the
// lamp would give the point unshadowed, as for the lamp's own map. row: how
// many maps the sheet holds to a row.
float sceneMoverVisibility(vec3 p,vec3 axis,vec3 across,vec3 upward,vec4 map,float source,float receiver,float weight,float row) {
    float along = dot(p,axis);
    if (along <= map.y) return 1.0;  // between the lamp and the thing
    float side = float(textureSize(scene_mover_maps,0).x)/row;
    // A place in the thing's own map as a place on the sheet, held inside the map's own edge.
    vec2 tile = vec2(mod(map.x,row),floor(map.x/row));
    float edge = .5/side;
#define SCENE_MOVER_PLACE(to) ((tile+clamp(to,edge,1.0-edge))/row)
    // A body may be the thing itself: it asks from a point stepped off its own
    // surface by the map's grain there, as it does of any map.
    if (receiver == 3.0) { p += scene_shadow_normal*(4.0*map.w*along/side); along = dot(p,axis); }
    vec2 at = vec2(dot(p,across),dot(p,upward))/(along*map.w)*.5+.5;
    // Whatever lies past the thing's far side lies behind all of it.
    float depth = min(sceneMoverDepth(along,map.y,map.z),1.0);
    // A lamp that gives this point very little is asked once.
    if (weight < SCENE_SHADOW_DIM) return textureLod(scene_mover_maps,vec3(SCENE_MOVER_PLACE(at),depth),0.0);
    // A body asks each neighbouring direction where that direction meets its
    // own surface's plane: asked at this point's distance instead, a surface
    // the lamp's light grazes would find half of its own neighbourhood in
    // front of it. The plane, as a direction's two parts across the frame
    // and one along it; nothing where there is no plane to follow.
    vec3 plane = vec3(0.0);
    float level = dot(scene_shadow_normal,p);
    if (receiver == 3.0 && abs(level) > .02*length(p))
        plane = vec3(dot(scene_shadow_normal,across),dot(scene_shadow_normal,upward),dot(scene_shadow_normal,axis))/level;
    if (source <= 0.0) {
        // A point of light: four reads half a texel to each side, a smooth two-texel edge.
        float few = 0.0;
        for (int y = 0; y <= 1; ++y) for (int x = 0; x <= 1; ++x) {
            vec2 to = at+(vec2(x,y)-.5)/side;
            float meets = plane == vec3(0.0) ? depth : min(sceneMoverDepth(clamp(1.0/max(dot(plane.xy,to*2.0-1.0)*map.w+plane.z,.5/along),.5*along,2.0*along),map.y,map.z),1.0);
            few += textureLod(scene_mover_maps,vec3(SCENE_MOVER_PLACE(to),meets),0.0);
        }
        return few*.25;
    }
    // A lamp of some size, as for its own map: first how far in front the
    // thing stands, then how much of the lamp's disc it hides from here. A
    // tangent seen from the lamp is this share of the map's side.
    float texel = 2.0*map.w/side;  // a texel, as a tangent seen from the lamp
    float scale = .5/map.w;        // and such a tangent, as a share of the map's side
    float core = 2.0*texel;
    // Only what stands inside the cone from this point to the lamp's disc
    // hides any of it, as with the lamp's own map.
    float narrow = along/(source*SCENE_SHADOW_SLACK);
    vec4 spin = scene_shadow_spin;
    float reach = clamp(source*(along-map.y)/(along*map.y),core,.5*map.w);
    int search_from = 0, search_to = SCENE_SHADOW_SEARCH, taps_from = 0, taps_to = SCENE_SHADOW_TAPS;
    if (weight < SCENE_SHADOW_MID) {
        search_from = search_to; search_to += SCENE_SHADOW_SEARCH_FEW;
        taps_from = taps_to; taps_to += SCENE_SHADOW_TAPS_FEW;
    }
    float casters = 0.0, nearer = 0.0, covered = 0.0;
    for (int i = search_from; i < search_to; ++i) {
        vec3 point = scene_shadow_search[i];
        vec2 to = at+(spin.xy*point.x+spin.zw*point.y)*(reach*scale);
        float stored = textureLod(scene_mover_depths,SCENE_MOVER_PLACE(to),0.0).r;
        if (stored < 1.0) {
            float stands = 2.0*map.z*map.y/((map.z+map.y)-(2.0*stored-1.0)*(map.z-map.y));
            float meets = plane == vec3(0.0) ? along : clamp(1.0/max(dot(plane.xy,to*2.0-1.0)*map.w+plane.z,.5/along),.5*along,2.0*along);
            if (stands < meets) {
                covered += 1.0;
                if (stands < min(meets,along/(1.0+narrow*max(point.z*reach-core,0.0)))) { casters += 1.0; nearer += stands; }
            }
        }
    }
    // Every direction covered: deep in the thing's shadow, with nothing left to find.
    if (covered == float(search_to-search_from)) return 0.0;
    if (casters == 0.0) return 1.0;
    float caster = nearer/casters;
    float spread = clamp(source*(along-caster)/(along*caster),1.5*texel,.5*map.w);
    float lit = 0.0;
    for (int i = taps_from; i < taps_to; ++i) {
        vec3 point = scene_shadow_taps[i];
        vec2 to = at+(spin.xy*point.x+spin.zw*point.y)*(spread*scale);
        float meets = plane == vec3(0.0) ? along : clamp(1.0/max(dot(plane.xy,to*2.0-1.0)*map.w+plane.z,.5/along),.5*along,2.0*along);
        meets = min(meets,along/(1.0+narrow*max(point.z*spread-core,0.0)));
        lit += textureLod(scene_mover_maps,vec3(SCENE_MOVER_PLACE(to),min(sceneMoverDepth(meets,map.y,map.z),1.0)),0.0);
    }
    return lit*(1.0/float(taps_to-taps_from));
#undef SCENE_MOVER_PLACE
}
)GLSL" R"GLSL(
// Whether a thing's map has it between a lamp and a point at all: one
// reading, for a shadow that is already in the light that is kept and only
// needs finding again. As above, less everything that makes an edge soft.
float sceneMoverOnce(vec3 p,vec3 axis,vec3 across,vec3 upward,vec4 map,float row) {
    float along = dot(p,axis);
    if (along <= map.y) return 1.0;
    float side = float(textureSize(scene_mover_maps,0).x)/row;
    vec2 at = clamp(vec2(dot(p,across),dot(p,upward))/(along*map.w)*.5+.5,vec2(.5/side),vec2(1.0-.5/side));
    return textureLod(scene_mover_maps,vec3((vec2(mod(map.x,row),floor(map.x/row))+at)/row,min(sceneMoverDepth(along,map.y,map.z),1.0)),0.0);
}
// Whether a surface's own list of emitters holds one, by its record. The
// list is in the order of the records.
bool sceneInfluenceHolds(ivec2 influences,int light) {
    int low = 0, high = influences.y-1;
    while (low <= high) {
        int middle = (low+high)>>1, found = sceneInfluenceLight(influences,middle);
        if (found == light) return true;
        if (found < light) low = middle+1; else high = middle-1;
    }
    return false;
}
// What moving things hide of the lamps' light from this point, to be taken
// off that light once it is summed; and, taken off the other way, what a
// door that is kept as shut lets through now that it is not. Goes over the shadows the point's cell
// names. A shadow is asked about only where the point lies inside the cone
// from the lamp about the thing, and inside the thing's own box as the lamp
// sees it; then the thing's map says how much of the lamp it hides. What is
// taken off is what the lamp gives the point with nothing moving in the
// way, by the share hidden: the lamp's own map is asked once whether the
// point saw the lamp to begin with, and a lamp whose light is worked out
// here rather than kept (the given record on is kept) must be in the
// surface's own list, or it gave nothing to take from. Nothing is handed on
// to the pass over the emitters but that one sum: whatever that pass must
// carry, it carries for every emitter of every pixel. A cell names a lamp's
// shadows together, and the lamps by quarters.
//
// What a pixel waits for here is not sums but records, each of which can only
// be asked for once the one before it has come: so few steps as there can be
// lie between a cell and the answer that a shadow does not reach the point.
int scene_lamp_part = -1;  // which quarter of the lamps this pixel goes over, where the four of its block share them out
vec3 sceneMoverShadows(vec3 world_position,ivec2 influences,int kept_from) {
    vec3 shade = vec3(0.0);
    ivec3 cell = ivec3(floor((scene_shadow_position-scene_mover_grid.xyz)*scene_mover_grid.w));
    if (any(lessThan(cell,ivec3(0))) || any(greaterThanEqual(cell,ivec3(SCENE_MOVER_GRID_X,SCENE_MOVER_GRID_Y,SCENE_MOVER_GRID_Z)))) return shade;
    // Where the cell's list starts; then where each quarter of the lamps ends in it, eight bits apiece.
    uvec2 head = texelFetch(scene_mover_cells,(cell.z*SCENE_MOVER_GRID_Y+cell.y)*SCENE_MOVER_GRID_X+cell.x).rg;
    int i = int(head.x), end = i;
    if (scene_lamp_part < 0) end += int(head.y>>24u);
    else {
        if (scene_lamp_part > 0) i += int(head.y>>uint(scene_lamp_part*8-8)&255u);
        end += int(head.y>>uint(scene_lamp_part*8)&255u);
    }
    if (i >= end) return shade;
    float receiver = floor(draw_params[21].w);
    vec4 here = vec4(scene_shadow_position,1.0);
    // The lamp whose shadows are being gone over: its record, what it gives, and what gets past the things so far.
    int light = -1;
    // was: what got past them as the light that is kept was worked out, which holds a door as it stood shut.
    float weight = -1.0, lets = 1.0, was = 1.0, given = 0.0;
    int listed = -1;  // whether the surface's own list holds the lamp: not yet asked, no, yes
    float unseen = sceneLightResponds() ? SCENE_LAMP_UNSEEN : SCENE_SHADOW_UNSEEN;
    vec3 color = vec3(0.0);
    // Each point goes on by itself to its next shadow that could reach it, and then all of them ask together: one with
    // nothing to ask would otherwise wait for its neighbours at every step.
    for (;;) {
        int shadow = 0, lamp = -1;
        vec4 across, upward, toward;
        bool found = false;
        for (; i < end && !found; ++i) {
            ivec2 name = ivec2(texelFetch(scene_mover_cells,i).rg);
            shadow = name.x; lamp = name.y;
#if SCENE_SHADING_DEBUG == 10
            scene_mover_trace.r += 1.0/24.0;  // shadows a point's cell names
#endif
            // Where in the thing's frame the point is seen from the lamp, and whether the thing shows in that square of it.
            across = texelFetch(scene_mover_table,shadow); upward = texelFetch(scene_mover_table,shadow+1); toward = texelFetch(scene_mover_table,shadow+2);
            vec4 marked = texelFetch(scene_mover_table,shadow+3);
            float along = dot(toward,here);
            vec2 aside = vec2(dot(across,here),dot(upward,here))/along;
            if (!(along > 0.0) || any(greaterThanEqual(abs(aside),vec2(1.0)))) continue;
            ivec2 square = ivec2(aside*4.0+4.0);
            float rows = square.y < 4 ? (square.y < 2 ? marked.x : marked.y) : (square.y < 6 ? marked.z : marked.w);
            found = (uint(rows)>>uint((square.y&1)*8+square.x)&1u) != 0u;
        }
        if (!found) break;
#if SCENE_SHADING_DEBUG == 10
        scene_mover_trace.g += 1.0/8.0;  // of those, the ones whose box the point lies behind
#endif
        if (lamp != light) {
            // The lamp before is done with.
            shade += color*(given*(was-lets));
            light = lamp; lets = 1.0; was = 1.0; weight = -1.0; given = 0.0; listed = -1;
        }
        if (weight < 0.0) {
            // What this lamp gives the point, asked the first time one of its shadows could reach it.
#if SCENE_MOVER_TRIAL == 5 || SCENE_MOVER_TRIAL == 6
            given = .1; color = vec3(1.0); weight = .1;
#else
            vec3 incident;
            vec4 position_radius, color_falloff, traits;
            given = sceneEmitterAttenuation(light,world_position,incident,position_radius,color_falloff,traits);
            if (given > 0.0) given *= sceneEmitterFacing(position_radius,traits);
            color = color_falloff.rgb;
            weight = abs(given)*max(abs(color.r),max(abs(color.g),abs(color.b)));
            if (weight > unseen) {
                float seen = sceneEmitterSeen(position_radius,traits);
                if (seen > 0.0) given *= seen;
                else weight = 0.0;
            }
            if (!(weight > unseen)) given = 0.0;
#endif
        }
        if (!(weight > unseen)) continue;
        vec4 more = texelFetch(scene_mover_table,shadow+5);
        // A door that is kept as shut: its shadow as it stood is in the kept light, and in no other.
        bool stood = more.x >= 0.0 && light >= kept_from && was > 0.0;
        // A lamp whose light is worked out for this surface rather than kept gave it nothing unless the surface's list holds
        // the lamp; and light is put back only where the lamp's light is kept for this surface at all.
        if (listed < 0 && (light < kept_from || stood)) listed = sceneInfluenceHolds(influences,light) ? 1 : 0;
        if (listed == 0) { if (light < kept_from) { weight = 0.0; given = 0.0; } continue; }
        if (lets <= 0.0 && !stood) continue;
        vec4 map = texelFetch(scene_mover_table,shadow+4);
#if SCENE_SHADING_DEBUG == 10
        scene_mover_trace.b += 1.0/8.0;  // and of those, the ones whose map is asked
#endif
#if SCENE_MOVER_TRIAL == 4 || SCENE_MOVER_TRIAL == 6
        lets *= mix(1.0,.5,more.z);
#else
        vec3 p = scene_shadow_position-sceneLight(light).xyz;
        if (lets > 0.0) {
            float past = 1.0, along = dot(toward,here), source = more.y*scene_shadow_softness;
#if SCENE_MOVER_COVER
            if (source > 0.0 && along >= map.z) past = sceneMoverBehind(vec2(dot(across,here),dot(upward,here))/along*.5+.5,along,map,source,weight,more.w);
            else
#endif
            past = sceneMoverVisibility(p,toward.xyz,across.xyz*map.w,upward.xyz*map.w,map,source,receiver,weight,more.w);
            lets *= mix(1.0,past,more.z);
        }
        if (stood) was *= sceneMoverOnce(p,toward.xyz,across.xyz*map.w,upward.xyz*map.w,vec4(more.x,map.yzw),more.w);
#endif
    }
    return shade+color*(given*(was-lets));
}
)GLSL" R"GLSL(#if SCENE_BOUNCE
// What a shadowed emitter's light gives back after striking the surfaces
// around it once. A volume of cells about the emitter holds, for each cell,
// how much of that would fall on a face there turned each of six ways: along
// the three axes, and against them. A surface turned some other way takes
// from the three it leans toward, by the squares of its normal's parts.
// Nothing that arrives from behind a surface is counted for it.
// Each volume is a flat sheet: its slices side by side, a band of rows to an
// emitter. A read blends the two slices it lies between.
uniform sampler2D scene_bounce;       // on faces turned to +x, +y, +z
uniform sampler2D scene_bounce_back;  // on faces turned to -x, -y, -z
uniform sampler2DArray scene_bounce_extents;  // each volume's low and high corners about its emitter
#if SCENE_BOUNCE_DEBUG
vec3 scene_bounce_trace = vec3(0.0);
#endif
#ifndef SCENE_BOUNCE_RECEIVER
#define SCENE_BOUNCE_RECEIVER floor(draw_params[21].w)
#endif
float sceneEmitterBounce(vec4 position_radius,vec4 traits) {
    float code = traits.w;
    float receiver = SCENE_BOUNCE_RECEIVER;
    if (code < 1.0 || receiver == 0.0) return 0.0;
    vec3 p = scene_shadow_position-position_radius.xyz;
    float fade = clamp((1.0-length(p)/position_radius.w)*5.0,0.0,1.0);
    int slot = int(code)-1;
    if (slot >= int(SCENE_BOUNCE_SLOTS)) return 0.0;
    vec3 low = texelFetch(scene_bounce_extents,ivec3(0,0,slot*2),0).xyz;
    vec3 span = texelFetch(scene_bounce_extents,ivec3(0,0,slot*2+1),0).xyz-low;
    // Read a little off the surface, toward the open side.
    if (receiver != 2.0) p += scene_shadow_normal*(SCENE_BOUNCE_OFFSET*dot(abs(scene_shadow_normal),span)/SCENE_BOUNCE_CELLS);
    // Past the volume's sides the nearest cell answers, less with distance.
    vec3 past = max(low-p,vec3(0.0))+max(p-low-span,vec3(0.0));
    fade /= 1.0+16.0*dot(past,past)/dot(span,span);
    vec3 at = clamp((p-low)/span,vec3(.5/SCENE_BOUNCE_CELLS),vec3(1.0-.5/SCENE_BOUNCE_CELLS));
    float slice = at.z*SCENE_BOUNCE_CELLS-.5, under = floor(slice);
    vec2 lower = vec2((under+at.x)/SCENE_BOUNCE_CELLS,(float(slot)+at.y)/SCENE_BOUNCE_SLOTS);
    vec2 upper = vec2((min(under+1.0,SCENE_BOUNCE_CELLS-1.0)+at.x)/SCENE_BOUNCE_CELLS,lower.y);
    vec3 ahead = mix(texture(scene_bounce,lower).rgb,texture(scene_bounce,upper).rgb,slice-under);
    vec3 behind = mix(texture(scene_bounce_back,lower).rgb,texture(scene_bounce_back,upper).rgb,slice-under);
    float arriving;
    if (receiver != 2.0) {
        vec3 share = scene_shadow_normal*scene_shadow_normal;
        arriving = dot(share,mix(behind,ahead,step(0.0,scene_shadow_normal)))/max(share.x+share.y+share.z,1.e-9);
    } else {
        // Nothing with a facing of its own: the mean of the six.
        arriving = dot(ahead+behind,vec3(1.0/6.0));
    }
    return SCENE_BOUNCE_ALBEDO*arriving*fade*min(1.0,fract(code)*2.0);
}
#endif
#endif
#if SCENE_HIGHLIGHTS
// A shiny surface's highlights are gathered in the same pass over its
// emitters as their light, so that each emitter's reach is worked out once
// and its map is asked once for both. Set before that pass: that the surface
// is shiny, the way it faces, the way to the viewer and how sharp its
// highlight is. The sum starts at what the mine's fixed lamps give it.
bool scene_highlight_wanted = false;
vec3 scene_highlight_normal, scene_highlight_view, scene_highlight_sum = vec3(0.0);
float scene_highlight_power = 1.0;
#endif
#if SCENE_LAMPS_SHARED
// Where the world is drawn at twice its size and then halved, what is seen is
// the mean of blocks of two pixels by two, and there is no need for each of
// the four to go over every emitter: each goes over every fourth, and the sums
// are put together, so that each of them has the whole of it. An emitter, and
// its map, is then asked about once in a block, somewhere within it.
uniform float scene_lamps_shared;
vec3 sceneBlockSum(vec3 own) {
    vec2 toward = vec2(1-2*(ivec2(gl_FragCoord.xy)&1));
    vec3 pair = 2.0*own+toward.x*dFdxFine(own);
    return 2.0*pair+toward.y*dFdyFine(pair);
}
#endif
vec3 sceneDynamicLighting(vec3 world_position,ivec2 influences) {
    vec3 dynamic_color = vec3(0);
    int lamps_from = sceneLampsFrom();
#if SCENE_SHADOW_RECEIVER
    int kept_from = 2147483647;
    // Where what moves throws its shadows of the lamps' light apart, that
    // light is summed apart: a shadow is taken off it, never off another
    // emitter's light.
    vec3 lamp_color = vec3(0.0);
    bool responds = sceneLightResponds();
    int lamps_apart = scene_mover_lamps > 0.0 ? int(scene_mover_lamps)-1 : responds ? int(abs(scene_light_response))-1 : 2147483647;
    int stride = 1, first_asked = 0;
#if SCENE_LAMPS_SHARED
    // A pixel cut out of a texture has no part in its block: there each goes over them all.
    bool shared_out = scene_lamps_shared > 0.0 && (use_texture_alpha == 0 || alpha_cutoff <= 0.0) && raster_stripe.x <= 0.0;
    vec3 lamp_own = vec3(0.0);  // the lamps' light found by this pixel, and what they show in a shine and give back
    vec3 lamp_shine = vec3(0.0), lamp_back = vec3(0.0);
    vec3 light_own = vec3(0.0);  // and every other emitter's
    if (shared_out) {
        scene_lamp_part = (int(gl_FragCoord.x)&1)+2*(int(gl_FragCoord.y)&1);
        stride = 4; first_asked = scene_lamp_part;
    }
#endif
    if (scene_lamps_kept > 0.0 && scene_lamp_face >= 0 && int(scene_lamps_kept)-1 < lamps_from) {
        // A face with no patch of its own is lit lamp by lamp, as every face is where nothing is kept.
        vec4 origin = texelFetch(scene_lamp_faces,scene_lamp_face);
        if (origin.w >= 0.0) { kept_from = int(scene_lamps_kept)-1; lamp_color += sceneLampsKept(origin); }
    } else if (scene_lamp_bounced != 0.0 && scene_lamp_face < -1 && !sceneOutdoors()) {
        // What moves has the light about its middle: to a colour, the way it leans, and its mean.
        int held = -scene_lamp_face-2;
        vec4 facing = vec4(scene_shading_normal,1.0);
        scene_bounced = max(vec3(dot(texelFetch(scene_lamp_faces,held),facing),dot(texelFetch(scene_lamp_faces,held+1),facing),
            dot(texelFetch(scene_lamp_faces,held+2),facing)),vec3(0.0));
    }
    if (influences.y > 0 || scene_mover_lamps > 0.0) {
        scene_shadow_side = float(textureSize(scene_shadow_maps,0).x);
        if (scene_shadow_softness > 0.0) {
            float turn = 6.2831853*fract(52.9829189*fract(dot(gl_FragCoord.xy,vec2(.06711056,.00583715))));
            scene_shadow_spin = vec4(cos(turn),sin(turn),-sin(turn),cos(turn));
        }
    }
    // What moving things hide of the lamps' light from this point.
    vec3 mover_shade = vec3(0.0);
#if SCENE_MOVER_TRIAL != 3
    if (scene_mover_lamps > 0.0 && floor(draw_params[21].w) != 0.0) mover_shade = sceneMoverShadows(world_position,influences,kept_from);
#endif
#endif
#if SCENE_SHADOW_RECEIVER
    for (int index = first_asked; index < influences.y; index += stride) {
#else
    for (int index = 0; index < influences.y; ++index) {
#endif
        int light = sceneInfluenceLight(influences,index);
        if (light >= lamps_from) break;
#if SCENE_SHADOW_RECEIVER
        // A lamp whose light is kept is asked for nothing more but its highlight.
        bool kept = light >= kept_from;
#if SCENE_HIGHLIGHTS
        if (kept && !scene_highlight_wanted) break;
#else
        if (kept) break;
#endif
#endif
        vec3 incident;
        vec4 position_radius, color_falloff, traits;
        float attenuation = sceneEmitterAttenuation(light,world_position,incident,position_radius,color_falloff,traits);
#if SCENE_LAMPS_SHARED && !SCENE_HIGHLIGHTS && !SCENE_SHADOW_DEBUG
        // The pixels of a block each have another emitter before them, and one that has none worth asking of its map waits for
        // one that has. So each goes on by itself to its next that must be asked, and then all of them ask together.
        float faced = -1.0;
        if (stride > 1) {
            bool found = false;
            for (;;) {
                if (attenuation != 0.0) {
                    faced = sceneEmitterFacing(position_radius,traits);
                    float gives = abs(attenuation*faced)*max(abs(color_falloff.r),max(abs(color_falloff.g),abs(color_falloff.b)));
                    found = gives > SCENE_LAMP_UNSEEN;
#if SCENE_BOUNCE
                    found = found || (traits.w >= 1.0 && traits.w < float(SCENE_BOUNCE_SLOTS)+1.0);
#endif
                    if (found) break;
                    vec3 little = color_falloff.rgb*(attenuation*faced);
                    if (light >= lamps_apart) lamp_own += little; else light_own += responds ? little*abs(little) : little;
                }
                index += stride;
                if (index >= influences.y) break;
                light = sceneInfluenceLight(influences,index);
                if (light >= lamps_from || light >= kept_from) break;
                attenuation = sceneEmitterAttenuation(light,world_position,incident,position_radius,color_falloff,traits);
            }
            if (!found) break;
        }
#endif
        // Out of reach, or shining the other way: nothing is asked of its angle, its map or its bounce.
        if (attenuation == 0.0) continue;
#if SCENE_HIGHLIGHTS
        float unturned = attenuation; // before the angle the surface is met at, which a highlight has its own rule for
#endif
#if SCENE_SHADOW_RECEIVER
#if SCENE_SHADOW_DEBUG
        // The inspection view asks every emitter in reach, whichever way the surface is turned.
        float asked = attenuation;
        attenuation *= kept ? 0.0 : sceneEmitterFacing(position_radius,traits);
#else
#if SCENE_LAMPS_SHARED && !SCENE_HIGHLIGHTS && !SCENE_SHADOW_DEBUG
        attenuation *= kept ? 0.0 : faced >= 0.0 ? faced : sceneEmitterFacing(position_radius,traits);
#else
        attenuation *= kept ? 0.0 : sceneEmitterFacing(position_radius,traits);
#endif
        float asked = attenuation;
#endif
#if SCENE_SHADING_DEBUG == 4
        // Inspection view: red, green and blue are the share the angle leaves of the emitters in slots 0, 1 and 2.
        if (traits.w >= 1.0 && traits.w < 4.0)
            scene_facing_trace[int(traits.w)-1] = sceneEmitterFacing(position_radius,traits);
#endif
        // Below half a display step the emitter cannot be seen, shadowed or not.
        float visible = 1.0;
        float weight = abs(asked)*max(abs(color_falloff.r),max(abs(color_falloff.g),abs(color_falloff.b)));
        float unseen = responds && light >= lamps_apart ? SCENE_LAMP_UNSEEN : SCENE_SHADOW_UNSEEN;
        if (weight > unseen) visible = sceneEmitterVisibility(position_radius,traits,weight);
#if SCENE_SHADING_DEBUG == 7
        // Inspection view: emitters that reach this point visibly, emitters in its face's list, and those asked of a map.
        bool reaches = weight > .002;
        scene_count_trace += vec3(reaches ? 1.0 : 0.0,1.0,reaches && traits.w >= 1.0 ? 1.0 : 0.0);
#elif SCENE_SHADING_DEBUG == 8
        // Inspection view: emitters asked of a map in full, in half the directions, and once.
        if (weight > .002 && traits.w >= 1.0)
            scene_count_trace += weight >= SCENE_SHADOW_MID ? vec3(1.0,0.0,0.0) : weight >= SCENE_SHADOW_DIM ? vec3(0.0,1.0,0.0) : vec3(0.0,0.0,1.0);
#endif
        attenuation *= visible;
#if SCENE_BOUNCE
        float back = kept ? 0.0 : sceneEmitterBounce(position_radius,traits);
        vec3 given_back = color_falloff.rgb*(responds ? back*abs(back)*abs(color_falloff.rgb) : vec3(back));
#if SCENE_LAMPS_SHARED
        if (stride > 1) lamp_back += given_back; else
#endif
        dynamic_color += given_back;
#if SCENE_BOUNCE_DEBUG
        scene_bounce_trace += color_falloff.rgb*back;
#endif
#endif
#endif
#if SCENE_SHADOW_RECEIVER
#if SCENE_LAMPS_SHARED
        if (stride > 1) {
            vec3 given = color_falloff.rgb*attenuation;
            if (light >= lamps_apart) lamp_own += given; else light_own += responds ? given*abs(given) : given;
        } else
#endif
        if (light >= lamps_apart) lamp_color += color_falloff.rgb*attenuation;
        else dynamic_color += color_falloff.rgb*attenuation*(responds ? abs(color_falloff.rgb*attenuation) : vec3(1.0));
#else
        dynamic_color += color_falloff.rgb*attenuation;
#endif
#if SCENE_HIGHLIGHTS
        if (scene_highlight_wanted) {
            float response = pow(max(0.0,dot(scene_highlight_view,reflect(incident,scene_highlight_normal))),scene_highlight_power);
            float strength = traits.z;
#if SCENE_SHADOW_RECEIVER
            // What the emitter's light was told by its map holds for its
            // highlight. Where that light was too little to ask, as on a
            // surface turned edge-on to the emitter, the highlight asks for
            // itself, by what it could show.
            if (!(weight > unseen)) {
                float shown = unturned*response*strength*
                    max(abs(color_falloff.r),max(abs(color_falloff.g),abs(color_falloff.b)));
                visible = shown > .002 ? sceneEmitterVisibility(position_radius,traits,shown) : 1.0;
            }
            unturned *= visible;
            vec3 shine = color_falloff.rgb*(unturned*response*strength);
            if (responds) shine *= light >= lamps_apart ? vec3(SCENE_LAMP_HIGHLIGHT) : abs(shine);
#if SCENE_LAMPS_SHARED
            if (stride > 1) lamp_shine += shine; else
#endif
            scene_highlight_sum += shine;
#else
            scene_highlight_sum += color_falloff.rgb*unturned*response*strength;
#endif
        }
#endif
    }
#if SCENE_LAMPS_SHARED
    if (shared_out) {
        lamp_color += sceneBlockSum(lamp_own);
        dynamic_color += sceneBlockSum(light_own);
        mover_shade = sceneBlockSum(mover_shade);
#if SCENE_HIGHLIGHTS
        scene_highlight_sum += sceneBlockSum(lamp_shine);
#endif
#if SCENE_BOUNCE
        dynamic_color += sceneBlockSum(lamp_back);
#endif
    }
#endif
#if SCENE_SHADOW_RECEIVER
#if SCENE_SHADING_DEBUG == 9
    // Inspection view: the lamps' light before what moves shadows it, what those shadows take, and what is taken past what was there.
    scene_mover_trace.r = dot(lamp_color,vec3(1.0/3.0));
    {
        vec3 taken = mover_shade;
        scene_mover_trace.g = dot(taken,vec3(1.0/3.0));
        scene_mover_trace.b = dot(max(taken-lamp_color,vec3(0.0)),vec3(1.0/3.0));
    }
#endif
    // Light that is kept was not asked what moves hides of it.
    lamp_color = max(lamp_color-mover_shade,vec3(0.0))+scene_bounced;
    if (responds) {
        // The emitters keep the limit they were made to.
        vec3 shown = sceneLampsShown(lamp_color);
        dynamic_color = min(dynamic_color,vec3(1.0))+shown*shown;
    } else dynamic_color += lamp_color;
#endif
    return dynamic_color;
}
)GLSL";
const std::string SceneVertexShader = std::string(SceneLightingShader) + d3scene::rasterTrailShader() + R"GLSL(
layout(location=0) in vec3 position;
layout(location=1) in vec2 uv;
layout(location=2) in vec2 light_uv;
layout(location=3) in float alpha;
layout(location=4) in vec3 normal;
layout(location=5) in vec3 vertex_color;
layout(location=6) in vec2 raster_offset;
layout(location=7) in uint polygon;
layout(location=8) in vec3 shading_normal;
uniform samplerBuffer instance_uvs;


uniform samplerBuffer instance_positions;

uniform samplerBuffer scene_reflections;


// Explicit interface budget: 14 smooth vec4 slots + one flat integer slot.
// Reserve the sixteenth interpolator slot for gl_ClipDistance[0]. Keep integer
// indices flat; packing must not change any value's interpolation qualifier.
out vec4 normal_alpha;
// Seven full vectors carry the same 27 scalar values as nine vec3 outputs.
// Centers occupy XYZ; color R fills W, with G/B pairs packed afterward.
out vec4 reflection_payload[7];




out vec4 current_clip, previous_clip;
out vec4 texture_coordinates;
// XYZ world position + ambient RGB + dynamic RGB + authored RGB (12 scalars).
out vec4 surface_payload[3];
flat out ivec3 primitive_influences;  // its emitters' place and count, and its patch of the kept lamp light
uint deformationHash(uint h) {
    h ^= h>>16; h *= 0x7feb352du; h ^= h>>15; h *= 0x846ca68bu; return h^(h>>16);
}
float deformationNoise(uint h) { return float(deformationHash(h)&65535u)/32767.5-1.0; }
float deformationCell(vec3 p,uint seed) {
    uvec3 bits = floatBitsToUint(vec3(p.x == 0.0 ? 0.0 : p.x,p.y == 0.0 ? 0.0 : p.y,p.z == 0.0 ? 0.0 : p.z));
    return deformationNoise(bits.x*0x9e3779b9u ^ bits.y*0x85ebca6bu ^ bits.z*0xc2b2ae35u ^ seed);
}
float deformationField(vec3 point,uint seed,float spacing) {
    vec3 q = point/spacing, cell = floor(q), f = fract(q); f = f*f*(3.0-2.0*f);
    return mix(mix(mix(deformationCell(cell,seed),deformationCell(cell+vec3(1,0,0),seed),f.x),
        mix(deformationCell(cell+vec3(0,1,0),seed),deformationCell(cell+vec3(1,1,0),seed),f.x),f.y),
        mix(mix(deformationCell(cell+vec3(0,0,1),seed),deformationCell(cell+vec3(1,0,1),seed),f.x),
        mix(deformationCell(cell+vec3(0,1,1),seed),deformationCell(cell+vec3(1,1,1),seed),f.x),f.y),f.z);
}
vec3 deformWorldPoint(vec3 point,vec3 axis,uint seed) {
    if (all(equal(deformation_response,vec2(0))) || all(equal(axis,vec3(0)))) return point;
    float spacing = max(64.0,length(axis)*8.0);
    vec3 offset = vec3(0);
    if (deformation_response.x != 0.0) offset = axis*(deformationField(point,seed,spacing)*deformation_response.x);
    uint rigid = seed^deformation_identity;
    if (deformation_response.y != 0.0)
        offset += abs(axis)*deformation_response.y*vec3(deformationNoise(rigid^0x51ed270bu),
            deformationNoise(rigid^0x68bc21ebu),deformationNoise(rigid^0x02e5be93u));
    return point+offset;
}
void main() {
    primitive_influences = ivec3(influence_offset,influence_count,-1);
    if (polygon_light_table != 0) {
        int entry = polygon_light_table-1+int(polygon)*2;
        primitive_influences.xy = ivec2(texelFetch(scene_influences,entry).r,texelFetch(scene_influences,entry+1).r);
    }
    if (lamp_kept_table != 0) primitive_influences.z = lamp_kept_table > 0 ? lamp_kept_table-1+int(polygon)*4 : lamp_kept_table;
    int position_record = (gl_VertexID+instance_position_offset)*2;
    vec3 prepared = use_instance_positions != 0 ? texelFetch(instance_positions,position_record).rgb : position;
    vec3 previous_prepared = use_instance_positions != 0 ? texelFetch(instance_positions,position_record+1).rgb : position;
    vec3 world = model_position + model_right*prepared.x + model_up*prepared.y + model_forward*prepared.z;
    world = deformWorldPoint(world,current_deformation,deformer_keys.x);
    vec3 relative = world-eye;
    gl_ClipDistance[0] = dot(vec4(world,1),world_clip_plane);
    vec3 vertex_dynamic = lighting_per_pixel != 0 ? vec3(0) : sceneDynamicLighting(world,primitive_influences.xy);
    float z = dot(relative,camera_forward);
    gl_Position = vec4(dot(relative,camera_right)*projection.x + z*projection.z,
                       dot(relative,camera_up)*projection.y + z*projection.w, z-2.0*near_distance,z);
    if (orthographic_depth_scale > 0.0)
        gl_Position = vec4(dot(relative,camera_right)*projection.x+projection.z,
            dot(relative,camera_up)*projection.y+projection.w,(z-near_distance)*orthographic_depth_scale-1.0,1.0);
    vec3 previous_world = previous_position+previous_right*previous_prepared.x+
        previous_up*previous_prepared.y+previous_forward*previous_prepared.z;
    previous_world = deformWorldPoint(previous_world,previous_deformation,deformer_keys.y);
    previous_clip = previous_view_projection*vec4(previous_world,1);
    float trail_alpha = 1.0;
    vec4 trail_clip;
    bool extended = false;
    if (raster_trail.y > 0.0) {
        vec3 prior_view = vec3((previous_clip.xy-previous_clip.w*projection.zw)/projection.xy,previous_clip.w);
        extended = rasterTrailVertex(vec3(dot(relative,camera_right),dot(relative,camera_up),z),prior_view,
            raster_trail,trail_reference_length,raster_offset,projection,near_distance,raster_pixel_scale,trail_clip,trail_alpha);
    }
    vec2 pixel_offset = extended ? vec2(0) : raster_offset;
    if (extended) gl_Position = trail_clip;
    if (raster_stroke_width > 0.0)
        pixel_offset = (raster_stroke_side*raster_offset.x+
            vec2(-raster_stroke_side.y,raster_stroke_side.x)*raster_offset.y)*raster_stroke_width;
    gl_Position.xy += pixel_offset*raster_pixel_scale*gl_Position.w;
    if (effect_depth_offset != 0.0)
        gl_Position.z = orthographic_depth_scale > 0.0 ? (z+effect_depth_offset-near_distance)*orthographic_depth_scale-1.0 :
            (1.0-2.0*near_distance/max(near_distance,z+effect_depth_offset))*gl_Position.w;
    current_clip = gl_Position;
    texture_coordinates = vec4(uv,light_uv); normal_alpha.w = alpha*trail_alpha;
    if (use_instance_uvs != 0) texture_coordinates.zw = texelFetch(instance_uvs,gl_VertexID+instance_uv_offset).rg;
    if (use_texture_uvs != 0) texture_coordinates.xy = texelFetch(instance_uvs,gl_VertexID+texture_uv_offset).rg;
    vec3 world_normal = model_right*normal.x + model_up*normal.y + model_forward*normal.z;
    normal_alpha.xyz = use_reflection_normals != 0 ? texelFetch(scene_reflections,gl_VertexID+reflection_normal_offset).rgb : world_normal;
    vec3 field_centers[4], field_colors[4];
    vec3 field_modulation = vec3(1);
    for (int lobe = 0; lobe < 4; ++lobe) { field_centers[lobe] = vec3(0); field_colors[lobe] = vec3(0); }
    if (use_reflection_field != 0) {
        int record = reflection_field_offset+gl_VertexID*9;
        for (int lobe = 0; lobe < 4; ++lobe) {
            field_centers[lobe] = texelFetch(scene_reflections,record+lobe*2).rgb;
            field_colors[lobe] = texelFetch(scene_reflections,record+lobe*2+1).rgb;
        }
        field_modulation = texelFetch(scene_reflections,record+8).rgb;
    }
    for (int lobe = 0; lobe < 4; ++lobe)
        reflection_payload[lobe] = vec4(field_centers[lobe],field_colors[lobe].r);
    reflection_payload[4] = vec4(field_colors[0].gb,field_colors[1].gb);
    reflection_payload[5] = vec4(field_colors[2].gb,field_colors[3].gb);
    reflection_payload[6] = vec4(field_modulation,0);
    float shade = directional_ambient != 0 && lighting_per_pixel == 0 ? clamp((1.0-dot(world_normal,ambient_direction))*0.5,0.0,1.0) : 1.0;
    vec3 ambient = ambient_color*shade;
    surface_payload[0] = vec4(world,ambient.x);
#if SCENE_SHADOW_VERTEX
    // Shadow reception is per-pixel only, so the vertex-lighting components
    // are free. They carry the camera-relative position: a triangle's plane
    // cannot be recovered by differentiating absolute world coordinates,
    // which are quantized far more coarsely than a pixel near the camera.
    surface_payload[1] = vec4(ambient.yz,relative.xy);
    surface_payload[2] = vec4(relative.z,vertex_color);
    // The direction the surface is taken to face for the angle light meets
    // it at rides in three components no fragment reads: a clip position's
    // depth is not used for motion, and the seventh reflection vector has
    // only three values to carry.
    vec3 shading = model_right*shading_normal.x + model_up*shading_normal.y + model_forward*shading_normal.z;
    current_clip.z = shading.x; previous_clip.z = shading.y; reflection_payload[6].w = shading.z;
#else
    surface_payload[1] = vec4(ambient.yz,vertex_dynamic.xy);
    surface_payload[2] = vec4(vertex_dynamic.z,vertex_color);
#endif
}
)GLSL";
// Shared classification keeps the layer composite and full-resolution repair
// complementary: an edge receives exactly one of them, never both.
const char* ParticleEdgeShader = R"GLSL(
uniform vec4 volume_mapping;
uniform int volume_edge_only;
bool particleDepthEdge(vec2 pixel) {
    vec2 base = floor((pixel-volume_mapping.zw)/volume_mapping.xy-0.5);
    ivec2 extent = textureSize(opaque_depth,0);
    float lo = texelFetch(opaque_depth,clamp(ivec2(pixel)-depth_snapshot_origin,ivec2(0),extent-1),0).r;
    float hi = lo;
    for (int y=0;y<2;++y) for(int x=0;x<2;++x) {
        vec2 center = (base+vec2(x,y)+0.5)*volume_mapping.xy+volume_mapping.zw;
        float z = texelFetch(opaque_depth,clamp(ivec2(center)-depth_snapshot_origin,ivec2(0),extent-1),0).r;
        lo=min(lo,z); hi=max(hi,z);
    }
    return hi-lo > max(1.e-7,(1.0-hi)*0.01);
}
)GLSL";
// Reuse the geometry/placement interface, but not world fragment shading.
// Linking this small consumer prunes unused vertex lighting/reflection outputs.
const std::string SceneImageFragmentShader = std::string(SceneLightingShader) + R"GLSL(
uniform sampler2D colortexture, image_display_backdrop;
uniform float image_display_gamma;
uniform bool image_encoded_overlay;
uniform ivec2 image_display_origin;
in vec4 normal_alpha, texture_coordinates;
in vec4 surface_payload[3];
layout(location=0) out vec4 color;
void main() {
    vec4 source = texture(colortexture,texture_coordinates.xy*texture_scale+texture_offset);
    float opacity = normal_alpha.w*material_alpha;
    source.rgb *= opacity*color_modulation*surface_payload[2].yzw*lighting_modulation;
    source.a *= opacity;
    vec4 backdrop = texelFetch(image_display_backdrop,ivec2(gl_FragCoord.xy)-image_display_origin,0);
    if (image_encoded_overlay) {
        // Modal storage is premultiplied display color, not a resolved linear
        // scene. Encode straight source radiance before coverage composition.
        vec3 encoded = source.a > 0.0 ?
            pow(max(source.rgb/source.a,vec3(0)),vec3(image_display_gamma))*source.a :
            pow(max(source.rgb,vec3(0)),vec3(image_display_gamma));
        color = vec4(encoded+backdrop.rgb*(1.0-source.a),source.a+backdrop.a*(1.0-source.a));
        return;
    }
    vec3 linear_backdrop = pow(max(backdrop.rgb,vec3(0)),vec3(1.0/image_display_gamma));
    color = vec4(pow(max(source.rgb+linear_backdrop*(1.0-source.a),vec3(0)),vec3(image_display_gamma)),
        source.a+backdrop.a*(1.0-source.a));
}
)GLSL";
const std::string SceneFragmentShader = std::string(SceneLightingShader) + R"GLSL(
uniform sampler2D colortexture, lightmaptexture;
// What becomes of what is drawn: nothing more; it is kept from past white, in
// a picture that could hold it; or it is left past white, and the whole picture
// is brought into range at the end.
uniform float scene_range;
// What was made to be looked at as it is stands where that last step will put
// it back, and white itself just short of white: a thing that glows is brighter
// than a white wall, whatever the display makes of the two. Each colour goes by
// itself, there and back, so that nothing changes its hue on the way.
vec3 sceneUnshown(vec3 shown,float least) {
    if (max(shown.r,max(shown.g,shown.b)) <= SCENE_SHOWN_KNEE) return shown;
    vec3 past = vec3(SCENE_SHOWN_KNEE)-(1.0-SCENE_SHOWN_KNEE)*log(clamp(1.0-shown,vec3(least),vec3(1.0))/(1.0-SCENE_SHOWN_KNEE));
    return mix(shown,past,greaterThan(shown,vec3(SCENE_SHOWN_KNEE)));
}
uniform sampler2D planar_texture;
uniform mat4 planar_projection;







in vec4 current_clip, previous_clip;
layout(location=1) out vec4 surface_motion; // XY displacement, Z history validity, W surface class
layout(location=4) out uint surface_identity;
uniform samplerBuffer scene_fog;
uniform samplerBuffer scene_fog_nodes;
uniform sampler3D scene_fog_field;
uniform vec4 fragment_mapping; // raster pixel -> owning scene pixel (scale, offset)
uniform float fog_field_range;
uniform vec2 fog_ray_density;
#if SCENE_FOG_MODE == 3
uniform sampler2DArray fog_intervals;
#endif
#if SCENE_DISPLAY_FOG
uniform usampler2D display_fog;
uniform int display_fog_active;
uniform vec4 display_fog_mapping;
#if SCENE_DISPLAY_FOG_ORACLE
layout(std430,binding=4) buffer DisplayFogOracle {
    uint audit_samples,audit_hits,audit_repairs,audit_excess,audit_peak;
};
#endif
#endif
uniform vec4 fog_field_color; // W selects scalar optical depth; RGB is shared fog color.
uniform int fog_debug;
// A test view: at 1 nothing baked lights anything. Lightmaps, the ambient
// light bodies are given, and the highlights of the mine's own fixed lamps
// all go, and what the dynamic emitters do is seen alone. What glows of
// itself is not lighting, and stays. At 2 the same goes for what is indoors
// only, where the level's lamps light in the baked light's place.
uniform float dynamic_light_only;
float sceneBakedOff() { return dynamic_light_only > 1.5 ? (sceneOutdoors() ? 0.0 : 1.0) : dynamic_light_only; }

uniform sampler2D opaque_depth;
uniform ivec2 depth_snapshot_origin;







uniform samplerBuffer scene_reflections;
uniform sampler2D specular_texture;

 // strength, exponent, lightmap mix, mask strength



in vec4 normal_alpha;
#define reflection_normal (normal_alpha.xyz)
#define vertex_alpha (normal_alpha.w)

in vec4 reflection_payload[7];
in vec4 surface_payload[3];
#define world_position (surface_payload[0].xyz)
#define ambient vec3(surface_payload[0].w,surface_payload[1].xy)
#if SCENE_SHADOW_RECEIVER
#define vertex_dynamic vec3(0)
#define shadow_relative vec3(surface_payload[1].zw,surface_payload[2].x)
#else
#define vertex_dynamic vec3(surface_payload[1].zw,surface_payload[2].x)
#endif
#define authored_color (surface_payload[2].yzw)
flat in ivec3 primitive_influences;
in vec4 texture_coordinates;
#define texcoord (texture_coordinates.xy)
#define lightcoord (texture_coordinates.zw)
layout(location=0) out vec4 color;
// Bloom consumes only fog protection. Surface class belongs to the separate
// depth-selected surface record, never this averaged coverage product.
layout(location=2) out float post_coverage;
uniform int surface_prepass, scene_occlusion_enabled;
uniform sampler2D scene_occlusion;
uniform float scene_occlusion_intensity, scene_highlight_gamma, scene_highlight_threshold;
uniform int scene_highlight_suppression;
)GLSL" + SceneFogIntersectionShader + R"GLSL(
vec3 scenePixelLighting(vec3 world) {
#if SCENE_UNIFORM_LIGHT_STORAGE
    if (polygon_light_table == 0)
        return sceneDynamicLighting(world,ivec2(influence_offset,influence_count));
#endif
    return sceneDynamicLighting(world,primitive_influences.xy);
}
#if SCENE_FOG_MODE == 3
// One header encodes up to two occupied forward-depth intervals, possibly
// from different volumes. A negative exit selects the second density; a
// negative first entry marks a column owned by the depth-curve repair.
float intervalDepth(vec4 record,float z) {
    vec2 path=max(min(vec2(z),abs(record.yw))-record.xz,vec2(0));
    return dot(path,mix(vec2(fog_ray_density.x),vec2(fog_ray_density.y),lessThan(record.yw,vec2(0))));
}
float repairedColumn(ivec2 p,int slice,float t) {
    vec4 q=texelFetch(scene_fog_field,ivec3(p,slice+1),0);
    return mix(q.y,q.x,t)+q.z*min(t*(1.-q.w),(1.-t)*q.w);
}
#endif
vec3 applySceneFog(vec3 radiance,out float transmission) {
    transmission = 1.0;
    // No medium can contribute: preserve transmission without constructing
    // a ray or clip-plane path for every fragment in a clear view.
    if (fog_enabled == 0 || (fog_volume_count == 0 && fog_exterior == 0)) return radiance;
#if SCENE_DISPLAY_FOG_ORACLE
    float predicted=-1.0;
    vec3 before_fog=radiance;
#endif
#if SCENE_FOG_MODE == 2 && SCENE_DISPLAY_FOG
    if(display_fog_active!=0 && fog_enabled==2) {
        vec2 uv=(gl_FragCoord.xy-display_fog_mapping.xy)*display_fog_mapping.zw;
        vec2 location=uv*vec2(textureSize(display_fog,0)-1)+.5;
        uvec4 rec=texelFetch(display_fog,ivec2(location),0);
        vec2 span=unpackHalf2x16(rec.x);
        float z=1.0/gl_FragCoord.w;
#if SCENE_DISPLAY_FOG_ORACLE
        bool compare=display_fog_active==2 && all(equal(ivec2(gl_FragCoord.xy)&ivec2(7),ivec2(3)));
        if(compare) atomicAdd(audit_samples,1u);
#endif
        if(z>=span.x && z<=span.y) {
            vec2 f=fract(location)-.5;
            vec2 v=unpackHalf2x16(rec.y)+f.x*unpackHalf2x16(rec.z)+f.y*unpackHalf2x16(rec.w);
            float amount=clamp(mix(v.x,v.y,(z-span.x)/(span.y-span.x)),0.0,1.0);
#if SCENE_DISPLAY_FOG_ORACLE
            if(compare) {predicted=amount; atomicAdd(audit_hits,1u);}
            else
#endif
            {
            transmission=1.0-amount;
            return mix(radiance,fog_field_color.rgb,amount);
            }
        }
    }
#endif
    vec3 delta = world_position-eye;
    float distance = length(delta);
    if (distance < 1.e-6) return radiance;
    float optical_depth = 0.0;
    vec3 weighted_color = vec3(0);
    bool refine_fog = true;
#if SCENE_FOG_MODE == 3
    {
        float z=max(0.0,dot(delta,camera_forward));
        vec2 uv=vec2(dot(delta,camera_right),dot(delta,camera_up))/max(z,1.e-6)*projection.xy+projection.zw;
        ivec2 dims=textureSize(scene_fog_field,0).xy;
        vec2 location=(uv*.5+.5)*vec2(dims)-.5, f=fract(location);
        ivec2 p=ivec2(floor(location));
        ivec2 a=clamp(p,ivec2(0),dims-1),b=clamp(p+1,ivec2(0),dims-1);
        vec4 r0=texelFetch(fog_intervals,ivec3(a,0),0),r1=texelFetch(fog_intervals,ivec3(b.x,a.y,0),0);
        vec4 r2=texelFetch(fog_intervals,ivec3(a.x,b.y,0),0),r3=texelFetch(fog_intervals,ivec3(b,0),0);
        vec4 d=vec4(intervalDepth(r0,z),intervalDepth(r1,z),intervalDepth(r2,z),intervalDepth(r3,z));
        bvec4 spill=lessThan(vec4(r0.x,r1.x,r2.x,r3.x),vec4(0));
        if(any(spill)) {
            float i=min(SCENE_CURVE_SLICES-1.,floor(sqrt(clamp(z/fog_field_range,0.,1.))*SCENE_CURVE_SLICES));
            float stepz=fog_field_range/(SCENE_CURVE_SLICES*SCENE_CURVE_SLICES);
            float t=clamp((z-i*i*stepz)/((2.*i+1.)*stepz),0.,1.);
            if(spill.x) d.x=repairedColumn(a,int(i),t);
            if(spill.y) d.y=repairedColumn(ivec2(b.x,a.y),int(i),t);
            if(spill.z) d.z=repairedColumn(ivec2(a.x,b.y),int(i),t);
            if(spill.w) d.w=repairedColumn(b,int(i),t);
        }
        float sum=mix(mix(d.x,d.y,f.x),mix(d.z,d.w,f.x),f.y);
        float lo=min(1.,min(min(d.x,d.y),min(d.z,d.w))),hi=min(1.,max(max(d.x,d.y),max(d.z,d.w)));
        // Eligible colors have components in [0,1], so optical depth is
        // the strongest channel in the original RGBA contrast test.
        refine_fog=hi-lo>max(1./255.,hi*.25);
        if(!refine_fog && fog_exterior==0) {
            float amount=clamp(sum,0.,1.); transmission=1.-amount;
            return mix(radiance,multiply_material!=0 ? vec3(1) : fog_additive!=0 ? vec3(0) : fog_field_color.rgb,amount);
        }
        optical_depth=sum; weighted_color=fog_field_color.rgb*sum;
    }
#endif
#if SCENE_FOG_MODE == 2
    {
        float z = max(0.0,dot(delta,camera_forward));
        vec2 uv = vec2(dot(delta,camera_right),dot(delta,camera_up))/max(z,1.e-6)*projection.xy+projection.zw;
        float slices = fog_field_color.w!=0.0 ? SCENE_CURVE_SLICES : SCENE_FOG_SLICES;
        float sample_index = min(slices-1.0,floor(sqrt(clamp(z/fog_field_range,0.0,1.0))*slices));
        float low_z = sample_index*sample_index/(slices*slices)*fog_field_range;
        float high_z = (sample_index+1.0)*(sample_index+1.0)/(slices*slices)*fog_field_range;
        float fraction = clamp((z-low_z)/(high_z-low_z),0.0,1.0);
        vec2 dimensions = vec2(textureSize(scene_fog_field,0).xy);
        vec2 location = (uv*0.5+0.5)*dimensions-0.5;
        vec2 base = floor(location), blend = fract(location);
        float layer = (sample_index+fraction+0.5)/(slices+1.0);
        vec4 integrated = vec4(0), minimum = vec4(1.e30), maximum = vec4(-1.e30);
        if (fog_field_color.w != 0.0) {
            float depth=0.0,low=1.e30,high=-1.e30;
            for (int y=0;y<2;++y) for (int x=0;x<2;++x) {
                ivec2 p=clamp(ivec2(base)+ivec2(x,y),ivec2(0),ivec2(dimensions)-1);
                vec4 rec=texelFetch(scene_fog_field,ivec3(p,int(sample_index)+1),0);
                float column=mix(rec.y,rec.x,fraction)+rec.z*min(fraction*(1.0-rec.w),(1.0-fraction)*rec.w);
                depth+=column*(x==0 ? 1.0-blend.x : blend.x)*(y==0 ? 1.0-blend.y : blend.y);
                float visible=min(column,1.0);
                low=min(low,visible); high=max(high,visible);
            }
            // A common color is factored out by the field producer. Preserve
            // that scalar contract through sampling; reconstruct color once.
            // Signed/HDR colors retain their component-wise contrast bounds.
            vec4 color=vec4(fog_field_color.rgb,1.0);
            integrated=color*depth;
            minimum=min(color*low,color*high); maximum=max(color*low,color*high);
        } else {
        for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
            vec4 column = texture(scene_fog_field,vec3((base+vec2(x,y)+0.5)/dimensions,layer));
            integrated += column*(x == 0 ? 1.0-blend.x : blend.x)*(y == 0 ? 1.0-blend.y : blend.y);
            vec4 visible = column/max(1.0,column.a);
            minimum = min(minimum,visible); maximum = max(maximum,visible);
        }
        }
        // Refine strong relative transitions, not ordinary smooth gradients.
        // This is a contrast heuristic, not a bound on unsampled thin features.
        // The absolute floor avoids chasing sub-code-value quantization noise.
        refine_fog = any(greaterThan(maximum-minimum,max(vec4(1.0/255.0),maximum*0.25)));
#if SCENE_DISPLAY_FOG_ORACLE
        if(predicted>=0.0 && refine_fog) atomicAdd(audit_repairs,1u);
#endif
        optical_depth = integrated.a; weighted_color = integrated.rgb;
    }
#endif
    // The field already contains the optical path. Construct a geometric ray
    // only for edge refinement or the separate exterior medium.
    if (refine_fog || fog_exterior != 0) {
    vec3 direction = delta/distance;
    // One ray setup for every boundary node; parallel axes never divide by zero.
    bvec3 parallel = lessThan(abs(direction),vec3(1.e-8));
    vec3 inverse_direction = 1.0/vec3(parallel.x ? 1.0 : direction.x,
        parallel.y ? 1.0 : direction.y,parallel.z ? 1.0 : direction.z);
    float start = 0.0;
    float origin_side = dot(vec4(eye,1),fog_path_plane);
    if (origin_side < 0.0) {
        float advance = dot(direction,fog_path_plane.xyz);
        start = advance > 0.0 ? min(distance,-origin_side/advance) : distance;
    }
    float interval = distance-start;
    float forward_scale = max(0.0,dot(direction,camera_forward));
    if (fog_exterior != 0) {
        float amount = clamp((interval*forward_scale-exterior_fog_range.x)/(exterior_fog_range.y-exterior_fog_range.x),0.0,1.0);
        transmission *= 1.0-amount;
        radiance = mix(radiance,multiply_material != 0 ? vec3(1) : (fog_additive != 0 ? vec3(0) : exterior_fog_color),amount);
    }
#if SCENE_FOG_MODE != 0
    if (refine_fog) {
    optical_depth = 0.0; weighted_color = vec3(0);
    for (int candidate = 0; candidate < fog_volume_count; ++candidate) {
        int entry = fog_volume_offset+candidate*4;
        int volume = texelFetch(scene_influences,entry).r;
        int view_nodes = texelFetch(scene_influences,entry+1).r;
        int view_count = texelFetch(scene_influences,entry+2).r;
        vec4 appearance = texelFetch(scene_fog,volume*3);
        vec4 low = texelFetch(scene_fog,volume*3+1), high = texelFetch(scene_fog,volume*3+2);
        if (!fogBounds(low.xyz,high.xyz,inverse_direction,parallel,distance)) continue;
        int winding = texelFetch(scene_influences,entry+3).r;
        float path = winding > 0 ? interval : 0.0;
        int node = 0;
        while (node < view_count) {
            int record = view_nodes+node*2;
            vec4 node_low = texelFetch(scene_fog_nodes,record), node_high = texelFetch(scene_fog_nodes,record+1);
            int count = int(node_high.w);
            if (!fogBounds(node_low.xyz,node_high.xyz,inverse_direction,parallel,distance)) {
                node = count > 0 ? node+1 : int(node_low.w); continue;
            }
            for (int triangle = 0; triangle < count; ++triangle) {
                int offset = int(high.w)+(int(node_low.w)+triangle)*4;
                float crossing;
                if (fogHit(texelFetch(scene_fog,offset),texelFetch(scene_fog,offset+1),texelFetch(scene_fog,offset+2),direction,crossing) &&
                    crossing > 1.e-5 && crossing < distance)
                    path += (distance-max(start,crossing))*(dot(texelFetch(scene_fog,offset+3).xyz,direction) > 0.0 ? 1.0 : -1.0);
            }
            ++node;
        }
        // Preserve the authored linear camera-forward depth law, while measuring
        // only the part of the ray actually inside connected fog space.
        float amount = clamp(path,0.0,interval)*forward_scale/appearance.w;
        optical_depth += amount; weighted_color += appearance.rgb*amount;
    }
    }
#endif
    }
    if (optical_depth > 0.0) {
        radiance = mix(radiance,multiply_material != 0 ? vec3(1) : (fog_additive != 0 ? vec3(0) : weighted_color/optical_depth),clamp(optical_depth,0.0,1.0));
        transmission *= 1.0-clamp(optical_depth,0.0,1.0);
    }
#if SCENE_DISPLAY_FOG_ORACLE
    if(predicted>=0.0) {
        float error=abs(predicted-(1.0-transmission));
        atomicMax(audit_peak,uint(round(error*16777216.0)));
        if(error>.0015) atomicAdd(audit_excess,1u);
        transmission=1.0-predicted;
        return mix(before_fog,fog_field_color.rgb,predicted);
    }
#endif
    return radiance;
}
)GLSL" + R"GLSL(
#if SCENE_COCKPIT
// The ship's own cockpit (gl_scene_cockpit.cpp). It is drawn in the camera's
// own space. What light reaches it is held at a small grid of points about
// the pilot: six volumes, three colours of the lamps' and three of the other
// emitters', one behind another in one texture. Each point holds the way its
// light leans, in the world's own directions, and its mean.
uniform sampler3D scene_cockpit_light;
uniform vec4 scene_cockpit_low;     // the grid's low corner; past it, one where light is shown as a screen shows it
uniform vec3 scene_cockpit_scale;   // one over its sides
uniform mat3 scene_cockpit_turn;    // the camera's space to the world's
uniform vec3 scene_cockpit_ambient; // what was baked where the ship is, or the instruments' own glow
float sceneCockpitArriving(vec3 at,float volume,vec3 facing) {
    vec4 held = texture(scene_cockpit_light,vec3(at.xy,(volume*float(COCKPIT_Z)+at.z)/float(COCKPIT_Z*6)));
    // From one way only it falls off as on a rounded edge, to nothing behind;
    // from every way alike it is the same whichever way a surface faces.
    float mean = max(held.w,0.0), lean = length(held.xyz);
    if (mean <= 1.e-7) return 0.0;
    float one_way = min(lean/mean,1.0), even = (1.0-one_way)/(1.0+one_way);
    float turned = lean > 1.e-7 ? .5+.5*dot(facing,held.xyz)/lean : .5;
    return mean*(even+(1.0-even)*(2.0+2.0*one_way)*pow(max(turned,1.e-4),1.0+2.0*one_way));
}
vec3 sceneCockpitLight(vec3 place,vec3 normal,vec3 baked) {
    vec3 t = clamp((place-scene_cockpit_low.xyz)*scene_cockpit_scale,vec3(0.0),vec3(1.0));
    vec3 at = vec3((t.xy*vec2(COCKPIT_X-1,COCKPIT_Y-1)+.5)/vec2(COCKPIT_X,COCKPIT_Y),t.z*float(COCKPIT_Z-1)+.5);
    vec3 facing = scene_cockpit_turn*normal;
    vec3 emitters = vec3(sceneCockpitArriving(at,3.0,facing),sceneCockpitArriving(at,4.0,facing),sceneCockpitArriving(at,5.0,facing));
    if (scene_cockpit_low.w == 0.0) return clamp(baked+emitters,vec3(0.0),vec3(1.0));
    // As sceneDynamicLighting: the squares of what each shows add up.
    vec3 lamps = sceneLampsShown(vec3(sceneCockpitArriving(at,0.0,facing),sceneCockpitArriving(at,1.0,facing),sceneCockpitArriving(at,2.0,facing)));
    return sqrt(baked*baked+min(emitters,vec3(1.0))+lamps*lamps);
}
#endif
void main() {
    vec2 material_uv=texcoord*texture_scale+texture_offset;
#if SCENE_SHADOW_RECEIVER
    // The triangle's own plane, taken before any discard or emitter loop.
    // Interpolated shading normals are not the plane the depth map saw.
    vec3 shadow_area = cross(dFdx(shadow_relative),dFdy(shadow_relative));
    scene_shadow_normal = shadow_area*inversesqrt(max(dot(shadow_area,shadow_area),1.e-30));
    if (dot(scene_shadow_normal,shadow_relative) > 0.0) scene_shadow_normal = -scene_shadow_normal;
    // Geometry that carries no direction of its own faces the way its plane does.
    vec3 shading = vec3(current_clip.z,previous_clip.z,reflection_payload[6].w);
    float carried = dot(shading,shading);
    scene_shading_normal = carried > 1.e-12 && scene_light_faceted == 0.0 ? shading*inversesqrt(carried) : scene_shadow_normal;
    // A face that is itself a lit panel carries a direction of twice the
    // length, and where the lamps light it keeps its baked light.
    scene_panel = carried > 2.25 && floor(draw_params[21].w) == 1.0 && sceneLampsFrom() == 2147483647 ? 1.0 : 0.0;
    if (dot(scene_shading_normal,scene_shadow_normal) < 0.0) scene_shading_normal = -scene_shading_normal;
    // Where a multisampled pixel's centre lies off the triangle, the centre's
    // position lies off it too: past the edge, behind the neighbouring wall,
    // and so in that wall's shadow. Ask about a point the triangle covers.
    scene_shadow_position = interpolateAtCentroid(surface_payload[0]).xyz;
    scene_lamp_face = primitive_influences.z;
#endif
#if SCENE_PARTICLE_LAYER
    vec2 scene_pixel = gl_FragCoord.xy*fragment_mapping.xy+fragment_mapping.zw;
    if (volume_edge_only != 0 && !particleDepthEdge(scene_pixel)) discard;
#else
    vec2 scene_pixel = gl_FragCoord.xy;
#endif
    vec4 base=use_texture != 0 ? texture(colortexture,material_uv) : vec4(base_color,1);
    // Image RGB already includes texture coverage. Apply only this draw's
    // opacity; the blend operation supplies ONE, not SRC_ALPHA.
    if (premultiplied_material) base.rgb *= vertex_alpha*material_alpha;
    base.a=(use_texture_alpha != 0 ? base.a : 1.0)*vertex_alpha*material_alpha;
    if (raster_stripe.x > 0.0) {
        float row = mod(floor(gl_FragCoord.y+raster_stripe.y),raster_stripe.x);
        base.a *= step(row/raster_stripe.x,raster_stripe.z);
    }
    if (soft_depth_range > 0.0) {
#if SCENE_EARLY_SOFT_ALPHA
        // Intersection fading can only reduce coverage, never rescue a
        // texture cutout. Avoid its depth read for already-rejected texels.
        if (base.a < alpha_cutoff) discard;
#endif
        ivec2 size = textureSize(opaque_depth,0);
        ivec2 pixel = clamp(ivec2(scene_pixel)-depth_snapshot_origin,ivec2(0),size-ivec2(1));
        float depth = texelFetch(opaque_depth,pixel,0).r;
        if (depth < 1.0) {
            float surface_depth = orthographic_depth_scale > 0.0 ? near_distance+2.0*depth/orthographic_depth_scale :
                near_distance/max(1.e-8,1.0-depth);
            float particle_depth = dot(world_position-eye,camera_forward);
            base.a *= clamp((surface_depth-particle_depth)/soft_depth_range,0.0,1.0);
        }
    }
    if(base.a < alpha_cutoff) discard;
    bool valid = motion_valid != 0 && current_clip.w > 1.e-6 && previous_clip.w > 1.e-6;
    surface_motion = valid ? vec4((current_clip.xy/current_clip.w-previous_clip.xy/previous_clip.w)*.5,1,0) : vec4(0);
    surface_motion.w = occlusion_class/255.0;
    surface_identity = motion_identity;
)GLSL" R"GLSL(    if (surface_prepass != 0) return;
    vec3 baked = vec3(1), illumination = vec3(1);
    vec3 trace_baked = vec3(0), trace_dynamic = vec3(0);
#if SCENE_HIGHLIGHTS
    if (specular_response.x > 0 && unlit == 0 && dot(reflection_normal,reflection_normal) > 1.e-6) {
        vec3 n = reflection_normal/max(length(reflection_normal),1.e-8);
        vec3 view_delta = eye-world_position;
        vec3 v = view_delta/max(length(view_delta),1.e-8);
        vec3 reflected = vec3(0);
        const float weights[4] = float[4](1.0,.66,.33,.25);
        if (use_reflection_field != 0) {
        vec3 field_colors[4] = vec3[4](
            vec3(reflection_payload[0].w,reflection_payload[4].xy),
            vec3(reflection_payload[1].w,reflection_payload[4].zw),
            vec3(reflection_payload[2].w,reflection_payload[5].xy),
            vec3(reflection_payload[3].w,reflection_payload[5].zw));
        for (int lobe = 0; lobe < 4; ++lobe) {
            vec3 delta = reflection_payload[lobe].xyz-world_position;
            vec3 direction = delta/max(length(delta),1.e-8);
            reflected += field_colors[lobe]*pow(max(0.0,dot(v,direction)),specular_response.y);
        }
        }
        // Four ranked authored lobes are a content convention, not a limit on
        // the shared dynamic emitter list.
        for (int i = 0; use_reflection_field == 0 && i < min(reflection_count,4); ++i) {
            vec3 incident = world_position-texelFetch(scene_reflections,reflection_offset+i*2).rgb;
            float distance = length(incident);
            if (distance <= 1.e-8) continue;
            float response = pow(max(0.0,dot(v,reflect(incident/distance,n))),specular_response.y);
            reflected += texelFetch(scene_reflections,reflection_offset+i*2+1).rgb*response*weights[i];
        }
        reflected *= static_specular_strength*(1.0-sceneBakedOff());
        // The emitters add theirs to this as their light is gathered, below.
        scene_highlight_wanted = true;
        scene_highlight_normal = n; scene_highlight_view = v;
        scene_highlight_power = specular_response.y;
        scene_highlight_sum = reflected;
    }
#endif
#if SCENE_COCKPIT
    if (unlit == 0) {
        vec3 n = reflection_normal/max(length(reflection_normal),1.e-8);
        float shade = directional_ambient != 0 ? clamp((1.0-dot(n,ambient_direction/max(length(ambient_direction),1.e-8)))*.5,0.0,1.0) : 1.0;
        illumination = sceneCockpitLight(world_position,n,scene_cockpit_ambient*shade);
    }
#else
    if (unlit == 0) {
        baked = use_lightmap != 0 ? texture(lightmaptexture,lightcoord*light_scale).rgb : vec3(1);
        illumination = use_lightmap != 0 ? baked : ambient;
        if (use_lightmap == 0 && directional_ambient != 0 && lighting_per_pixel != 0) {
            vec3 n = reflection_normal/max(length(reflection_normal),1.e-8);
            vec3 direction = ambient_direction/max(length(ambient_direction),1.e-8);
            illumination *= clamp((1.0-dot(n,direction))*.5,0.0,1.0);
        }
        trace_baked = illumination;
#if SCENE_SHADOW_RECEIVER
        // A face that is itself a lit panel keeps the light the level gave
        // it, its lamp's own colour among it: that is what shows it lit.
        if (scene_panel == 0.0)
#endif
        illumination *= 1.0-sceneBakedOff();
#if SCENE_HIGHLIGHTS
        // A shiny surface's emitters are gone over for its highlight even where their light is taken from its corners.
        vec3 dynamic_color = lighting_per_pixel != 0 || scene_highlight_wanted ? scenePixelLighting(world_position) : vec3(0);
        if (lighting_per_pixel == 0) dynamic_color = vertex_dynamic;
#else
        vec3 dynamic_color = lighting_per_pixel != 0 ? scenePixelLighting(world_position) : vertex_dynamic;
#endif
        trace_dynamic = dynamic_color;
#if SCENE_SHADOW_RECEIVER
        if (sceneLightResponds()) illumination = sqrt(max(illumination*illumination+dynamic_color,vec3(0))); else
#endif
        illumination = clamp(illumination+dynamic_color,vec3(0),vec3(1));
    }
#endif
    color=vec4(base.rgb*color_modulation*authored_color*illumination*lighting_modulation,base.a);
    bool light_left = false;   // whether its light is as it fell, past white where it was
#if SCENE_HIGHLIGHTS
    if (scene_highlight_wanted) {
        vec3 reflected = scene_highlight_sum;
        // Without baked light there is none to hold a dynamic highlight back by.
        reflected *= mix(vec3(1),clamp(use_reflection_field != 0 ? reflection_payload[6].xyz : baked,vec3(0),vec3(1)),
            specular_response.z*(1.0-sceneBakedOff()));
        float mask = texture(specular_texture,material_uv).a;
#if SCENE_SHADOW_RECEIVER
        if (sceneLightResponds()) {
            vec3 shown = min(sqrt(max(reflected,vec3(0)))*specular_response.x,vec3(1))*clamp(mask*specular_response.w*vertex_alpha,0.0,1.0);
            color.rgb = sqrt(color.rgb*color.rgb+shown*shown);
        } else
#endif
        color.rgb += clamp(reflected*specular_response.x,vec3(0),vec3(1))*
            clamp(mask*specular_response.w*vertex_alpha,0.0,1.0);
    }
#endif
#if SCENE_SHADOW_RECEIVER
    if (unlit == 0 && multiply_material == 0 && sceneLightResponds()) {
        // Rounded it shows how light that strong looks. Where the rounding
        // is left to the whole picture, that look is traced back to the light
        // that would be rounded to it, colour by colour, as far as it goes.
        light_left = scene_range == 2.0 && scene_panel == 0.0;
        color.rgb = sceneLightRounded(color.rgb);
        if (light_left) color.rgb = sceneUnshown(color.rgb,1.e-6);
    }
#elif SCENE_COCKPIT
    if (unlit == 0 && multiply_material == 0 && scene_cockpit_low.w != 0.0) color.rgb = sceneLightRounded(color.rgb);
#endif
    if (multiply_material != 0) color.rgb = mix(vec3(1),color.rgb,color.a);
    vec3 surface_radiance = unlit != 0 ? vec3(0) : color.rgb;
    if (planar_material != 0) {
        if (planar_image != 0) {
            vec4 projected = planar_projection*vec4(world_position,1);
            vec2 uv = projected.xy/projected.w*.5+.5;
            vec3 reflected = texture(planar_texture,uv).rgb;
            if (light_left) reflected = sceneUnshown(reflected,.002);
            // Descent draws the lit mirror coating at the depth boundary
            // and again with translucent walls. Compose both equal layers
            // analytically; the reflected scene is still sampled only once.
            // A glowing coating covers nothing: both its layers add their light.
            float film_transmission = (1.0-base.a)*(1.0-base.a);
            float film_share = planar_material > 1 ? 2.0*base.a : 1.0-film_transmission;
            color.rgb = planar_material > 1 ? reflected+color.rgb*film_share : mix(color.rgb,reflected,film_transmission);
            // Only the physical film receives this camera's surface AO. The
            // reflected radiance is not illumination on the mirror polygon.
            surface_radiance *= film_share;
        }
        color.a = 1.0;
    }
    float transmission;
    color.rgb = applySceneFog(color.rgb,transmission);
    if (fog_debug != 0 && fog_enabled != 0) color.rgb = vec3(1.0-transmission);
    // Unlit radiance has no AO-eligible component; multiply materials do not
    // apply the surface AO correction either. Do not sample it for those draws.
    if (scene_occlusion_enabled != 0 && unlit == 0 && multiply_material == 0) {
        vec4 estimate = texture(scene_occlusion,scene_pixel/scene_raster_extent);
        float ao = clamp(estimate.x,0,1);
        if (scene_highlight_suppression != 0) {
            vec3 display_color = pow(max(color.rgb,vec3(0)),vec3(scene_highlight_gamma));
            float brightness = max(max(display_color.r,display_color.g),display_color.b);
            ao = mix(ao,1,clamp((brightness-scene_highlight_threshold)/max(1-scene_highlight_threshold,.0001),0,1));
        }
        color.rgb += surface_radiance*transmission*(pow(ao,scene_occlusion_intensity)-1);
    }
    post_coverage = 1.0-transmission;
    if (scene_range == 2.0) {
        // Of what lets something through, what is behind makes the rest of the
        // brightness: the less it covers, the less it is moved.
        float covers = clamp(color.a,0.0,1.0);
        if (!light_left && multiply_material == 0) {
            if (premultiplied_material) color.rgb = covers > 0.0 ? sceneUnshown(color.rgb/covers,SCENE_SHOWN_LEAST)*covers : color.rgb;
            else color.rgb = mix(color.rgb,sceneUnshown(color.rgb,SCENE_SHOWN_LEAST),covers*covers*covers*covers);
        }
        color = vec4(max(color.rgb,vec3(0.0)),covers);
    } else if (scene_range == 1.0) color = clamp(color,vec4(0.0),vec4(1.0));
#if SCENE_SHADOW_RECEIVER
#if SCENE_SHADOW_DEBUG
    if (unlit == 0) color.rgb = scene_shadow_trace;
#endif
)GLSL" R"GLSL(    // Inspection views of what the angle is asked of: the direction the
    // surface carries, its triangle's own plane, or how far off it is (in
    // sixteens of a unit, sixteenths, and what is left of a sixteenth).
#if SCENE_SHADING_DEBUG == 1
    if (unlit == 0) color.rgb = .5+.5*scene_shading_normal;
#elif SCENE_SHADING_DEBUG == 11
    // Inspection view: the bounced light alone, as it is shown.
    if (unlit == 0) color.rgb = sceneLampsShown(scene_bounced);
#elif SCENE_SHADING_DEBUG == 12
    // The same as light, by its root.
    color.rgb = unlit == 0 ? sqrt(clamp(scene_bounced,vec3(0.0),vec3(1.0))) : vec3(0.0);
#elif SCENE_SHADING_DEBUG == 2
    if (unlit == 0) color.rgb = .5+.5*scene_shadow_normal;
#elif SCENE_SHADING_DEBUG == 4
    if (unlit == 0) color.rgb = scene_facing_trace;
#elif SCENE_SHADING_DEBUG == 5
    // The light a surface is given before any emitter's: baked, or its ambient.
    color.rgb = unlit == 0 ? trace_baked : vec3(1.0,0.0,1.0);
#elif SCENE_SHADING_DEBUG == 6
    // The emitters' light alone: the root of a quarter of it, to keep what is past full and what is dim.
    color.rgb = unlit == 0 ? sqrt(clamp(trace_dynamic*.25,vec3(0.0),vec3(1.0))) : vec3(1.0,0.0,1.0);
#elif SCENE_SHADING_DEBUG == 7
    // Counts: emitters reaching this point visibly and emitters in its face's list, in sixty-fourths; those asked of a map, in sixteenths.
    color.rgb = unlit == 0 ? scene_count_trace/vec3(64.0,64.0,16.0) : vec3(1.0,0.0,1.0);
#elif SCENE_SHADING_DEBUG == 8
    // Counts, in sixteenths: emitters asked of a map in full, in half the directions, and once.
    color.rgb = unlit == 0 ? scene_count_trace/16.0 : vec3(1.0,0.0,1.0);
#elif SCENE_SHADING_DEBUG == 10
    color.rgb = unlit == 0 ? clamp(scene_mover_trace*vec3(.375,.25,.25),vec3(0.0),vec3(1.0)) : vec3(1.0,0.0,1.0);  // a sixty-fourth to a name, a thirty-second to each of the others
#elif SCENE_SHADING_DEBUG == 9
    color.rgb = unlit == 0 ? sqrt(clamp(scene_mover_trace*vec3(.25,.25,4.0),vec3(0.0),vec3(1.0))) : vec3(1.0,0.0,1.0);
#elif SCENE_SHADING_DEBUG == 3
    if (unlit == 0) {
        float away = length(shadow_relative);
        color.rgb = vec3(floor(away/16.0)/255.0,floor(mod(away,16.0)*16.0)/255.0,fract(away*16.0));
    }
#endif
#if SCENE_BOUNCE
#if SCENE_BOUNCE_DEBUG
    // Inspection view: the bounced light alone, times a stated gain.
    color.rgb = unlit == 0 ? scene_bounce_trace*SCENE_BOUNCE_GAIN : vec3(0.0);
#endif
#endif
#endif
}
)GLSL";
}

// Capture-only numerical audit: compare actual GPU texels with the independent
// double-precision CPU boundary integrator. Never part of a timing capture.
static void AuditSceneFogField(const d3scene::View& view,const d3scene::Camera& camera,
    const std::vector<d3scene::FogVolume>& volumes,const std::vector<uint32_t>& candidates,
    int width,int height,float range,bool scalar_field,const d3scene::Vec3& color,
    const float* intervals=nullptr) {
    const int slices=FogDepthSlices(scalar_field);
    std::vector<float> texels(size_t(width)*height*(slices+1)*4);
    glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
    glGetTexImage(GL_TEXTURE_3D,0,GL_RGBA,GL_FLOAT,texels.data());
    const float tint[4]={color.x,color.y,color.z,1.f};
    double interior_error=0; unsigned interior_samples=0,curved_samples=0;
    int worst_column_x=0,worst_column_y=0,worst_cell=0;
    float worst_t=0,worst_record[4]{};
    double worst_interior_expected=0,worst_interior_actual=0;
    std::vector<int> winding;
    for (auto index : candidates) winding.push_back(d3scene::fogWinding(volumes[index],camera.transform.position));
    uint32_t random = 12345;
    double maximum_error = 0,maximum_union_error = 0,maximum_reference_disagreement = 0; unsigned samples = 0;
    int worst_x = 0,worst_y = 0,worst_slice = 0,worst_channel = 0;
    double worst_expected = 0,worst_actual = 0;
    d3scene::Vec3 worst_endpoint;
    float worst_start = 0;
    for (int column = 0; column < 64; ++column) {
        random = random*1664525u+1013904223u; const int x = (random>>8)%width;
        random = random*1664525u+1013904223u; const int y = (random>>8)%height;
        const auto& p = camera.projection; const auto& c = camera.transform;
        const float rx = ((x+.5f)/width*2-1-p.x_offset)/p.x_scale;
        const float ry = ((y+.5f)/height*2-1-p.y_offset)/p.y_scale;
        const d3scene::Vec3 ray{c.forward.x+c.right.x*rx+c.up.x*ry,
            c.forward.y+c.right.y*rx+c.up.y*ry,c.forward.z+c.right.z*rx+c.up.z*ry};
        const float ray_length = std::sqrt(ray.x*ray.x+ray.y*ray.y+ray.z*ray.z);
        const float forward = ray.x*c.forward.x+ray.y*c.forward.y+ray.z*c.forward.z;
        const float* spans=intervals ? intervals+(size_t(y)*width+x)*4 : nullptr;
        const bool analytic=spans && spans[0]>=0.f;
        const auto interval_depth=[&](float z) {
            float amount=0.f;
            for(int k : {0,2}) {
                const float end=spans[k+1];
                const auto v=end<0 ? candidates.back() : candidates.front();
                amount+=(std::max)(0.f,(std::min)(z,std::abs(end))-spans[k])/volumes[v].depth;
            }
            return amount;
        };
        if (scalar_field) for (int j=1;j<=slices;++j) {
            const float* r=texels.data()+((size_t(j)*height+y)*width+x)*4;
            // Check real between-knot values, including the stored turning
            // point, against sorted double-precision ray crossings on the CPU.
            for (float t : {.37f,analytic ? .73f : r[3]}) {
                if (!(t>0 && t<1)) continue;
                const float z=range*((j-1)*(j-1)+t*(2*j-1))/(slices*slices);
                const d3scene::Vec3 endpoint{c.position.x+ray.x*z/forward,c.position.y+ray.y*z/forward,c.position.z+ray.z*z/forward};
                const float start=d3scene::fogRayStart(view,endpoint);
                double expected=0;
                for (size_t i=0;i<candidates.size();++i) {
                    const auto& v=volumes[candidates[i]];
                    const d3scene::Vec3 direction{ray.x/ray_length,ray.y/ray_length,ray.z/ray_length};
                    expected+=d3scene::fogOccupiedRayLength(v,c.position,direction,z*ray_length/forward,winding[i],start)*forward/(ray_length*v.depth);
                }
                const float actual=analytic ? interval_depth(z) :
                    r[1]+(r[0]-r[1])*t+r[2]*std::min(t*(1-r[3]),(1-t)*r[3]);
                if (!std::isfinite(actual)) Error("Non-finite interior fog value");
                if(std::abs(expected-actual)>interior_error) {
                    interior_error=std::abs(expected-actual);
                    worst_column_x=x;worst_column_y=y;worst_cell=j;worst_t=t;
                    worst_interior_expected=expected;worst_interior_actual=actual;
                    std::copy_n(analytic ? spans : r,4,worst_record);
                }
                ++interior_samples; if(!analytic && r[2]!=0) ++curved_samples;
            }
        }
        for (int probe : {0,1,4,12,24,40,55,64}) {
            const int slice = probe*slices/64;
            const float z = range*float(slice*slice)/float(slices*slices);
            const d3scene::Vec3 endpoint{c.position.x+ray.x*z/forward,c.position.y+ray.y*z/forward,c.position.z+ray.z*z/forward};
            const float start = d3scene::fogRayStart(view,endpoint);
            double expected[4] = {};
            double occupied_expected[4] = {};
            for (size_t i = 0; i < candidates.size(); ++i) {
                const auto& volume = volumes[candidates[i]];
                const double amount = d3scene::fogSegmentLength(volume,c.position,endpoint,winding[i]>0,start)*forward/ray_length/volume.depth;
                expected[0] += amount*volume.color.x; expected[1] += amount*volume.color.y;
                expected[2] += amount*volume.color.z; expected[3] += amount;
                const double occupied = d3scene::fogOccupiedLength(volume,c.position,endpoint,winding[i],start)*forward/ray_length/volume.depth;
                occupied_expected[0] += occupied*volume.color.x; occupied_expected[1] += occupied*volume.color.y;
                occupied_expected[2] += occupied*volume.color.z; occupied_expected[3] += occupied;
            }
            const size_t offset = ((size_t(slice)*height+y)*width+x)*4;
            for (int channel = 0; channel < 4; ++channel) {
                const float actual = analytic ? interval_depth(z)*tint[channel] :
                    scalar_field ? texels[offset]*tint[channel] : texels[offset+channel];
                if (!std::isfinite(actual)) Error("Non-finite fog field texel");
                const double error = std::abs(actual-expected[channel]);
                maximum_union_error = (std::max)(maximum_union_error,std::abs(actual-occupied_expected[channel]));
                maximum_reference_disagreement = (std::max)(maximum_reference_disagreement,std::abs(expected[channel]-occupied_expected[channel]));
                if (error > maximum_error) {
                    maximum_error = error; worst_x = x; worst_y = y; worst_slice = slice; worst_channel = channel;
                    worst_expected = expected[channel]; worst_actual = actual;
                    worst_endpoint = endpoint; worst_start = start;
                }
            }
            ++samples;
        }
    }
    AutomatedCaptureLog("scene fog field audit samples=%u max_optical_error=%.9g",samples,maximum_error);
    if(interior_samples) AutomatedCaptureLog("scene fog interior audit samples=%u curved=%u max_occupied_error=%.9g",
        interior_samples,curved_samples,interior_error);
    if(interior_samples) AutomatedCaptureLog("scene fog interior worst cell=%d,%d,%d t=%.8g end=%.8g begin=%.8g bend=%.8g at=%.8g expected=%.8g actual=%.8g",
        worst_column_x,worst_column_y,worst_cell,worst_t,worst_record[0],worst_record[1],worst_record[2],worst_record[3],worst_interior_expected,worst_interior_actual);
    AutomatedCaptureLog("scene fog field audit worst=(%d,%d,%d,%d) expected=%.9g actual=%.9g",worst_x,worst_y,worst_slice,worst_channel,worst_expected,worst_actual);
    AutomatedCaptureLog("scene fog occupancy audit max_field_error=%.9g max_signed_reference_disagreement=%.9g",maximum_union_error,maximum_reference_disagreement);
    for (size_t i = 0; i < candidates.size(); ++i) {
        const auto& volume = volumes[candidates[i]];
        const float signed_length = d3scene::fogSegmentLength(volume,camera.transform.position,worst_endpoint,winding[i]>0,worst_start);
        const float occupied_length = d3scene::fogOccupiedLength(volume,camera.transform.position,worst_endpoint,winding[i],worst_start);
        if (signed_length != 0 || occupied_length != 0)
            AutomatedCaptureLog("scene fog audit contribution volume=%u winding=%d signed_length=%.9g occupied_length=%.9g endpoint=%.9g,%.9g,%.9g",
                candidates[i],winding[i],signed_length,occupied_length,worst_endpoint.x,worst_endpoint.y,worst_endpoint.z);
    }
}

void GL4Renderer::SceneDepthSnapshot::Destroy() {
    if (texture) glDeleteTextures(1,&texture);
    if (framebuffer) glDeleteFramebuffers(1,&framebuffer);
    texture = framebuffer = 0; width = height = 0;
}
void GL4Renderer::SceneFogGpu::Destroy() {
    if (texture) glDeleteTextures(1,&texture);
    if (buffer) glDeleteBuffers(1,&buffer);
    texture = buffer = 0;
}
const char* GL4Renderer::SceneLightingSource() { return SceneLightingShader; }
std::string GL4Renderer::SceneLightResponseDefinitions() {
    const auto value = [](const char* define,const char* name,float fallback) {
        const int at = FindArg(const_cast<char*>(name));
        return std::string("#define ")+define+" "+std::to_string(at && at+1 < MAX_ARGS ? std::max(0.f,float(std::atof(GameArgs[at+1]))) : fallback)+"\n";
    };
    return value("SCENE_LIGHT_EXPOSURE","-lamp-exposure",1.1f)+value("SCENE_LIGHT_TOE","-lamp-toe",.0005f)+value("SCENE_LIGHT_KNEE","-lamp-knee",.75f)+value("SCENE_LIGHT_SPILL","-lamp-spill",1.5f)+
        value("SCENE_LAMP_HIGHLIGHT","-lamp-highlight",.03f);
}

void GL4Renderer::RetireScene() {
    const auto lifetime = scene_asset_lifetime;
    const auto pages = scene_geometry_pages.size(), images = scene_images.size(), views = scene_view_images.size();
    DestroySceneResources();
    if (scene_asset_lifetime || !scene_geometry_pages.empty() || !scene_images.empty() ||
        !scene_view_images.empty() || scene_view_history.size() || !scene_depth_snapshots.empty() ||
        !scene_rooms.empty() || !scene_models.empty() || !scene_terrain.empty() || scene_meshes.size() ||
        !scene_frame_owner.expired() || scene_draw_buffer || scene_view_buffer || scene_fog_assets.size() ||
        scene_empty_fog.texture || scene_empty_fog.buffer)
        Error("Scene retirement left live world resources");
    AutomatedCaptureLog("scene retirement gpu lifetime=%llu pages=%u images=%u views=%u remaining=0",
        lifetime,unsigned(pages),unsigned(images),unsigned(views));
}

void GL4Renderer::DestroySceneResources() {
    scene_display_backdrop.Destroy();
    for (auto& image : scene_view_images) image.second.Destroy();
    scene_view_images.clear();
    scene_view_history.clear();
    scene_motion = {}; completed_scene_motion = {};
    scene_temporal_reset = true;
    for (auto& image : scene_images) if (image.second.texture) glDeleteTextures(1,&image.second.texture);
    scene_images.clear();
    for (auto& sampler : scene_samplers) {
        if (sampler.sampler) glDeleteSamplers(1,&sampler.sampler);
        sampler = {};
    }
    scene_rooms.clear();
    for (auto& model : scene_models) for (auto& part : model)
        if (part.material_indices) glDeleteBuffers(1,&part.material_indices);
    scene_models.clear();
    scene_terrain.clear();
    scene_meshes.clear([](SceneMeshGpu&) {});
    for (auto& page : scene_geometry_pages) {
        if (page.vao) glDeleteVertexArrays(1,&page.vao);
        if (page.buffer) glDeleteBuffers(1,&page.buffer);
    }
    scene_geometry_pages.clear(); scene_geometry_allocator.clear();
    scene_fog_assets.clear([](SceneFogGpu& fog) { fog.Destroy(); });
    scene_empty_fog.Destroy();
    if (scene_fog_nodes_texture) glDeleteTextures(1,&scene_fog_nodes_texture);
    scene_fog_nodes_texture = 0;
    if (scene_fog_field_texture) glDeleteTextures(1,&scene_fog_field_texture);
    scene_fog_field_texture = 0;
    if(scene_fog_intervals) glDeleteTextures(1,&scene_fog_intervals);
    scene_fog_intervals=0; scene_interval_width=scene_interval_height=0;
    if(display_fog_image) glDeleteTextures(1,&display_fog_image);
    display_fog_image=0; display_fog_width=display_fog_height=0;
    scene_fog_field_width = scene_fog_field_height = 0;
    if (scene_fog_tile_buffer) glDeleteBuffers(1,&scene_fog_tile_buffer);
    scene_fog_tile_buffer=0; scene_fog_tile_capacity=0;
    scene_fog_tile_words=scene_fog_tile_max_stride=0;
    scene_view_fog = {}; scene_view_fog_volumes.clear();
    scene_lights_overflowed = false;
    for (auto& depth : scene_depth_snapshots) depth.second.Destroy();
    scene_depth_snapshots.clear();
    if (scene_light_buffer) glDeleteBuffers(1,&scene_light_buffer);
    if (scene_influence_buffer) glDeleteBuffers(1,&scene_influence_buffer);
    if (scene_light_texture) glDeleteTextures(1,&scene_light_texture);
    if (scene_influence_texture) glDeleteTextures(1,&scene_influence_texture);
    if (scene_nowhere_buffer) glDeleteBuffers(1,&scene_nowhere_buffer);
    scene_nowhere_buffer = 0;
    if (scene_uv_buffer) glDeleteBuffers(1,&scene_uv_buffer);
    if (scene_uv_texture) glDeleteTextures(1,&scene_uv_texture);
    scene_uv_buffer = scene_uv_texture = 0;
    if (scene_draw_buffer) glDeleteBuffers(1,&scene_draw_buffer);
    scene_draw_buffer = 0;
    if (scene_view_buffer) glDeleteBuffers(1,&scene_view_buffer);
    scene_view_buffer = 0;
    scene_draw_packets.clear(); scene_draw_records.clear(); scene_room_bindings.clear();
    scene_influence_records.clear();
    scene_surface_ranges.clear();
    scene_part_ranges.clear();
    if (scene_position_buffer) glDeleteBuffers(1,&scene_position_buffer);
    if (scene_position_texture) glDeleteTextures(1,&scene_position_texture);
    scene_position_buffer = scene_position_texture = 0;
    scene_mesh_position_ranges.clear();
    if (scene_reflection_buffer) glDeleteBuffers(1,&scene_reflection_buffer);
    if (scene_reflection_texture) glDeleteTextures(1,&scene_reflection_texture);
    scene_reflection_buffer = scene_reflection_texture = 0;
    scene_reflection_assets.clear(); scene_reflection_dependencies.clear();
    scene_light_buffer = scene_influence_buffer = scene_light_texture = scene_influence_texture = 0;
    scene_frame_owner.reset();
    scene_draw_record_bytes = 0;
    scene_asset_lifetime = 0;
}
void GL4Renderer::DestroyScenePrograms() {
    DestroySceneShadows();
    // Programs and their uniform locations belong to the GL context, never
    // to an individual level, save, image target or published scene.
    scene_sample_resolve_verified = false;
    prepared_fog_samples = -1;
    prepared_level_family = -1; lighting_programs_ready = false;
    for (auto& program : scene_programs) program.shader.Destroy();
    display_fog_program.Destroy();
    for (auto& program : scene_fog_field_programs) program.shader.Destroy();
    scene_fog_tile_program.Destroy();
    scene_volume_composite.Destroy(); scene_volume_rectangle = -1;
    if (scene_volume_sampler) glDeleteSamplers(1,&scene_volume_sampler);
    scene_volume_sampler = 0;
    scene_image_compositor.Destroy();
    scene_ao_debug_shader.Destroy();
}

void GL4Renderer::BindSceneImage(const d3scene::ImageAsset& image,int unit,bool wrap,bool baked,d3scene::TextureFilter sampling) {
    auto& gpu = scene_images[image.id().slot];
    glActiveTexture(GL_TEXTURE0+unit);
    if (gpu.id != image.id()) {
        PERF_MARKER_SCOPE("Scene.UploadImage");
        if (!gpu.texture) glGenTextures(1,&gpu.texture);
        glBindTexture(GL_TEXTURE_2D,gpu.texture);
        const auto width = image.paddedExtent() ? image.paddedExtent() : image.extent(0).width;
        const auto height = image.paddedExtent() ? image.paddedExtent() : image.extent(0).height;
        const auto levels = image.generatedLevels() ? image.generatedLevels() : uint32_t(image.mipCount());
        const bool same_storage = gpu.width == width && gpu.height == height && gpu.levels == levels;
        glPixelStorei(GL_UNPACK_ALIGNMENT,1);
        for (size_t level = 0; level < image.mipCount(); ++level) {
            const auto mip = image.extent(level);
            const uint32_t width = image.paddedExtent() ? image.paddedExtent() : mip.width;
            const uint32_t height = image.paddedExtent() ? image.paddedExtent() : mip.height;
            const auto* pixels = image.pixels(level).data();
            if (image.format() != d3scene::ImageFormat::RGBA8 || image.paddedExtent()) {
                scene_image_upload.resize(size_t(width)*height*4);
                if (image.paddedExtent()) std::fill(scene_image_upload.begin(),scene_image_upload.end(),0);
                const size_t source_bytes = image.format() == d3scene::ImageFormat::RGBA8 ? 4 : 2;
                for (uint32_t y = 0; y < mip.height; ++y)
                    d3scene::expandImageRgba(image.format(),pixels+size_t(y)*mip.width*source_bytes,
                        mip.width,scene_image_upload.data()+size_t(y)*width*4);
                pixels = scene_image_upload.data();
            }
            if (same_storage)
                glTexSubImage2D(GL_TEXTURE_2D,static_cast<GLint>(level),0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
            else
                glTexImage2D(GL_TEXTURE_2D,static_cast<GLint>(level),GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        }
        if (!same_storage) glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,levels-1);
        if (image.generatedLevels()) glGenerateMipmap(GL_TEXTURE_2D);
        glPixelStorei(GL_UNPACK_ALIGNMENT,2);
        gpu.id = image.id(); gpu.width = width; gpu.height = height; gpu.levels = levels;
    } else glBindTexture(GL_TEXTURE_2D,gpu.texture);
    const bool filter = sampling == d3scene::TextureFilter::Default ? baked || OpenGL_preferred_state.filtering :
        sampling == d3scene::TextureFilter::Linear;
    const bool mip = !baked && OpenGL_preferred_state.mipping && (image.generatedLevels() > 1 || image.mipCount() > 1);
    BindSceneSampler(unit,wrap,filter,mip);
}
void GL4Renderer::BindSceneSampler(int unit,bool wrap,bool filter,bool mip) {
    const int sampling = int(wrap)|(int(filter)<<1)|(int(mip)<<2);
    const float anisotropy = mip ? std::min(OpenGL_max_anisotropy,std::max(1.f,static_cast<float>(OpenGL_preferred_state.anisotropy))) : 1;
    // Sampling belongs to a binding, not to image storage: one image may be
    // read with different policies on multiple units in the same draw.
    auto& sampler = scene_samplers[sampling];
    if (!sampler.sampler) {
        glGenSamplers(1,&sampler.sampler);
        glSamplerParameteri(sampler.sampler,GL_TEXTURE_WRAP_S,wrap ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        glSamplerParameteri(sampler.sampler,GL_TEXTURE_WRAP_T,wrap ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        glSamplerParameteri(sampler.sampler,GL_TEXTURE_MAG_FILTER,filter ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(sampler.sampler,GL_TEXTURE_MIN_FILTER,mip ? (filter ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST) : (filter ? GL_LINEAR : GL_NEAREST));
    }
    if (sampler.anisotropy != anisotropy) {
        if (OpenGL_max_anisotropy > 1)
            glSamplerParameterf(sampler.sampler,GL_TEXTURE_MAX_ANISOTROPY_EXT,anisotropy);
        sampler.anisotropy = anisotropy;
    }
    glBindSampler(unit,sampler.sampler);
}

void GL4Renderer::PrepareSceneViewTables(const d3scene::PreparedView& prepared) {
    PERF_MARKER_SCOPE("Scene.UploadFrame");
    const auto& frame = prepared.frame();
    const auto& demand = prepared.visibility();
    const bool dynamic_lighting = prepared.view().dynamic_lighting;
    const auto resident = scene_frame_owner.lock();
    const bool new_frame = resident.get() != &frame;
    if (!scene_light_buffer) {
        const auto create = [](GLuint& buffer,GLuint& texture,GLenum format,GLuint unit) {
            glGenBuffers(1,&buffer); glBindBuffer(GL_TEXTURE_BUFFER,buffer);
            glBufferData(GL_TEXTURE_BUFFER,16,nullptr,GL_STREAM_DRAW);
            glGenTextures(1,&texture); glActiveTexture(GL_TEXTURE0+unit);
            glBindTexture(GL_TEXTURE_BUFFER,texture); glTexBuffer(GL_TEXTURE_BUFFER,format,buffer);
        };
        // A texture-buffer association follows the buffer object across data
        // store replacements. Establish it once; later views only bind it.
        create(scene_light_buffer,scene_light_texture,GL_RGBA32F,2);
        create(scene_influence_buffer,scene_influence_texture,GL_R32I,3);
        create(scene_uv_buffer,scene_uv_texture,GL_RG32F,4);
        create(scene_position_buffer,scene_position_texture,GL_RGB32F,5);
        create(scene_reflection_buffer,scene_reflection_texture,GL_RGB32F,9);
    }
    // Every view owns its submission tables. Binding restores below do not
    // rebuild them; auxiliary views supply their own visibility, never the main view's.
    {
        static thread_local std::vector<uint8_t> surfaces, parts;
        const auto& visible_rooms = demand.geometry.rooms;
        const auto& visible_meshes = demand.geometry.meshes;
        const auto& visible_terrain = demand.geometry.terrain;
        const auto& visible_models = demand.geometry.models;
        if (FindArg("-scene-demand-audit")) {
            d3scene::ViewGeometryDemand reference;
            for (const auto& item : demand.surfaces) {
                if (item.model) {
                    const auto& instance = frame.data().model_instances[item.model_instance_index];
                    const auto& model = frame.data().model_variants[instance.model_begin+item.model_variant];
                    reference.models.emplace_back(item.model_instance_index,item.model_variant);
                    reference.parts.push_back(model.part_base+item.part_index);
                } else if (item.mesh) reference.meshes.push_back(item.mesh_index);
                else if (item.terrain) reference.terrain.emplace_back(item.terrain_patch,item.terrain_batch);
                else reference.rooms.push_back(item.room_index);
            }
            const auto canonicalize = [](auto& values) {
                std::sort(values.begin(),values.end());
                values.erase(std::unique(values.begin(),values.end()),values.end());
            };
            canonicalize(reference.rooms); canonicalize(reference.meshes); canonicalize(reference.parts);
            canonicalize(reference.models); canonicalize(reference.terrain);
            if (reference.rooms != demand.geometry.rooms || reference.meshes != demand.geometry.meshes ||
                reference.parts != demand.geometry.parts || reference.models != demand.geometry.models ||
                reference.terrain != demand.geometry.terrain) Error("Prepared geometry demand differs from draw references");
        }
        surfaces.assign(frame.data().compiled_surface_count,0);
        parts.assign(frame.data().compiled_part_count,0);
        for (auto part : demand.geometry.parts) parts[part] = 1;
        bool optical_frustum = prepared.view().projection == d3scene::ViewProjection::Perspective;
        for (const auto& item : demand.surfaces) if (!item.model && !item.mesh && !item.terrain)
            surfaces[frame.data().rooms[item.room_index].surface_base+item.polygon_index] = 1;
        // Lit pixel-expanded geometry can shade an off-frustum world point.
        // Unlit stars/strokes must not disable emitter culling for the world.
        for (auto mesh : visible_meshes)
            if (!frame.data().meshes[mesh].surface.unlit &&
                !frame.data().meshes[mesh].asset->geometry().raster_offsets.empty()) optical_frustum = false;
        const auto wantsPart = [&](const d3scene::PreparedModelPart& part) {
            return parts[part.compiled_index] != 0;
        };
        PerfMarkersBegin("Scene.Upload.Tables");
        static thread_local std::vector<float> lights;
        if (new_frame) {
        lights.clear();
        for (const auto& light : frame.data().lights) {
            const float record[16] = {light.position.x,light.position.y,light.position.z,light.radius,
                light.color.x,light.color.y,light.color.z,light.area > 0 ? -light.area : light.falloff,
                light.direction.x,light.direction.y,light.direction.z,light.cone,
                light.directional ? 1.f : 0.f,light.source_radius,light.specular_strength,0};
            lights.insert(lights.end(),record,record+16);
        }
        // Emitters with a shadow map name it in their record's spare component.
        for (size_t i = 0; i < scene_shadow_codes.size() && i < frame.data().lights.size(); ++i)
            lights[i*16+15] = scene_shadow_codes[i];
        // The level's lamps close the table, and so every face's list: a view
        // that leaves them out stops at the first.
        scene_lamps_from = int(frame.data().lights.size())*4;
        while (scene_lamps_from > 0 && frame.data().lights[size_t(scene_lamps_from/4-1)].area > 0) scene_lamps_from -= 4;
        if (lights.empty()) lights.resize(16,0);
        }
        auto& indices=scene_influence_records;
        static thread_local std::vector<d3scene::Vec2> uvs;
        static thread_local std::vector<d3scene::Vec3> reflections;
        indices.clear(); uvs.clear(); reflections.clear();
        // Equal lists have equal meaning, not a different address per face.
        // Reuse the preceding nonempty list without hashing or reordering;
        // this also lets equal draw records share the existing ordered batch.
        ElementRange previous_lights;
        const auto finish_lights = [&](uint32_t start) {
            const uint32_t count = uint32_t(indices.size())-start;
            if (!count) return ElementRange();
            if (count == previous_lights.count && std::equal(indices.begin()+start,indices.end(),
                    indices.begin()+previous_lights.offset)) {
                indices.resize(start);
                return previous_lights;
            }
            previous_lights = ElementRange(start,count);
            return previous_lights;
        };
        const auto collect = [&](const d3scene::SurfaceBinding& surface) {
            if (surface.reflection && surface.specular_strength > 0) scene_reflection_dependencies.addValue(surface.reflection->id().revision);
        };
        const auto collectTable = [&](const d3scene::RoomSurfaces& table) {
            if (table.published()) scene_reflection_dependencies.add(table.reflectionDependencies());
            else for (const auto& surface : table) collect(surface);
        };
        bool rebuild_reflections = false;
        if (new_frame) {
        PERF_MARKER_SCOPE("Scene.Upload.MeshRetirement");
        scene_meshes.releaseExpired([&](SceneMeshGpu& mesh) { ReleaseSceneMesh(mesh); });
        scene_fog_assets.releaseExpired([](SceneFogGpu& fog) { fog.Destroy(); });
        }
        // A publication with no field dependencies must not replace the
        // resident immutable field table with an empty one. This applies to
        // any field-free content, not a HUD/camera-kind exception.
        if (new_frame && frame.data().has_reflection_fields) {
        PERF_MARKER_SCOPE("Scene.Upload.ReflectionDependencies");
        scene_reflection_dependencies.begin();
        scene_reflection_dependencies.addValue(0); // initialize the empty GPU buffer once
        for (const auto& room : frame.data().rooms) collectTable(room.surfaces);
        for (const auto& surface : frame.data().terrain.materials) collect(surface);
        for (const auto& mesh : frame.data().meshes) collect(mesh.surface);
        for (const auto& model : frame.data().model_variants)
            scene_reflection_dependencies.add(model.parts.summary()->reflections);
        rebuild_reflections = scene_reflection_dependencies.finish();
        }
        if (rebuild_reflections) { scene_reflection_assets.clear(); scene_room_bindings.clear(); }
        // Stable frame addresses do not require clearing the whole level for
        // every view. Every demanded entry is fully assigned below (or copied
        // from a complete retained room table); unseen entries are never read.
        // These are execution scratch, not the current publication's inventory.
        // Shrinking for a small overlay makes the next world view reconstruct
        // every level entry despite unchanged capacity. Retain the high-water
        // size until scene retirement; all demanded entries are assigned below.
        {
            PERF_MARKER_SCOPE("Scene.Upload.SurfaceStorage");
            if (scene_surface_ranges.size() < frame.data().compiled_surface_count)
                scene_surface_ranges.resize(frame.data().compiled_surface_count);
        }
        const auto reflection = [&](const d3scene::SurfaceBinding& surface) {
            SceneReflectionRanges reflection_ranges{};
            if (surface.reflection && surface.specular_strength > 0) {
            const auto revision = surface.reflection->id().revision;
            const auto cached = scene_reflection_assets.find(revision);
            if (cached != scene_reflection_assets.end()) reflection_ranges = cached->second;
            else {
            const uint32_t reflection_start = static_cast<uint32_t>(reflections.size());
            if (surface.reflection) for (const auto& source : surface.reflection->data().sources) {
                if (source.color.x == 0 && source.color.y == 0 && source.color.z == 0) continue;
                reflections.push_back(source.position); reflections.push_back(source.color);
            }
            reflection_ranges.sources = ElementRange(reflection_start,static_cast<uint32_t>(reflections.size()-reflection_start)/2);
            const uint32_t normal_start = static_cast<uint32_t>(reflections.size());
            if (surface.reflection) {
                const auto& normals = surface.reflection->data().corner_normals;
                d3scene::forEachTriangleCorner(normals.size(),[&](size_t corner) { reflections.push_back(normals[corner]); });
            }
            reflection_ranges.normals = ElementRange(normal_start,static_cast<uint32_t>(reflections.size())-normal_start);
            const uint32_t field_start = static_cast<uint32_t>(reflections.size());
            if (surface.reflection) {
                const auto& corners = surface.reflection->data().field_corners;
                d3scene::forEachTriangleCorner(corners.size(),[&](size_t corner) {
                    for (const auto& lobe : corners[corner].lobes) { reflections.push_back(lobe.position); reflections.push_back(lobe.color); }
                    reflections.push_back(corners[corner].baked_modulation);
                });
            }
            reflection_ranges.field = ElementRange(field_start,static_cast<uint32_t>(reflections.size())-field_start);
            scene_reflection_assets.emplace(revision,reflection_ranges);
            }
            }
            return reflection_ranges;
        };
        // Reflection data is asset-owned, not view-owned. A HUD or mirror view
        // must not evict the main view's immutable fields every frame.
        if (rebuild_reflections) {
            PERF_MARKER_SCOPE("Scene.Upload.ReflectionRebuild");
            for (const auto& room : frame.data().rooms) for (const auto& surface : room.surfaces) reflection(surface);
            for (const auto& surface : frame.data().terrain.materials) reflection(surface);
            for (const auto& mesh : frame.data().meshes) reflection(mesh.surface);
            for (const auto& model : frame.data().model_variants)
                for (const auto& part : model.parts) for (const auto& surface : part.surfaces) reflection(surface);
        }
        const auto add = [&](const d3scene::SurfaceBinding& surface,uint32_t index,const auto& lights) {
            auto& ranges = scene_surface_ranges[index];
            ranges = {};
            const auto reflection_ranges = reflection(surface);
            ranges.reflections = reflection_ranges.sources;
            ranges.normals = reflection_ranges.normals;
            ranges.field = reflection_ranges.field;
            if (dynamic_lighting && !surface.unlit) {
                const uint32_t start = uint32_t(indices.size());
                for (uint32_t index : lights) indices.push_back(static_cast<int32_t>(index));
                ranges.lights = finish_lights(start);
            }
            const uint32_t start = static_cast<uint32_t>(uvs.size());
            d3scene::forEachTriangleCorner(surface.baked_uvs.size(),[&](size_t corner) { uvs.push_back(surface.baked_uvs[corner]); });
            ranges.uv = ElementRange(start,static_cast<uint32_t>(uvs.size())-start);
        };
        const std::vector<uint32_t> no_lights;
        PerfMarkersBegin("Scene.Upload.RoomTables");
        for (const auto room_index : visible_rooms) {
            const auto& room = frame.data().rooms[room_index];
            if (scene_room_bindings.size() <= size_t(room.number)) scene_room_bindings.resize(size_t(room.number)+1);
            auto& cached = scene_room_bindings[room.number];
            const bool reuse = cached.reusable && &cached.surfaces.read() == &room.surfaces.read();
            if (reuse) std::copy(cached.ranges.begin(),cached.ranges.end(),scene_surface_ranges.begin()+room.surface_base);
            else {
            bool reusable = room.surfaces.publishedFor(room.asset->id()) && room.light_influences_prepared;
            for (size_t face = 0; face < room.surfaces.size(); ++face) {
            const auto& surface = room.surfaces[face];
            reusable = reusable && surface.baked_uvs.empty();
            add(surface,room.surface_base+uint32_t(face),room.light_influences_prepared ? no_lights : surface.light_indices);
            }
            cached.reusable = reusable;
            if (reusable) {
                cached.surfaces = room.surfaces;
                cached.ranges.assign(scene_surface_ranges.begin()+room.surface_base,
                    scene_surface_ranges.begin()+room.surface_base+room.surfaces.size());
            }
            }
            if (dynamic_lighting && room.light_influences_prepared) for (size_t face = 0; face < room.surfaces.size(); ++face) {
                if (!surfaces[room.surface_base+face]) continue;
                if (room.surfaces[face].unlit) continue;
                const uint32_t start = uint32_t(indices.size());
                const auto& geometry = room.asset->geometry();
                d3scene::appendSurfaceLightIndices(frame.data(),room.light_candidates,
                    d3scene::MeshView(geometry),geometry.polygons[face],{},indices);
                scene_surface_ranges[room.surface_base+face].lights = finish_lights(start);
            }
        }
        const auto& terrain = frame.data().terrain;
        PerfMarkersEnd("Scene.Upload.RoomTables");
        PerfMarkersBegin("Scene.Upload.TerrainTables");
        for (const auto& key : visible_terrain) {
            const auto p = key.first,b = key.second;
            const auto& patch = terrain.patches[p];
            const auto index = patch.surface_base+uint32_t(b);
            const auto& surface = terrain.surface(p,b);
            if (terrain.light_influences_prepared) add(surface,index,frame.data().lightCandidates(patch.light_candidates));
            else add(surface,index,surface.light_indices);
        }
        d3scene::LightCandidateRange last_mesh_candidates;
        PerfMarkersEnd("Scene.Upload.TerrainTables");
        PerfMarkersBegin("Scene.Upload.MeshTables");
        ElementRange last_mesh_lights;
        bool mesh_candidates_uploaded = false;
        for (const auto mesh_index : visible_meshes) {
            const auto& mesh = frame.data().meshes[mesh_index];
            add(mesh.surface,mesh.surface.compiled_index,mesh.light_influences_prepared ? no_lights : mesh.surface.light_indices);
            if (dynamic_lighting && !mesh.surface.unlit && mesh.light_influences_prepared && !mesh.light_candidates.empty()) {
                const auto range = mesh.light_candidates;
                if (!mesh_candidates_uploaded || range.offset != last_mesh_candidates.offset || range.count != last_mesh_candidates.count) {
                    const uint32_t start = uint32_t(indices.size());
                    for (const auto light : frame.data().lightCandidates(range)) indices.push_back(int32_t(light));
                    last_mesh_lights = finish_lights(start);
                    last_mesh_candidates = range; mesh_candidates_uploaded = true;
                }
                scene_surface_ranges[mesh.surface.compiled_index].lights = last_mesh_lights;
            }
            if (!mesh.texture_uvs.empty()) {
                const uint32_t start = static_cast<uint32_t>(uvs.size());
                d3scene::appendPreparedTextureCoordinates(mesh,uvs);
                scene_surface_ranges[mesh.surface.compiled_index].texture_uv = ElementRange(start,static_cast<uint32_t>(uvs.size())-start);
            }
        }
        if (scene_part_ranges.size() < frame.data().compiled_part_count)
            scene_part_ranges.resize(frame.data().compiled_part_count);
        PerfMarkersEnd("Scene.Upload.MeshTables");
        PerfMarkersBegin("Scene.Upload.ModelTables");
        for (const auto& key : visible_models) {
          const auto& object = frame.data().model_instances[key.first];
          const auto& model = frame.resolvedModel(key.first,key.second);
          for (const auto& part : model.parts) {
            if (!wantsPart(part)) continue;
            auto& part_ranges = scene_part_ranges[part.compiled_index];
            part_ranges = {};
            const auto motion = d3scene::modelPartMotion(object,part,true);
            part_ranges.previous_world = motion.previous;
            part_ranges.motion_identity = motion.identity; part_ranges.motion_valid = motion.valid;
            for (size_t surface = 0; surface < part.surfaces.size(); ++surface)
                add(part.surfaces[surface],part.surface_base+uint32_t(surface),part.surfaces[surface].light_indices);
            if (dynamic_lighting && !part.light_candidates.empty()) {
                const auto& geometry = model.asset->geometry().parts[&part-model.parts.data()].geometry;
                const auto transform = d3scene::compose(object.current,part.current);
                const size_t table = indices.size();
                indices.resize(table+geometry.polygons.size()*2,0);
                part_ranges.light_table = uint32_t(table)+1;
                for (const auto& polygon : geometry.polygons) {
                    const uint32_t start = uint32_t(indices.size());
                    d3scene::appendSurfaceLightIndices(frame.data(),part.light_candidates,
                        d3scene::MeshView(geometry,part.vertices),polygon,transform,indices);
                    const auto lights = finish_lights(start);
                    const size_t entry = table+size_t(&polygon-geometry.polygons.data())*2;
                    indices[entry] = int32_t(lights.offset); indices[entry+1] = int32_t(lights.count);
                }
            }
          }
        }
        PerfMarkersEnd("Scene.Upload.ModelTables");
        PerfMarkersEnd("Scene.Upload.Tables");
        PerfMarkersBegin("Scene.Upload.Positions");
        static thread_local std::vector<d3scene::PositionPair> positions;
        positions.clear();
        scene_mesh_position_ranges.resize(frame.data().meshes.size());
        for (const auto mesh_index : visible_meshes) {
            const auto& mesh = frame.data().meshes[mesh_index];
            auto& range = scene_mesh_position_ranges[mesh_index];
            range = {};
            // Transient meshes have no declared temporal identity yet. Publish
            // current/current positions without inventing valid object motion.
            const uint32_t start = static_cast<uint32_t>(positions.size());
            d3scene::appendPreparedPositionPairs(mesh.asset->geometry(),mesh.vertices,mesh.vertices,positions);
            if (positions.size() != start) range = ElementRange(start,static_cast<uint32_t>(positions.size())-start);
        }
        for (const auto& key : visible_models) {
          const auto& model = frame.resolvedModel(key.first,key.second);
          for (size_t i = 0; i < model.parts.size(); ++i) {
            const auto& part = model.parts[i];
            if (!wantsPart(part)) continue;
            const uint32_t start = static_cast<uint32_t>(positions.size());
            d3scene::appendPreparedPositionPairs(model.asset->geometry().parts[i].geometry,part.vertices,part.previous_vertices,positions);
            if (positions.size() != start)
                scene_part_ranges[part.compiled_index].positions = ElementRange(start,static_cast<uint32_t>(positions.size())-start);
          }
        }
        PerfMarkersEnd("Scene.Upload.Positions");
        PerfMarkersBegin("Scene.Upload.GLBuffers");
        if (rebuild_reflections) {
            if (reflections.empty()) reflections.push_back({});
            glBindBuffer(GL_TEXTURE_BUFFER,scene_reflection_buffer);
            glBufferData(GL_TEXTURE_BUFFER,reflections.size()*sizeof(d3scene::Vec3),reflections.data(),GL_STATIC_DRAW);
        }
        // All streams start with valid minimal GL storage. An absent range
        // has no shader reader, so it needs neither a dummy record nor a new
        // allocation/upload. Retained bytes cannot be addressed by this view.
        if (!positions.empty()) {
            glBindBuffer(GL_TEXTURE_BUFFER,scene_position_buffer);
            glBufferData(GL_TEXTURE_BUFFER,positions.size()*sizeof(d3scene::PositionPair),positions.data(),GL_STREAM_DRAW);
        }
        scene_view_fog_volumes.clear();
        scene_fog_tile_words=scene_fog_tile_max_stride=0;
        static thread_local std::vector<d3scene::FogViewNode> fog_nodes;
        static thread_local std::vector<int32_t> fog_entries;
        static thread_local std::vector<float> fog_records;
        fog_entries.clear();
        fog_records.clear();
        // The same buffer has scalar-integer and vec4-float texture views.
        // Align the float records without introducing another upload/allocation.
        while (indices.size()%4) indices.push_back(0);
        const size_t fog_record_start = indices.size();
        size_t source_fog_nodes = 0,view_fog_nodes = 0;
        if (prepared.view().collection == 0) {
            const auto& volumes = d3scene::fogVolumes(frame.data());
            const bool field = SceneFogFieldEnabled(demand.camera);
            // Capture-only reference for validating admission independently of
            // field range/precision changes. Normal views always use portals.
            const bool all_volumes = AutomatedCaptureFrameIndex() >= 0 && FindArg("-scene-fog-all-volumes-reference");
            for (size_t i = 0; i < volumes.size(); ++i) {
                if ((!all_volumes && !d3scene::fogMayReachView(volumes[i],frame,demand.spatial)) ||
                    !d3scene::fogMayIntersectView(volumes[i].bounds,demand.camera,optical_frustum)) continue;
                d3scene::prepareFogViewNodes(volumes[i],demand.camera,optical_frustum,fog_nodes);
                // Source geometry is immutable. Camera containment belongs to
                // this view's packed traversal entry, alongside its node range.
                fog_entries.insert(fog_entries.end(),{int32_t(i),int32_t((fog_record_start+fog_records.size())/4)+(field ? int(d3scene::FogFieldHeaderWords/4) : 0),int32_t(fog_nodes.size()),
                    d3scene::fogWinding(volumes[i],demand.camera.transform.position)});
                if (field) {
                    const uint32_t stride=d3scene::appendFogFieldRecords(volumes[i],demand.camera,fog_nodes,scene_fog_tile_words,fog_records);
                    scene_fog_tile_words+=stride*d3scene::FogFieldTileSide*d3scene::FogFieldTileSide;
                    scene_fog_tile_max_stride=(std::max)(scene_fog_tile_max_stride,stride);
                }
                else d3scene::appendFogViewRecords(volumes[i],fog_nodes,fog_records);
                scene_view_fog_volumes.push_back(uint32_t(i));
                source_fog_nodes += volumes[i].nodes.size(); view_fog_nodes += fog_nodes.size();
            }
        }
        if (!fog_records.empty()) {
            if (AutomatedCapturePending() && FindArg("-scene-fog-beam-audit") && SceneFogFieldEnabled(demand.camera)) {
                struct BeamTriangle { std::array<double,4> rectangle; std::array<std::array<double,4>,5> planes; };
                std::vector<BeamTriangle> triangles;
                const auto& camera = demand.camera;
                const auto project_plane = [&](const float* p) {
                    const auto dot = [&](d3scene::Vec3 axis) { return double(p[0])*axis.x+double(p[1])*axis.y+double(p[2])*axis.z; };
                    const double a=dot(camera.transform.right)/camera.projection.x_scale;
                    const double b=dot(camera.transform.up)/camera.projection.y_scale;
                    return std::array<double,4>{{a,b,dot(camera.transform.forward)-a*camera.projection.x_offset-b*camera.projection.y_offset,p[3]}};
                };
                for (size_t entry=0;entry<fog_entries.size();entry+=4) {
                    const size_t base=size_t(fog_entries[entry+1])*4-d3scene::FogFieldHeaderWords-fog_record_start;
                    uint32_t header[2]; std::memcpy(header,fog_records.data()+base,sizeof(header));
                    for (uint32_t t=0;t<header[1];++t) {
                        const float* p=fog_records.data()+base+header[0]+t*d3scene::FogFieldTriangleWords;
                        BeamTriangle triangle;
                        std::copy_n(p,4,triangle.rectangle.begin());
                        for (int edge=0;edge<3;++edge) std::copy_n(p+4+edge*4,4,triangle.planes[edge].begin());
                        triangle.planes[3]=project_plane(p+16);
                        triangle.planes[4]=project_plane(p+20);
                        triangles.push_back(triangle);
                    }
                }
                const int width=d3scene::DefaultFogFieldWidth;
                const int height=(std::max)(1,int(std::ceil(double(width)*prepared.view().viewport.height/prepared.view().viewport.width)));
                unsigned stable=0,empty=0,within8=0,within16=0,maximum=0; uint64_t crossings=0;
                for (int y=0;y<height;++y) for(int x=0;x<width;++x) {
                    const double cx=(x+.5)*2/width-1,cy=(y+.5)*2/height-1,hx=1.0/width,hy=1.0/height;
                    bool uncertain=false; unsigned count=0;
                    const auto range=[&](const std::array<double,4>& p) {
                        const double middle=p[0]*cx+p[1]*cy+p[2], radius=std::abs(p[0])*hx+std::abs(p[1])*hy;
                        return std::pair<double,double>{middle-radius,middle+radius};
                    };
                    for (const auto& triangle : triangles) {
                        const auto& r=triangle.rectangle;
                        if (r[0]>cx+hx || r[2]<cx-hx || r[1]>cy+hy || r[3]<cy-hy) continue;
                        bool outside=false,partial=false;
                        for (int edge=0;edge<3;++edge) {
                            const auto values=range(triangle.planes[edge]); const auto margin=triangle.planes[edge][3];
                            outside=outside || values.second < -margin;
                            partial=partial || values.first <= margin;
                        }
                        if (outside) continue;
                        const auto denominator=range(triangle.planes[3]);
                        const double numerator=triangle.planes[3][3];
                        const double epsilon=1.e-10*(1+std::abs(denominator.first)+std::abs(denominator.second));
                        if ((numerator>0 && denominator.second < -epsilon) || (numerator<0 && denominator.first > epsilon)) continue;
                        const auto inward=range(triangle.planes[4]);
                        if (partial || std::abs(numerator)<epsilon ||
                            (denominator.first<=epsilon && denominator.second>=-epsilon) ||
                            (inward.first<=epsilon && inward.second>=-epsilon)) { uncertain=true; break; }
                        ++count;
                    }
                    if (!uncertain) {
                        ++stable; if(!count) ++empty; if(count<=8) ++within8; if(count<=16) ++within16;
                        maximum=(std::max)(maximum,count); crossings+=count;
                    }
                }
                AutomatedCaptureLog("fog beam audit grid=%dx%d triangles=%u stable=%u empty=%u within8=%u within16=%u max=%u crossings=%llu",
                    width,height,unsigned(triangles.size()),stable,empty,within8,within16,maximum,(unsigned long long)crossings);
            }
            static_assert(sizeof(float) == sizeof(int32_t),"Fog stream scalar width");
            indices.resize(fog_record_start+fog_records.size());
            std::memcpy(indices.data()+fog_record_start,fog_records.data(),fog_records.size()*sizeof(float));
            if (!scene_fog_nodes_texture) {
                glGenTextures(1,&scene_fog_nodes_texture);
                glActiveTexture(GL_TEXTURE13); glBindTexture(GL_TEXTURE_BUFFER,scene_fog_nodes_texture);
                glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,scene_influence_buffer);
            }
        }
        scene_view_fog = ElementRange(uint32_t(indices.size()),uint32_t(scene_view_fog_volumes.size()));
        indices.insert(indices.end(),fog_entries.begin(),fog_entries.end());
        if (AutomatedCapturePending()) AutomatedCaptureLog("scene optical fog candidates=%u total=%u nodes=%u/%u",
            scene_view_fog.count,unsigned(d3scene::fogVolumes(frame.data()).size()),unsigned(view_fog_nodes),unsigned(source_fog_nodes));
        if (!uvs.empty()) {
            glBindBuffer(GL_TEXTURE_BUFFER,scene_uv_buffer);
            glBufferData(GL_TEXTURE_BUFFER,uvs.size()*sizeof(d3scene::Vec2),uvs.data(),GL_STREAM_DRAW);
        }
        if (new_frame) {
            glBindBuffer(GL_TEXTURE_BUFFER,scene_light_buffer);
            // One store serves both access paths. Small tables fit the portable
            // constant block; larger tables retain the unbounded texture view.
            if (lights.size()*sizeof(float)<SceneUniformLightBytes()) {
                glBufferData(GL_TEXTURE_BUFFER,SceneUniformLightBytes(),nullptr,GL_STREAM_DRAW);
                glBufferSubData(GL_TEXTURE_BUFFER,0,lights.size()*sizeof(float),lights.data());
            } else glBufferData(GL_TEXTURE_BUFFER,lights.size()*sizeof(float),lights.data(),GL_STREAM_DRAW);
        }
        if (!indices.empty()) {
            glBindBuffer(GL_TEXTURE_BUFFER,scene_influence_buffer);
            glBufferData(GL_TEXTURE_BUFFER,indices.size()*sizeof(int32_t),indices.data(),GL_STREAM_DRAW);
        }
        if (new_frame) scene_frame_owner = frame.shared_from_this();
        PerfMarkersEnd("Scene.Upload.GLBuffers");
        if (AutomatedCapturePending()) AutomatedCaptureLog("profile upload bindings=%u positions=%u uvs=%u influences=%u reflection_rebuild=%d frame_constants=%d",
            unsigned(frame.data().compiled_surface_count),unsigned(positions.size()),unsigned(uvs.size()),unsigned(indices.size()),rebuild_reflections,new_frame);
    }
    BindSceneTables();
}
void GL4Renderer::BindSceneTables() {
    glBindBufferBase(GL_UNIFORM_BUFFER,9,scene_light_buffer);
    if (scene_view_buffer) glBindBufferBase(GL_UNIFORM_BUFFER,8,scene_view_buffer);
    glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_BUFFER,scene_light_texture);
    glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_BUFFER,scene_influence_texture);
    glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_BUFFER,scene_uv_texture);
    glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_BUFFER,scene_position_texture);
    glActiveTexture(GL_TEXTURE9); glBindTexture(GL_TEXTURE_BUFFER,scene_reflection_texture);
    glActiveTexture(GL_TEXTURE12); glBindTexture(GL_TEXTURE_3D,scene_fog_field_texture);
    glActiveTexture(GL_TEXTURE13); glBindTexture(GL_TEXTURE_BUFFER,scene_fog_nodes_texture);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
}

void GL4Renderer::ReleaseSceneMesh(SceneMeshGpu& gpu) {
    if (gpu.material_indices) glDeleteBuffers(1,&gpu.material_indices);
    scene_geometry_allocator.release(gpu.vertices);
    gpu = {};
}
struct GL4Renderer::SceneVertex { d3scene::Vec3 position; float u, v, lu, lv, alpha; d3scene::Vec3 normal, color; d3scene::Vec2 raster_offset; uint32_t polygon; d3scene::Vec3 shading; };
void GL4Renderer::UploadSceneMesh(SceneMeshGpu& gpu, d3scene::AssetId id, const d3scene::MeshGeometry& geometry,const d3scene::ModelPart* model) {
    if (gpu.id == id) return;
    ReleaseSceneMesh(gpu);
    std::vector<SceneVertex> vertices;
    size_t first_corner = 0;
    for (const auto& polygon : geometry.polygons) {
        const uint32_t first = static_cast<uint32_t>(vertices.size());
        d3scene::forEachTriangleCorner(polygon.corners.size(),[&](size_t corner) {
                const auto& c = polygon.corners[corner];
                const auto normal = geometry.vertex_normals.empty() ? polygon.normal : geometry.vertex_normals[c.vertex];
                vertices.push_back({geometry.vertices[c.vertex],c.u,c.v,c.light_u,c.light_v,c.alpha/255.f,normal,
                    geometry.vertex_colors.empty() ? d3scene::Vec3{1,1,1} : geometry.vertex_colors[c.vertex],
                    geometry.raster_offsets.empty() ? d3scene::Vec2{} : geometry.raster_offsets[c.vertex],
                    uint32_t(&polygon-geometry.polygons.data()),
                    geometry.shading_normals.empty() ? normal : geometry.shading_normals[first_corner+corner]});
        });
        first_corner += polygon.corners.size();
        gpu.polygons.emplace_back(first,static_cast<uint32_t>(vertices.size())-first);
    }
    if (vertices.size() > INT32_MAX) throw std::overflow_error("Scene geometry exceeds draw address range");
    if (model) {
        std::vector<uint32_t> indices;
        indices.reserve(vertices.size());
        for (const auto& faces : model->surface_groups) {
            const auto first = uint32_t(indices.size());
            for (const auto face : faces) {
                const auto range = gpu.polygons[face];
                for (uint32_t vertex = range.offset; vertex < range.offset+range.count; ++vertex)
                    indices.push_back(vertex);
            }
            gpu.material_groups.emplace_back(first,uint32_t(indices.size())-first);
        }
        if (!indices.empty()) {
            glGenBuffers(1,&gpu.material_indices);
            // Upload without changing the element binding of an unrelated VAO.
            glBindBuffer(GL_COPY_WRITE_BUFFER,gpu.material_indices);
            glBufferData(GL_COPY_WRITE_BUFFER,indices.size()*sizeof(uint32_t),indices.data(),GL_STATIC_DRAW);
            glBindBuffer(GL_COPY_WRITE_BUFFER,0);
        }
    }
    UploadSceneVertices(gpu,id,vertices);
}
void GL4Renderer::UploadTerrainBatch(SceneMeshGpu& gpu,d3scene::AssetId id,const d3scene::TerrainBatch& batch) {
    if (gpu.id == id) return;
    ReleaseSceneMesh(gpu);
    std::vector<SceneVertex> vertices;
    vertices.reserve(batch.vertices.size());
    for (const auto& v : batch.vertices) {
        vertices.push_back({v.position,v.uv.x,v.uv.y,v.baked_uv.x,v.baked_uv.y,1,v.normal,{1,1,1},{},uint32_t(vertices.size()/3),v.normal});
    }
    UploadSceneVertices(gpu,id,vertices);
}
void GL4Renderer::UploadSceneVertices(SceneMeshGpu& gpu,d3scene::AssetId id,const std::vector<SceneVertex>& vertices) {
    if (!vertices.empty()) {
        gpu.vertices = scene_geometry_allocator.allocate(uint32_t(vertices.size()));
        if (scene_geometry_pages.size() <= gpu.vertices.page) scene_geometry_pages.resize(gpu.vertices.page+1);
        auto& page = scene_geometry_pages[gpu.vertices.page];
        if (!page.vao) {
            glGenVertexArrays(1,&page.vao); glGenBuffers(1,&page.buffer);
            glBindVertexArray(page.vao); glBindBuffer(GL_ARRAY_BUFFER,page.buffer);
            glBufferData(GL_ARRAY_BUFFER,size_t(scene_geometry_allocator.capacity(gpu.vertices.page))*sizeof(SceneVertex),nullptr,GL_STATIC_DRAW);
            const int counts[7] = {3,2,2,1,3,3,2};
            const size_t offsets[7] = {offsetof(SceneVertex,position),offsetof(SceneVertex,u),offsetof(SceneVertex,lu),offsetof(SceneVertex,alpha),offsetof(SceneVertex,normal),offsetof(SceneVertex,color),offsetof(SceneVertex,raster_offset)};
            for (GLuint attribute = 0; attribute < 7; ++attribute) {
                glEnableVertexAttribArray(attribute);
                glVertexAttribPointer(attribute,counts[attribute],GL_FLOAT,GL_FALSE,sizeof(SceneVertex),reinterpret_cast<void*>(offsets[attribute]));
            }
            glEnableVertexAttribArray(7);
            glVertexAttribIPointer(7,1,GL_UNSIGNED_INT,sizeof(SceneVertex),reinterpret_cast<void*>(offsetof(SceneVertex,polygon)));
            glEnableVertexAttribArray(8);
            glVertexAttribPointer(8,3,GL_FLOAT,GL_FALSE,sizeof(SceneVertex),reinterpret_cast<void*>(offsetof(SceneVertex,shading)));
        } else glBindBuffer(GL_ARRAY_BUFFER,page.buffer);
        // GL preserves queued readers of a reused range. Static assets upload
        // once; only revised/retired geometry participates in allocator traffic.
        glBufferSubData(GL_ARRAY_BUFFER,size_t(gpu.vertices.offset)*sizeof(SceneVertex),vertices.size()*sizeof(SceneVertex),vertices.data());
        gpu.vao = page.vao;
    }
    gpu.id = id;
}

void GL4Renderer::RenderViewImage(const d3scene::PreparedViewImage& product) {
    RenderViewImage(product,GL_RGBA16F);
}
void GL4Renderer::RenderViewImage(const d3scene::PreparedViewImage& product,GLint color_format) {
    const auto& prepared = product.producer();
    const auto& presentation = prepared.frame();
    const auto& view = prepared.view();
    if (!framebuffer_ok) Error("Independent view image requires an initialized scene context");
    FlushFontBatch(); // drain the caller's canvas before any target allocation
    EnsureSceneLifetime(presentation);
    const auto sequence = presentation.data().sequence;
    for (auto it = scene_view_images.begin(); it != scene_view_images.end();) {
        if (!d3scene::retainViewImageStorage(it->second.sequence,presentation.data())) {
            it->second.Destroy(); it = scene_view_images.erase(it);
        } else ++it;
    }
    auto& image = scene_view_images[product.image()];
    if (image.sequence == sequence) throw std::logic_error("View image has more than one producer in a presentation");
    image.sequence = 0; // failed/in-flight products are never readable
    GLint draw, read, viewport[4];
    const GLboolean inherited_scissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw); glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
    glGetIntegerv(GL_VIEWPORT,viewport);
    const auto restore = [&] {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw); glBindFramebuffer(GL_READ_FRAMEBUFFER,read);
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
        if (inherited_scissor) glEnable(GL_SCISSOR_TEST);
    };
    try {
        glDisable(GL_SCISSOR_TEST); // caller canvas clipping cannot clip an independent producer
        const auto extent = product.rasterExtent();
        const bool reallocated = image.buffer.Width() != extent.width ||
            image.buffer.Height() != extent.height ||
            image.buffer.RequestedSamples() != product.samples();
        if (reallocated) image.history.clear();
        image.buffer.Update(extent.width,extent.height,product.samples(),color_format);
        image.buffer.ClearAll(product.transparentBackground());
        const auto raster = d3scene::rasterViewport(view.viewport,image.buffer.Height(),product.scale());
        const auto coverage = view.coverage.width ?
            d3scene::rasterViewport(view.coverage,image.buffer.Height(),product.scale()) : d3scene::Rect{};
        ExecuteSceneView(prepared,{image.buffer,raster,SceneOutputRole::Image,image.depth,image.history,coverage});
        // Publish logical-sized scene color, never expose the supersampled
        // raster and rely on an arbitrary consumer's texture filter to reduce it.
        // Image transport stays in scene color space; display gamma belongs to
        // the eventual compositor, not an offscreen producer's hidden state.
        Framebuffer* source = &image.buffer;
        glDisable(GL_SCISSOR_TEST); // a caller's canvas clip is not this image's reduction extent
        for (const auto step : d3scene::imageReductionSteps(product.scale())) {
            auto& destination = step.destination_scale == 1 ? image.reduced : image.reduction_scratch;
            destination.Update(view.viewport.width*step.destination_scale,view.viewport.height*step.destination_scale,0);
            const auto& reduction=BindImageReduction(1.f);
            source->DownsampleTo(destination.Handle(),0,0,destination.Width(),destination.Height(),
                reduction.gamma,1.f,reduction.destination_origin,
                reduction.source_origin,reduction.source_size,
                0,0,source->Width(),source->Height());
            destination.MarkColorDirty();
            source = &destination;
        }
        if (product.scale() < 4) image.reduction_scratch.Destroy();
        if (product.scale() == 1) image.reduced.Destroy();
        image.scale = product.scale();
        image.matrices = d3scene::viewMatrices(prepared.visibility().camera);
        image.sequence = sequence;
        if (AutomatedCapturePending() || AutomatedCaptureFrameIndex() == 0)
            AutomatedCaptureLog("scene view image key=%llu size=%ux%u samples=%u sequence=%llu coverage=%d,%d,%d,%d reallocated=%d",
                static_cast<unsigned long long>(product.image()),image.buffer.Width(),image.buffer.Height(),image.buffer.Samples(),
                static_cast<unsigned long long>(sequence),view.coverage.x,view.coverage.y,view.coverage.width,view.coverage.height,reallocated);
        if (AutomatedCapturePending())
            AutomatedCaptureLog("scene view image published key=%llu size=%ux%u raster_scale=%u",
                static_cast<unsigned long long>(product.image()),image.Color().Width(),image.Color().Height(),product.scale());
    } catch (...) { restore(); throw; }
    restore();
}
d3scene::ImageMip GL4Renderer::ReadViewImage(const d3scene::Presentation& presentation,uint64_t key) {
    const auto found = scene_view_images.find(key);
    if (scene_asset_lifetime != presentation.data().scene_lifetime || found == scene_view_images.end() ||
        found->second.sequence != presentation.data().sequence)
        throw std::logic_error("Readback requested a missing or stale view image");
    return GL_ReadColorImage(found->second.Color());
}
d3scene::VisibilityReport GL4Renderer::RenderSceneView(const d3scene::PreparedView& prepared) {
    const auto& presentation = prepared.frame();
    const auto& view = prepared.view();
    EnsureSceneLifetime(presentation);
    if (view.target == d3scene::ViewTarget::ModalUI) {
        if (!framebuffer_ok || !modal_ui_frame_active || cockpit_scene_frame_active)
            Error("Modal scene canvas requires an active modal UI owner");
        const auto& area = view.viewport;
        const d3scene::Rect raster{ScaledX(area.x),FramebufferHeight()-ScaledY(area.y+area.height),
            ScaledW(area.width),ScaledH(area.height)};
        return ExecuteSceneView(prepared,{modal_ui_framebuffer,raster,SceneOutputRole::ModalUI,
            scene_depth_snapshots[{view.kind,view.history_key}],scene_view_history});
    }
    const bool display_target = view.target == d3scene::ViewTarget::Display;
    if (!framebuffer_ok || modal_ui_frame_active ||
        (display_target && (!display_image.composing() || cockpit_scene_frame_active)) ||
        (!display_target && display_image.composing() && !cockpit_scene_frame_active) ||
        (view.kind == d3scene::ViewKind::Main && cockpit_scene_frame_active))
        Error("Scene view target is unavailable in the current composition phase");
    auto& output = display_target ? post_present_framebuffer : framebuffers[framebuffer_current_draw];
    const auto raster = d3scene::rasterViewport(view.viewport,output.Height(),
        display_target ? 1 : SupersamplingFactor(),display_target ? 0 : framebuffer_logical_offset_x,
        display_target ? 0 : framebuffer_logical_offset_y);
    return ExecuteSceneView(prepared,{output,raster,display_target ? SceneOutputRole::Display :
        (view.kind == d3scene::ViewKind::Main ? SceneOutputRole::MainWorld : SceneOutputRole::SceneLayer),
        scene_depth_snapshots[{view.kind,view.history_key}],scene_view_history});
}
void GL4Renderer::EnsureSceneLifetime(const d3scene::Presentation& presentation) {
    if (scene_asset_lifetime != presentation.data().scene_lifetime) {
        RetireScene();
        scene_asset_lifetime = presentation.data().scene_lifetime;
    }
}
size_t GL4Renderer::SceneProgramIndex(size_t fog_mode,bool uniform_lights,bool unlit,bool layer,bool diffuse,int shadows,bool cockpit) {
    return (uniform_lights ? 16 : 0)+fog_mode*4+(unlit ? 1 : 0)+(layer ? 2 : 0)+(diffuse ? 32 : 0)+size_t(cockpit ? 192 : shadows > 0 ? shadows > 1 ? 128 : 64 : 0);
}
GL4Renderer::SceneProgram& GL4Renderer::SceneRasterProgram(size_t fog_mode,bool uniform_lights,bool unlit_pass,bool layer_interface,bool diffuse_pass,int shadow_level,bool cockpit) {
    // Bounced light is a program of its own, like shadows: either can be
    // switched in the menu while the world is up, and neither costs a thing
    // in the programs that go without.
    const bool shadows = shadow_level > 0, bounce = shadow_level > 1;
    const size_t index = SceneProgramIndex(fog_mode,uniform_lights,unlit_pass,layer_interface,diffuse_pass,shadow_level,cockpit);
    const bool cached=DisplayFogRequested() && fog_mode==2 && !unlit_pass && !layer_interface;
    auto& program = scene_programs[index];
    if (program.shader.Settled()) return program;
    const bool inline_lights = SceneInlineLightsEnabled();
    auto& scene_shader = program.shader;
    auto& scene_uniforms = program.uniforms;
    PERF_MARKER_SCOPE("Scene.FirstUse.Program");
    if (AutomatedCaptureFrameIndex() >= 0) {
        GLint varying = 0, vertex = 0, fragment = 0;
        glGetIntegerv(GL_MAX_VARYING_COMPONENTS,&varying);
        glGetIntegerv(GL_MAX_VERTEX_OUTPUT_COMPONENTS,&vertex);
        glGetIntegerv(GL_MAX_FRAGMENT_INPUT_COMPONENTS,&fragment);
        AutomatedCaptureLog("scene shader device=%s varying_components=%d vertex_outputs=%d fragment_inputs=%d",
            reinterpret_cast<const char*>(glGetString(GL_RENDERER)),varying,vertex,fragment);
        // A pause in the middle of play: every program a level can ask for should have been made as it loaded.
        AutomatedCaptureLog("scene program made in flight frame=%d fog=%d uniform_lights=%d unlit=%d layer=%d diffuse=%d shadows=%d cockpit=%d",
            AutomatedCaptureFrameIndex(),int(fog_mode),int(uniform_lights),int(unlit_pass),int(layer_interface),int(diffuse_pass),shadow_level,int(cockpit));
    }
    auto fragment = SceneFragmentShader;
    if (shadows) {
        // Points of a unit disc along a spiral, written out once so a tap
        // costs no trigonometry: the count, then the points themselves. The
        // filter's cover equal areas. The search's start at the centre and
        // step outward evenly, crowding the middle, where a caster close in
        // front of the receiver is only to be found.
        const auto taps = [](const char* name,int fallback) {
            const int at = FindArg(const_cast<char*>(name));
            return at && at+1 < MAX_ARGS ? std::max(4,std::min(std::atoi(GameArgs[at+1]),64)) : fallback;
        };
        const auto share = [](const char* name,float fallback) {
            const int at = FindArg(const_cast<char*>(name));
            return std::to_string(at && at+1 < MAX_ARGS ? std::max(0.f,std::min(float(std::atof(GameArgs[at+1])),1.e6f)) : fallback);
        };
        const auto disc = [](const std::string& name,int count,bool search) {
            std::string text = "#define "+name+" "+std::to_string(count)+"\n#define "+name+"_POINTS ";
            for (int i = 0; i < count; ++i) {
                const float radius = search ? static_cast<float>(i)/count : std::sqrt((i+.5f)/count), angle = i*2.39996323f;
                char point[96];
                snprintf(point,sizeof(point),"%svec3(%.6f,%.6f,%.6f)",i ? "," : "",radius*std::cos(angle),radius*std::sin(angle),radius);
                text += point;
            }
            return text+"\n";
        };
        // Four texels: the nine-tap filter reaches two and a half, and the
        // comparison point must clear the receiving plane beyond that.
        fragment.insert(fragment.find('\n')+1,"#extension GL_ARB_gpu_shader5 : require\n#define SCENE_SHADOW_RECEIVER 1\n#define SCENE_SHADOW_NEAR "+std::to_string(SceneShadowNear)+
            "\n#define SCENE_SHADOW_SPREAD "+std::to_string(SceneShadowSpread)+"\n#define SCENE_SHADOW_EMBEDDED 0.1\n#define SCENE_SHADOW_BIAS_TEXELS 4.0\n"+
            // A sized emitter's taps follow the receiver's own plane, so the
            // comparison point need only clear one bilinear footprint. The cone
            // is the widest penumbra, as a tangent seen from the emitter: wider
            // and the taps stand too far apart to find the casters. The slack
            // widens the cone a caster must stand in, since the casters' one
            // averaged distance places its edge only roughly; at 2 the soft
            // edges come out as wide as a path tracer draws them.
            "#define SCENE_SHADOW_SOFT_BIAS_TEXELS 2.0\n#define SCENE_SHADOW_CONE "+std::to_string(SceneShadowCone)+"\n#define SCENE_SHADOW_SLACK "+std::to_string(SceneShadowSlack)+"\n"+
            "#define SCENE_MOVER_TRIAL "+std::to_string(FindArg(const_cast<char*>("-mover-trial")) ? std::atoi(GameArgs[FindArg(const_cast<char*>("-mover-trial"))+1]) : 0)+"\n"+
            "#define SCENE_MOVER_GRID_X "+std::to_string(SceneMoverGridX)+"\n#define SCENE_MOVER_GRID_Y "+std::to_string(SceneMoverGridY)+
            "\n#define SCENE_MOVER_GRID_Z "+std::to_string(SceneMoverGridZ)+"\n#define SCENE_MOVER_COVER "+(SceneMoverCoverRequested() ? "1" : "0")+"\n"+
            disc("SCENE_SHADOW_SEARCH",taps("-shadow-search",8),true)+disc("SCENE_SHADOW_TAPS",taps("-shadow-taps",16),false)+
            disc("SCENE_SHADOW_SEARCH_FEW",taps("-shadow-search",8)/2,true)+disc("SCENE_SHADOW_TAPS_FEW",taps("-shadow-taps",16)/2,false)+
            // What an emitter must give a point, as a share of full brightness,
            // for its shadow there to be asked of more than one read of its
            // map, and for it to be asked in every direction.
            SceneLightResponseDefinitions()+
            // An emitter that would show as less than half a display step is not
            // asked for its shadow; a lamp shows as the root of what it gives.
            "#define SCENE_SHADOW_UNSEEN .002\n#define SCENE_LAMP_UNSEEN .0001\n#define SCENE_SHADOW_DIM "+share("-shadow-dim",.03f)+"\n#define SCENE_SHADOW_MID "+share("-shadow-mid",.15f)+"\n"+
            "#define SCENE_SHADOW_DEBUG "+(FindArg("-scene-shadow-debug") ? "1" : "0")+"\n"+
            "#define SCENE_SHADING_DEBUG "+std::to_string(FindArg("-scene-shading-debug") && FindArg("-capture-frame") ?
                std::atoi(GameArgs[FindArg("-scene-shading-debug")+1]) : 0)+"\n"+
            "#define SCENE_BOUNCE "+(bounce ? "1" : "0")+"\n"+
            SceneBounceDefinitions(FindArg("-bounce-offset") && FindArg("-bounce-offset")+1 < MAX_ARGS ? float(std::atof(GameArgs[FindArg("-bounce-offset")+1])) : .5f));
    }
    if (cockpit) fragment.insert(fragment.find('\n')+1,"#define SCENE_COCKPIT 1\n"+SceneCockpitDefinitions()+SceneLightResponseDefinitions());
    if(cached) {
        fragment.replace(0,fragment.find('\n'),"#version 430 core");
        fragment.insert(fragment.find('\n')+1,"#define SCENE_DISPLAY_FOG 1\n");
    }
    if(cached && FindArg("-scene-display-fog-oracle")) {
        fragment.replace(0,fragment.find('\n'),"#version 430 core");
        fragment.insert(fragment.find('\n')+1,"#define SCENE_DISPLAY_FOG_ORACLE 1\n");
    }
    fragment.insert(fragment.find('\n')+1,"#define SCENE_FOG_SLICES "+std::to_string(SceneFogFieldSlices)+".0\n");
    fragment.insert(fragment.find('\n')+1,"#define SCENE_CURVE_SLICES "+std::to_string(FogDepthSlices(true))+".0\n");
    if(FindArg("-scene-fog-arithmetic-reference")) {
        const auto replace=[&](const std::string& from,const std::string& to) {
            const auto at=fragment.find(from);
            if(at==std::string::npos) Error("Fog arithmetic probe source mismatch");
            fragment.replace(at,from.size(),to);
        };
        replace("float slices = fog_field_color.w!=0.0 ? SCENE_CURVE_SLICES : SCENE_FOG_SLICES;","float slices = float(textureSize(scene_fog_field,0).z-1);");
        replace("float visible=min(column,1.0);","float visible=column/max(1.0,column);");
    }
    fragment.insert(fragment.find('\n')+1,std::string("#define SCENE_DIFFUSE_PASS ")+(diffuse_pass ? "1\n" : "0\n"));
    fragment.insert(fragment.find('\n')+1,std::string("#define SCENE_HIGHLIGHTS ")+(diffuse_pass ? "0\n" : "1\n"));
    fragment.insert(fragment.find('\n')+1,std::string("#define SCENE_UNLIT_PASS ")+(unlit_pass ? "1\n" : "0\n"));
    fragment.insert(fragment.find('\n')+1,std::string("#define SCENE_EARLY_SOFT_ALPHA ")+
        (FindArg("-scene-soft-alpha-late-reference") ? "0\n" : "1\n"));
    if (layer_interface) fragment.insert(fragment.find("void main()"),ParticleEdgeShader);
    fragment.insert(fragment.find('\n')+1,std::string("#define SCENE_PARTICLE_LAYER ")+(layer_interface ? "1\n" : "0\n"));
    fragment.insert(fragment.find('\n')+1,"#define SCENE_FOG_MODE "+std::to_string(fog_mode)+"\n"+SceneShownDefinitions());
    auto vertex = SceneVertexShader;
    if (shadows) vertex.insert(vertex.find('\n')+1,"#define SCENE_SHADOW_VERTEX 1\n");
    if(inline_lights) {
        vertex.insert(vertex.find('\n')+1,"#define SCENE_INLINE_LIGHTS 1\n");
        fragment.insert(fragment.find('\n')+1,"#define SCENE_INLINE_LIGHTS 1\n");
    }
    if (uniform_lights) {
        const std::string definitions = "#define SCENE_UNIFORM_LIGHT_STORAGE 1\n#define SCENE_UNIFORM_LIGHT_RECORDS "+
            std::to_string(SceneUniformLightCapacity()*4)+"\n";
        vertex.insert(vertex.find('\n')+1,definitions);
        fragment.insert(fragment.find('\n')+1,definitions);
    }
    if (unlit_pass) vertex.insert(vertex.find('\n')+1,"#define SCENE_UNLIT_PASS 1\n");
    static const bool fine = [] {
        GLint count = 0; glGetIntegerv(GL_NUM_EXTENSIONS,&count);
        for (GLint i = 0; i < count; ++i) {
            const char* name = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS,GLuint(i)));
            if (name && !std::strcmp(name,"GL_ARB_derivative_control")) return true;
        }
        return false;
    }();
    if (shadows && !unlit_pass && !cockpit && fine)
        fragment.insert(fragment.find('\n')+1,"#extension GL_ARB_derivative_control : require\n#define SCENE_LAMPS_SHARED 1\n");
    if (!scene_shader.AttachSource(vertex.c_str(), fragment.c_str())) return program;
    if (uniform_lights) {
        const auto block=glGetUniformBlockIndex(scene_shader.Handle(),"SceneLightBlock");
        if (block!=GL_INVALID_INDEX) glUniformBlockBinding(scene_shader.Handle(),block,9);
    }
    // Resolve the shader interface at link time, never by string in a view.
    scene_uniforms.colortexture = scene_shader.FindUniform("colortexture");
    scene_uniforms.planar_texture = scene_shader.FindUniform("planar_texture");
    scene_uniforms.lightmaptexture = scene_shader.FindUniform("lightmaptexture");
    scene_uniforms.scene_lights = scene_shader.FindUniform("scene_lights");
    scene_uniforms.scene_influences = scene_shader.FindUniform("scene_influences");
    scene_uniforms.instance_uvs = scene_shader.FindUniform("instance_uvs");
    scene_uniforms.instance_positions = scene_shader.FindUniform("instance_positions");
    scene_uniforms.scene_reflections = scene_shader.FindUniform("scene_reflections");
    scene_uniforms.specular_texture = scene_shader.FindUniform("specular_texture");
    scene_uniforms.scene_fog = scene_shader.FindUniform("scene_fog");
    scene_uniforms.fog_field_range = scene_shader.FindUniform("fog_field_range");
    scene_uniforms.fog_ray_density = scene_shader.FindUniform("fog_ray_density");
    scene_uniforms.display_fog_active = scene_shader.FindUniform("display_fog_active");
    scene_uniforms.display_fog_mapping = scene_shader.FindUniform("display_fog_mapping");
    scene_uniforms.fog_field_color = scene_shader.FindUniform("fog_field_color");
    scene_uniforms.fog_debug = scene_shader.FindUniform("fog_debug");
    scene_uniforms.dynamic_light_only = scene_shader.FindUniform("dynamic_light_only");
    scene_uniforms.scene_shadow_softness = scene_shader.FindUniform("scene_shadow_softness");
    scene_uniforms.scene_light_facing = scene_shader.FindUniform("scene_light_facing");
    scene_uniforms.scene_light_faceted = scene_shader.FindUniform("scene_light_faceted");
    scene_uniforms.scene_lamps_off = scene_shader.FindUniform("scene_lamps_off");
    scene_uniforms.scene_light_response = scene_shader.FindUniform("scene_light_response");
    scene_uniforms.scene_range = scene_shader.FindUniform("scene_range");
    scene_uniforms.scene_lamps_kept = scene_shader.FindUniform("scene_lamps_kept");
    scene_uniforms.scene_lamp_bounced = scene_shader.FindUniform("scene_lamp_bounced");
    scene_uniforms.scene_lamps_shared = scene_shader.FindUniform("scene_lamps_shared");
    scene_uniforms.scene_mover_lamps = scene_shader.FindUniform("scene_mover_lamps");
    scene_uniforms.scene_mover_grid = scene_shader.FindUniform("scene_mover_grid");
    if (cockpit) {
        scene_uniforms.scene_cockpit_low = scene_shader.FindUniform("scene_cockpit_low");
        scene_uniforms.scene_cockpit_scale = scene_shader.FindUniform("scene_cockpit_scale");
        scene_uniforms.scene_cockpit_turn = scene_shader.FindUniform("scene_cockpit_turn");
        scene_uniforms.scene_cockpit_ambient = scene_shader.FindUniform("scene_cockpit_ambient");
    }
    scene_uniforms.surface_prepass = scene_shader.FindUniform("surface_prepass");
    scene_uniforms.scene_occlusion_enabled = scene_shader.FindUniform("scene_occlusion_enabled");
    scene_uniforms.scene_occlusion = scene_shader.FindUniform("scene_occlusion");
    scene_uniforms.scene_occlusion_intensity = scene_shader.FindUniform("scene_occlusion_intensity");
    scene_uniforms.scene_highlight_suppression = scene_shader.FindUniform("scene_highlight_suppression");
    scene_uniforms.scene_highlight_gamma = scene_shader.FindUniform("scene_highlight_gamma");
    scene_uniforms.scene_highlight_threshold = scene_shader.FindUniform("scene_highlight_threshold");
    scene_uniforms.opaque_depth = scene_shader.FindUniform("opaque_depth");
    scene_uniforms.depth_snapshot_origin = scene_shader.FindUniform("depth_snapshot_origin");
    scene_uniforms.fragment_mapping = scene_shader.FindUniform("fragment_mapping");
    scene_uniforms.volume_mapping = scene_shader.FindUniform("volume_mapping");
    scene_uniforms.volume_edge_only = scene_shader.FindUniform("volume_edge_only");
    scene_uniforms.planar_projection = scene_shader.FindUniform("planar_projection");
    glUniformBlockBinding(scene_shader.Handle(),glGetUniformBlockIndex(scene_shader.Handle(),"SceneDrawBlock"),7);
    glUniformBlockBinding(scene_shader.Handle(),glGetUniformBlockIndex(scene_shader.Handle(),"SceneViewBlock"),8);
    scene_shader.Use();
    glUniform1i(scene_uniforms.colortexture,0);
    glUniform1i(scene_uniforms.planar_texture,10);
    glUniform1i(scene_uniforms.lightmaptexture,1);
    glUniform1i(scene_uniforms.scene_lights,2);
    glUniform1i(scene_uniforms.scene_influences,3);
    glUniform1i(scene_uniforms.instance_uvs,4);
    glUniform1i(scene_uniforms.instance_positions,5);
    glUniform1i(scene_uniforms.scene_reflections,9);
    glUniform1i(scene_uniforms.specular_texture,8);
    glUniform1i(scene_uniforms.scene_fog,6);
    glUniform1i(scene_shader.FindUniform("scene_fog_field"),12);
    glUniform1i(scene_shader.FindUniform("display_fog"),14);
    glUniform1i(scene_shader.FindUniform("fog_intervals"),14);
    glUniform1i(scene_shader.FindUniform("scene_fog_nodes"),13);
    glUniform1i(scene_uniforms.scene_occlusion,11);
    glUniform1i(scene_uniforms.opaque_depth,7);
    if (cockpit) glUniform1i(scene_shader.FindUniform("scene_cockpit_light"),SceneCockpitUnit);
    if (shadows) {
        glUniform1i(scene_shader.FindUniform("scene_shadow_maps"),15);
        glUniform1i(scene_shader.FindUniform("scene_shadow_depths"),SceneShadowDepthUnit);
        glUniform1i(scene_shader.FindUniform("scene_lamp_cache"),SceneLampCacheUnit);
        glUniform1i(scene_shader.FindUniform("scene_lamp_faces"),SceneLampCacheUnit+1);
        glUniform1i(scene_shader.FindUniform("scene_lamp_bounce"),SceneLampBounceUnit);
        glUniform1i(scene_shader.FindUniform("scene_mover_maps"),SceneMoverUnit);
        glUniform1i(scene_shader.FindUniform("scene_mover_depths"),SceneMoverUnit+1);
        glUniform1i(scene_shader.FindUniform("scene_mover_cover"),SceneMoverCoverUnit);
        glUniform1i(scene_shader.FindUniform("scene_mover_table"),SceneMoverUnit+2);
        glUniform1i(scene_shader.FindUniform("scene_mover_cells"),SceneMoverUnit+3);
        if (bounce) {
            glUniform1i(scene_shader.FindUniform("scene_bounce"),SceneBounceUnit);
            glUniform1i(scene_shader.FindUniform("scene_bounce_extents"),SceneBounceUnit+1);
            glUniform1i(scene_shader.FindUniform("scene_bounce_back"),SceneBounceUnit+2);
        }
    }
    return program;
}

GL4Renderer::FogFieldProgram& GL4Renderer::FogProgram(bool scalar_field,bool half_field,FogKernel kernel) {
    const size_t format=(scalar_field ? 2 : 0)+(half_field ? 1 : 0);
    auto& target = scene_fog_field_programs[format+4*size_t(kernel)];
    auto& scene_fog_field_shader = target.shader;
    if (scene_fog_field_shader.Handle()) return target;
    PERF_MARKER_SCOPE("Scene.FirstUse.FogProgram");
    if (AutomatedCaptureFrameIndex() >= 0) AutomatedCaptureLog("fog program made in flight frame=%d scalar=%d half=%d kernel=%d",
        AutomatedCaptureFrameIndex(),int(scalar_field),int(half_field),int(kernel));
    const int field_rows = SceneFogGroupRows();
    std::string source = SceneLightingShader;
    source.replace(0,source.find('\n'),"#version 430 core");
    source += "\nuniform samplerBuffer scene_fog;\n";
    source += "\nuniform samplerBuffer scene_fog_nodes;\n";
    source += FogFieldDefinitions();
    source += SceneFogIntersectionShader;
    source += "\n#define SCENE_FOG_SLICES "+std::to_string(FogDepthSlices(scalar_field))+"\n";
    if (kernel==FogKernel::CompactBins) source += "\n#define SCENE_FOG_COMPACT 1\n#define SCENE_FOG_EVENT_CAPACITY "+
        std::to_string(FindArg("-scene-fog-compact-single-probe") ? 1 : 8)+"\n";
    if (kernel==FogKernel::Repair) source += "\n#define SCENE_FOG_OVERFLOW_REPAIR 1\n";
    if (kernel==FogKernel::Intervals) source += "\n#define SCENE_FOG_INTERVALS 1\n";
    source += "\n#define SCENE_FOG_LANES "+std::to_string(SceneFogFieldColumns*field_rows)+"\n";
    source += "\n#define SCENE_FOG_GROUP_X "+std::to_string(SceneFogFieldColumns)+"\n";
    source += "\n#define SCENE_FOG_GROUP_Y "+std::to_string(field_rows)+"\n";
    if(scalar_field) source+="\n#define SCENE_FOG_CURVE 1\n";
    source += "\n#define SCENE_FOG_FIELD_FORMAT ";
    source += half_field ? "rgba16f\n" : "rgba32f\n";
    source += SceneFogFieldComputeShader;
    scene_fog_field_shader.AttachComputeSource(source.c_str());
    glUniformBlockBinding(scene_fog_field_shader.Handle(),glGetUniformBlockIndex(scene_fog_field_shader.Handle(),"SceneViewBlock"),8);
    scene_fog_field_shader.Use();
    glUniform1i(scene_fog_field_shader.FindUniform("scene_fog"),6);
    glUniform1i(scene_fog_field_shader.FindUniform("scene_fog_nodes"),13);
    glUniform1i(scene_fog_field_shader.FindUniform("scene_influences"),3);
    target.range = scene_fog_field_shader.FindUniform("fog_field_range");
    target.overflow_offset = scene_fog_field_shader.FindUniform("fog_overflow_offset");
    return target;
}
void GL4Renderer::PrepareFogTileProgram() {
    if (!scene_fog_tile_program.Handle()) {
        std::string source=SceneLightingShader;
        source.replace(0,source.find('\n'),"#version 430 core");
        source+="\nuniform samplerBuffer scene_fog_nodes;\n";
        source+=FogFieldDefinitions();
        source+=SceneFogTileComputeShader;
        scene_fog_tile_program.AttachComputeSource(source.c_str());
        glUniformBlockBinding(scene_fog_tile_program.Handle(),glGetUniformBlockIndex(scene_fog_tile_program.Handle(),"SceneViewBlock"),8);
        scene_fog_tile_program.Use();
        glUniform1i(scene_fog_tile_program.FindUniform("scene_influences"),3);
        glUniform1i(scene_fog_tile_program.FindUniform("scene_fog_nodes"),13);
    }
}
void GL4Renderer::BuildDisplayFog(GLuint depth_texture,const d3scene::Rect& area,float near_z,float field_range,bool diagnostic) {
    const int w=scene_fog_field_width+1,h=scene_fog_field_height+1;
    glActiveTexture(GL_TEXTURE14);
    if(!display_fog_image) glGenTextures(1,&display_fog_image);
    glBindTexture(GL_TEXTURE_2D,display_fog_image);
    if(w!=display_fog_width || h!=display_fog_height) {
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32UI,w,h,0,GL_RGBA_INTEGER,GL_UNSIGNED_INT,nullptr);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        display_fog_width=w; display_fog_height=h;
    }
    if(!display_fog_program.Handle()) {
        display_fog_program.AttachComputeSource(SceneDisplayFogCompute);
        display_fog_origin=display_fog_program.FindUniform("depth_rect");
        display_fog_near_range=display_fog_program.FindUniform("near_range");
    }
    display_fog_program.Use();
    glUniform4i(display_fog_origin,area.x,area.y,area.width,area.height);
    glUniform2f(display_fog_near_range,near_z,field_range);
    glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D,depth_texture);
    glActiveTexture(GL_TEXTURE12); glBindTexture(GL_TEXTURE_3D,scene_fog_field_texture);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    glBindImageTexture(0,display_fog_image,0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA32UI);
    GLuint fq[2]{};
    if(diagnostic && AutomatedCapturePending() && FindArg("-scene-display-fog-audit")) {
        glGenQueries(2,fq); glQueryCounter(fq[0],GL_TIMESTAMP);
    }
    glDispatchCompute((w+7)/8,(h+7)/8,1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
    if(fq[0]) {
        glQueryCounter(fq[1],GL_TIMESTAMP);
        GLuint64 a,b; glGetQueryObjectui64v(fq[0],GL_QUERY_RESULT,&a); glGetQueryObjectui64v(fq[1],GL_QUERY_RESULT,&b);
        glDeleteQueries(2,fq);
        AutomatedCaptureLog("display fog %dx%d GPU ms=%.6f",w,h,double(b-a)*1.e-6);
        glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
        glActiveTexture(GL_TEXTURE14); glBindTexture(GL_TEXTURE_2D,display_fog_image);
        std::vector<unsigned> values(size_t(w)*h); glGetTexImage(GL_TEXTURE_2D,0,GL_RED_INTEGER,GL_UNSIGNED_INT,values.data());
        size_t good=0; for(auto v:values) good+=v!=0xbc003c00u; // Half pair (1,-1) denotes an empty interval.
        AutomatedCaptureLog("display fog certified %u/%u",unsigned(good),unsigned(w*h));
    }
    glBindImageTexture(0,0,0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA32UI);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set=0;
}
void GL4Renderer::PrepareFogExecution() {
    const int samples = framebuffers[framebuffer_current_draw].Samples();
    if (prepared_fog_samples == samples) return;
    // Linking is not execution: drivers can compile a different machine-code
    // pipeline on first dispatch/draw. Submit a tiny, self-contained material
    // workload through the real executor, not a second copy of its GL state.
    // Its assets, image and view history never belong to the playable level.
    d3scene::SceneAssets calibration;
    const auto frame=d3scene::makeFogReadinessScene(calibration);
    d3scene::View view; view.kind=d3scene::ViewKind::Preview; view.history_key=1; view.room=0;
    view.viewport=view.projection_anchor={0,0,8,8};
    const auto plan=d3scene::prepareViewImages(*frame,{{1,view,1,uint32_t(samples),false}});
    RenderViewImage(plan.images().front(),ScenePictureDeep() ? GL_RGBA16F : GL_RGBA8);
    // Warm the same image-store format and program used by the opaque view.
    // The preview has no AO prepass of its own; its resolved depth is a valid
    // representative receiver for this calibration dispatch.
    if(DisplayFogRequested() && scene_fog_field_texture && scene_fog_field_slices==FogDepthSlices(true)) {
        auto& target=scene_view_images.at(plan.images().front().image()).buffer;
        BuildDisplayFog(target.DepthTextureForRead(),{0,0,int(target.Width()),int(target.Height())},.1f,1.f,false);
    }
    GLsync done=glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
    if (!done || glClientWaitSync(done,GL_SYNC_FLUSH_COMMANDS_BIT,GL_TIMEOUT_IGNORED)==GL_WAIT_FAILED) Error("Fog execution preparation failed");
    glDeleteSync(done);
    RetireScene();
    prepared_fog_samples=samples;
}
GL4Renderer::SceneGpuTimer::SceneGpuTimer(GL4Renderer& renderer,const char* name) {
    static const int asked = FindArg("-capture-frame") ? FindArg("-scene-gpu-steps") : 0;
    if (!asked || AutomatedCaptureFrameIndex() < 0) return;
    static const double least = std::atof(GameArgs[asked+1]);
    auto& steps = renderer.scene_gpu_steps;
    for (auto& read = renderer.scene_gpu_steps_read; read < steps.size(); ++read) {
        auto& step = steps[read];
        GLint done = 0;
        if (step.end) glGetQueryObjectiv(step.end,GL_QUERY_RESULT_AVAILABLE,&done);
        if (!done) break;
        GLuint64 a = 0, b = 0;
        glGetQueryObjectui64v(step.begin,GL_QUERY_RESULT,&a); glGetQueryObjectui64v(step.end,GL_QUERY_RESULT,&b);
        if (double(b-a)*1.e-6 > least) AutomatedCaptureLog("gpu step frame=%d %s ms=%.2f",step.frame,step.name,double(b-a)*1.e-6);
        glDeleteQueries(1,&step.begin); glDeleteQueries(1,&step.end);
    }
    owner = &renderer; number = steps.size();
    SceneGpuStep step{name,AutomatedCaptureFrameIndex(),0,0};
    glGenQueries(1,&step.begin); glQueryCounter(step.begin,GL_TIMESTAMP);
    steps.push_back(step);
}
GL4Renderer::SceneGpuTimer::~SceneGpuTimer() {
    if (!owner) return;
    auto& step = owner->scene_gpu_steps[number];
    glGenQueries(1,&step.end); glQueryCounter(step.end,GL_TIMESTAMP);
}
void GL4Renderer::PrepareVolumeComposite() {
    if (scene_volume_composite.Handle()) return;
    extern const char* blitVertexSrc;
    const std::string composite = std::string(R"GLSL(#version 330 core
uniform sampler2D particles;
uniform sampler2D opaque_depth;
uniform ivec2 depth_snapshot_origin;
uniform vec4 rectangle;
uniform vec4 layer_extent; // active pixels, reciprocal storage extent
out vec4 color;
)GLSL") + ParticleEdgeShader + R"GLSL(
void main() {
    if (volume_edge_only != 0 && particleDepthEdge(gl_FragCoord.xy)) discard;
    vec2 pixel = (gl_FragCoord.xy-rectangle.xy)/rectangle.zw*layer_extent.xy;
    color = texture(particles,clamp(pixel,vec2(0.5),layer_extent.xy-0.5)*layer_extent.zw);
}
)GLSL";
    scene_volume_composite.AttachSource(blitVertexSrc,composite.c_str());
    scene_volume_composite.Use();
    glUniform1i(scene_volume_composite.FindUniform("particles"),14);
    glUniform1i(scene_volume_composite.FindUniform("opaque_depth"),7);
    scene_volume_rectangle = scene_volume_composite.FindUniform("rectangle");
    scene_volume_extent = scene_volume_composite.FindUniform("layer_extent");
    scene_volume_mapping = scene_volume_composite.FindUniform("volume_mapping");
    scene_volume_edge = scene_volume_composite.FindUniform("volume_edge_only");
    scene_volume_depth_origin = scene_volume_composite.FindUniform("depth_snapshot_origin");
    glGenSamplers(1,&scene_volume_sampler);
    glSamplerParameteri(scene_volume_sampler,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glSamplerParameteri(scene_volume_sampler,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glSamplerParameteri(scene_volume_sampler,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glSamplerParameteri(scene_volume_sampler,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
}
int GL4Renderer::LevelProgramFamily() const {
    return (SceneShadowsRequested() ? SceneBounceRequested() ? 2 : 1 : 0)+(SupersamplingFactor() > 1 ? 4 : 0)+
        (SceneShadowsRequested() && OpenGL_preferred_state.lamp_lighting ? 8+(SceneLampCacheRequested() ? 16 : 0)+(SceneLampBounceRequested() ? 32 : 0) : 0);
}
// Asks for the regular world / cockpit / HUD families. Don't multiply this by
// every diagnostic, high-emitter or AA permutation; uncommon combinations
// still resolve through the same cache on first use.
void GL4Renderer::AskLevelPrograms(bool has_fog) {
    const auto prepare = [&](size_t fog_mode) {
        SceneRasterProgram(fog_mode,true,false,false);
        SceneRasterProgram(fog_mode,true,false,false,true);
        SceneRasterProgram(fog_mode,true,true,false);
        if (SupersamplingFactor() > 1) SceneRasterProgram(fog_mode,true,true,true);
        if (SceneShadowsRequested()) {
            const int level = SceneBounceRequested() ? 2 : 1;
            SceneRasterProgram(fog_mode,true,false,false,false,level);
            SceneRasterProgram(fog_mode,true,false,false,true,level);
            if (fog_mode == 0) {
                SceneRasterProgram(fog_mode,true,false,false,false,0,true);
                SceneRasterProgram(fog_mode,true,false,false,true,0,true);
                PrepareSceneCockpitProgram(level > 1);
            }
        }
    };
    prepare(0);
    if (has_fog) {
        const bool field = SceneFogFieldEnabled(d3scene::Camera{});
        prepare(field ? 2 : 1);
        if (field && !DisplayFogRequested()) prepare(3);
    }
    // And what works the light out: the shadow maps, the lamps' kept light, and what the walls give one another of it.
    if (SceneShadowsRequested()) {
        PrepareSceneShadowProgram();
        if (OpenGL_preferred_state.lamp_lighting) {
            if (SceneMoverShadowsRequested()) PrepareSceneMoverProgram();
            if (SceneLampCacheRequested()) PrepareSceneLampBakeProgram();
            if (SceneLampBounceRequested()) for (int which = 0; which < SceneLampBouncePrograms; ++which) PrepareSceneLampBounceProgram(which);
        }
    }
}
// Links the level's programs while it loads, or all at once where a choice in the menu asks for others that are not there.
void GL4Renderer::LinkLevelPrograms(bool has_fog) {
    auto* previous = ShaderProgram::Current();
    const auto began = std::chrono::steady_clock::now();
    AskLevelPrograms(has_fog);
    if (has_fog && SceneFogFieldEnabled(d3scene::Camera{})) {
        // Which of these a view takes turns on how many fogs it looks through and of how many colors.
        PrepareFogTileProgram();
        FogProgram(true,true,FogKernel::CompactBins); FogProgram(true,true,FogKernel::Repair);
        if (!DisplayFogRequested()) FogProgram(true,true,FogKernel::Intervals);
    }
    if (SupersamplingFactor() > 1) PrepareVolumeComposite();
    framebuffers[framebuffer_current_draw].PrepareDepthResolve();
    prepared_level_family = LevelProgramFamily(); prepared_level_fog = has_fog; level_programs_drawn = 0;
    AutomatedCaptureLog("level programs: family %d linked in %.1f ms",prepared_level_family,
        std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count());
    if (previous) previous->Use(); else ShaderProgram::ClearBinding();
}
void GL4Renderer::CopyLighting(const renderer_preferred_state& from,renderer_preferred_state& to) {
    to.dynamic_shadows = from.dynamic_shadows; to.soft_shadows = from.soft_shadows; to.dynamic_bounce = from.dynamic_bounce;
    to.lamp_lighting = from.lamp_lighting; to.mirror_lighting = from.mirror_lighting;
}
// Begins what a choice of lighting needs, or takes up what has come back of it, so many at most. True once all of it is there.
bool GL4Renderer::ReadyLightingPrograms(const renderer_preferred_state& choice,int acts,bool awaited) {
    renderer_preferred_state current = OpenGL_preferred_state;
    CopyLighting(choice,OpenGL_preferred_state);
    auto* previous = ShaderProgram::Current();
    ShaderProgram::Ahead(acts,awaited);
    AskLevelPrograms(prepared_level_fog);
    const bool ready = ShaderProgram::EndAhead();
    if (previous) previous->Use(); else ShaderProgram::ClearBinding();
    CopyLighting(current,OpenGL_preferred_state);
    return ready;
}
// Works out some of the light of lamps that are not shown yet, so that the first frame to show them need not work out all of it.
void GL4Renderer::RehearseLighting(const d3scene::Presentation& frame) {
    PERF_MARKER_SCOPE("Scene.LightingToCome");
    const renderer_preferred_state current = OpenGL_preferred_state;
    CopyLighting(lighting_wanted,OpenGL_preferred_state);
    // Maps the lighting still shown reads are left as they are.
    if (!scene_shadow_texture) MakeSceneShadowMaps();
    else {
        UpdateSceneLampCache(frame);
        if (scene_lamp_cache_ready && SceneLampBounceRequested()) { BindSceneLampCache(); UpdateSceneLampBounce(frame); }
        lighting_rehearsed = scene_lamp_cache_ready && scene_lamp_cache_whole && (!SceneLampBounceRequested() || scene_lamp_bounce.ready);
    }
    CopyLighting(current,OpenGL_preferred_state);
}
// Once a frame, when it has been shown.
void GL4Renderer::AdvanceLighting() {
    if (prepared_level_family < 0) return;
    if (lighting_waits) {
        // The menu is up, and what is asked for is wanted now.
        if (!lighting_rehearses) {
            if (!ReadyLightingPrograms(lighting_wanted,4,true)) return;
            if (LampsToCome(OpenGL_preferred_state,lighting_wanted)) {
                lighting_rehearses = true; lighting_rehearsed = false; lighting_patience = 90;
                return;
            }
        } else if (!lighting_rehearsed && --lighting_patience > 0) return;
        CopyLighting(lighting_wanted,OpenGL_preferred_state);
        lighting_waits = lighting_rehearses = false; lamps_shown = OpenGL_preferred_state.lamp_lighting && SceneShadowsRequested();
        AutomatedCaptureLog("lighting: what the choice needs is there, frame=%d",AutomatedCaptureFrameIndex());
        return;
    }
    // Once the level's own programs have been drawn with.
    if (lighting_programs_ready || level_programs_drawn != SIZE_MAX || !ShaderProgram::CanBeAhead()) return;
    static const bool wanted = !FindArg("-no-lighting-ahead");
    if (!wanted) return;
    renderer_preferred_state choice = OpenGL_preferred_state;
    choice.dynamic_shadows = true;
    for (const int which : {0,1,2}) {  // with the lamps; without them, and what light the walls give back; and without that
        choice.lamp_lighting = which == 0; choice.dynamic_bounce = which < 2;
        if (!ReadyLightingPrograms(choice,1,false)) return;
    }
    lighting_programs_ready = true;
    AutomatedCaptureLog("lighting: every choice's programs are there, frame=%d",AutomatedCaptureFrameIndex());
}
void GL4Renderer::PrepareLevelPrograms(bool has_fog) {
    LinkLevelPrograms(has_fog);
    auto* previous = ShaderProgram::Current();
    if (has_fog) {
        if (SceneFogFieldEnabled(d3scene::Camera{})) {
            // Single-color fog in half storage is the usual field. The view
            // still chooses the precision it actually needs; never downshift
            // a dense field just because a cheaper program is already linked.
            PrepareFogExecution();
        }
    }
    if (previous) previous->Use(); else ShaderProgram::ClearBinding();
}
d3scene::VisibilityReport GL4Renderer::ExecuteSceneView(const d3scene::PreparedView& prepared,const SceneRasterTarget& target) {
    PERF_MARKER_SCOPE("Scene.ExecuteView");
    const auto& presentation = prepared.frame();
    const bool detailed_statistics = presentation.data().draw_statistics;
    const auto& view = prepared.view();
    if (scene_asset_lifetime != presentation.data().scene_lifetime)
        Error("Scene target was selected before establishing its scene lifetime");
    auto& output = target.framebuffer;
    auto& depth = target.depth;
    GLuint depth_for_sampling = depth.texture;
    const auto raster = target.raster;
    const bool owns_world_products = target.role == SceneOutputRole::MainWorld;
    const bool writes_protection = post_protection_mask.mask_texture != 0 &&
        (owns_world_products || target.role == SceneOutputRole::SceneLayer);
    const auto& visibility = prepared.visibility();
    // Compositing admission rejects depth-tested materials. Color-only canvas
    // work must not invalidate a still-current world depth resolve.
    const bool writes_target_depth = view.clear_depth || visibility.ordering != d3scene::ViewOrdering::Compositing;
    if (AutomatedCapturePending() || AutomatedCaptureFrameIndex() == 0)
        AutomatedCaptureLog("scene view collection=%llu target=%u projection=%u surfaces=%u",
            static_cast<unsigned long long>(view.collection),static_cast<unsigned>(view.target),
            static_cast<unsigned>(view.projection),static_cast<unsigned>(visibility.surfaces.size()));
    if (AutomatedCapturePending() && FindArg("-capture-shadow-lab")) {
        // The shadow lab's prediction rebuilds every pixel's ray from this.
        const auto& camera = visibility.camera;
        const auto& t = camera.transform; const auto& p = camera.projection;
        AutomatedCaptureLog("shadow lab view target=%u projection=%u position=%.5f,%.5f,%.5f right=%.6f,%.6f,%.6f up=%.6f,%.6f,%.6f forward=%.6f,%.6f,%.6f "
            "scale=%.7f,%.7f offset=%.7f,%.7f near=%.5f viewport=%d,%d,%d,%d",
            static_cast<unsigned>(view.target),static_cast<unsigned>(view.projection),t.position.x,t.position.y,t.position.z,
            t.right.x,t.right.y,t.right.z,t.up.x,t.up.y,t.up.z,t.forward.x,t.forward.y,t.forward.z,
            p.x_scale,p.y_scale,p.x_offset,p.y_offset,p.near_distance,view.viewport.x,view.viewport.y,view.viewport.width,view.viewport.height);
    }
    if (FindArg("-scene-lod-probe") && (AutomatedCapturePending() || AutomatedCaptureFrameIndex() == 0)) {
        std::vector<unsigned> polygons(presentation.data().model_instances.size(),0);
        for (const auto& item : visibility.surfaces) if (item.model) ++polygons[item.model_instance_index];
        for (size_t i = 0; i < polygons.size(); ++i) if (polygons[i]) {
            const auto& object = presentation.data().model_instances[i];
            const auto variant = d3scene::selectModelVariant(object,visibility.camera);
            AutomatedCaptureLog("scene LOD visible owner=%u variant=%u asset=%u polygons=%u",
                object.owner,variant,presentation.data().variants(object)[variant].asset->id().slot,polygons[i]);
        }
    }
    if (AutomatedCapturePending() || AutomatedCaptureFrameIndex() == 0) {
        unsigned receivers = 0;
        for (const auto& item : visibility.surfaces)
            if (item.mesh && presentation.data().meshes[item.mesh_index].receiver_polygon >= 0) ++receivers;
        if (receivers) AutomatedCaptureLog("scene receiver meshes visible=%u",receivers);
    }
    // Driver error polling is diagnostic work, not part of each view's normal
    // submission contract. Keep scene-data validation unconditional; enable
    // these stage-local GL checks explicitly in Release qualification runs.
#if !defined(RELEASE) && !defined(NDEBUG)
    constexpr bool audit_scene_gl = true;
#else
    static const bool audit_scene_gl = FindArg("-scene-gl-audit") != 0;
#endif
    const d3scene::ViewProducts products{owns_world_products,
        owns_world_products && OpenGL_preferred_state.ao_enabled && framebuffer_ok,
        owns_world_products && !target.coverage.width && !FindArg("-scene-native-particles") &&
            SupersamplingFactor() > 1,
        !(FindArg("-capture-frame") && FindArg("-scene-general-specular-reference")),
        owns_world_products && framebuffer_ok && (OpenGL_preferred_state.ao_enabled ||
            (surface_motion_prepass && SceneSurfaceTargetEnabled()))};
    // Execution is synchronous and observation-free: one renderer-owned plan
    // can be reused by main, auxiliary, image and canvas views without nesting.
    d3scene::buildViewPasses(presentation,visibility,products,scene_view_passes);
    const auto& passes = scene_view_passes;
    const auto history = target.history.prepare(presentation.data(),view,visibility.camera);
    const bool clears_sky = visibility.exterior_visible && presentation.data().sky_enabled;
    // Plan before uploading or touching driver state. An empty overlay has no
    // raster work; a depth clear or opaque-world export is still real work even
    // without surfaces. Image targets have already been initialized by their
    // owning producer. Camera history advances independently of raster work.
    if (passes.empty() && !view.clear_depth && !clears_sky) {
        target.history.commit(history);
        d3scene::VisibilityReport result;
        result.frame_sequence = presentation.data().sequence;
        result.scene_lifetime = presentation.data().scene_lifetime;
        result.view_history_key = view.history_key;
        return result;
    }
    const auto check_scene_error = [&](const char* stage) {
        if (!audit_scene_gl) return;
        const auto error = glGetError();
        if (error != GL_NO_ERROR) Error("Scene GL error 0x%x at %s",error,stage);
    };
    check_scene_error("entry");
    FlushFontBatch();
    const GLboolean inherited_scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint inherited_scissor_box[4]{};
    if (target.coverage.width || inherited_scissor) glGetIntegerv(GL_SCISSOR_BOX,inherited_scissor_box);
    GLint inherited_viewport[4]; glGetIntegerv(GL_VIEWPORT,inherited_viewport);
    glDisable(GL_SCISSOR_TEST);
    check_scene_error("font flush");
    if (audit_scene_gl && !scene_sample_resolve_verified) {
        PERF_MARKER_SCOPE("Scene.FirstUse.VerifyResolve");
        GL_VerifySceneSampleResolve();
        GL_VerifyColorReadback();
        AutomatedCaptureLog("scene readback verified: owned image, preserved targets/read mode/PBO/packing");
        scene_sample_resolve_verified = true;
        check_scene_error("sample resolve self-test");
    }
    if (owns_world_products) {
        scene_motion = d3scene::prepareImageMotion(presentation.data(),history,completed_scene_motion);
        scene_temporal_reset = !history.previous_valid;
        have_previous_view_projection = history.previous_valid;
        std::memcpy(previous_view_projection,history.previous.view_projection.data(),sizeof(previous_view_projection));
    }
    // Once per published frame, before its emitter table is uploaded: the
    // table records which emitters own a shadow map.
    PrepareSceneShadows(presentation);
    // A lighting choice changed in the menu asks for other programs: all of them now, in one pause, not one by one in flight.
    if (owns_world_products && prepared_level_family >= 0 && prepared_level_family != LevelProgramFamily()) LinkLevelPrograms(prepared_level_fog);
    PrepareSceneViewTables(prepared);
    check_scene_error("frame upload");
    const bool field_fog = scene_view_fog.count && SceneFogFieldEnabled(visibility.camera);
    const bool inline_lights = SceneInlineLightsEnabled();
    const auto& fog_volumes = d3scene::fogVolumes(presentation.data());
    d3scene::Vec3 field_color{};
    const bool scalar_field=field_fog && !FindArg("-scene-fog-vector-field") &&
        d3scene::fogFieldCommonColor(fog_volumes,scene_view_fog_volumes,field_color);
    const bool ray_field=scalar_field && d3scene::fogIntervalLayoutEligible(scene_view_fog.count,field_color) &&
        !DisplayFogRequested() && !FindArg("-scene-fog-depth-field") &&
        !(AutomatedCaptureFrameIndex()>=0 && (FindArg("-scene-fog-full-bins-reference") || FindArg("-scene-fog-compact-single-probe")));
    const size_t fog_mode = scene_view_fog.count == 0 ? 0 : (ray_field ? 3 : field_fog ? 2 : 1);
    // Once a level has shown more lights than the block holds, it stays with the programs that take any number.
    if (presentation.data().lights.size() > SceneUniformLightCapacity()) scene_lights_overflowed = true;
    const bool uniform_lights = !scene_lights_overflowed &&
        !(AutomatedCaptureFrameIndex() >= 0 && (FindArg("-scene-texture-lights-reference") ||
            (FindArg("-scene-light-storage-switch-probe") && (AutomatedCaptureFrameIndex()/10)%2 != 0)));
    const bool particle_shader = std::any_of(passes.begin(),passes.end(),[](const d3scene::ViewPass& pass) {
        return pass.kind == d3scene::ViewPassKind::SoftVolumes;
    });
    const bool specialize_volumes = particle_shader && !(AutomatedCaptureFrameIndex() >= 0 && FindArg("-scene-general-volume-reference"));
    const bool specialize_unlit = !(AutomatedCaptureFrameIndex() >= 0 && FindArg("-scene-general-unlit-reference")) &&
        std::any_of(passes.begin(),passes.end(),[](const d3scene::ViewPass& pass) {
            return pass.kind == d3scene::ViewPassKind::UnlitWorld;
        });
    const bool general_layer = particle_shader && (!specialize_volumes ||
        (AutomatedCaptureFrameIndex() >= 0 && FindArg("-scene-general-opaque-reference")));
    const bool specialize_diffuse = std::any_of(passes.begin(),passes.end(),[](const d3scene::ViewPass& pass) {
        return !pass.specular;
    });
    const bool primary_diffuse = specialize_diffuse && std::none_of(passes.begin(),passes.end(),[](const d3scene::ViewPass& pass) {
        return pass.specular && pass.begin != pass.end && pass.kind != d3scene::ViewPassKind::DepthSurface &&
            pass.kind != d3scene::ViewPassKind::UnlitWorld && pass.kind != d3scene::ViewPassKind::SoftVolumes;
    });
    // Chosen by the setting, not by whether an emitter is shadowed this frame:
    // a program must not change because a flare burned out.
    // A mirror shows the world by its baked light, with emitters unshadowed
    // and the level's lamps left to that baked light, unless it is asked to
    // show all that the main view does: the whole of that work a second time.
    const bool plain_mirror = view.kind == d3scene::ViewKind::Mirror && !OpenGL_preferred_state.mirror_lighting;
    const int shadows = !plain_mirror && SceneShadowsRequested() && scene_shadow_texture && view.dynamic_lighting && !view.collection &&
        presentation.data().has_shadow_focus && presentation.data().lighting_quality == d3scene::LightingQuality::Pixel ?
        SceneBounceRequested() ? 2 : 1 : 0;
    // The ship's own cockpit is no part of the world, and takes the light
    // that reaches it from where that has been worked out for the frame.
    bool cockpit = view.cockpit && presentation.data().cockpit.present && SceneShadowsRequested() && scene_shadow_texture &&
        presentation.data().has_shadow_focus && presentation.data().lighting_quality == d3scene::LightingQuality::Pixel;
    if (cockpit) {
        { SceneGpuTimer timed(*this,"shadow maps"); DrawSceneShadows(presentation); }
        if (OpenGL_preferred_state.lamp_lighting && SceneMoverShadowsRequested()) { SceneGpuTimer timed(*this,"moving shadows"); UpdateSceneMoverShadows(presentation); }
        SceneGpuTimer timed(*this,"cockpit light");
        UpdateSceneCockpit(presentation);
        check_scene_error("cockpit light");
        cockpit = scene_cockpit_ready;
    }
    // The level's lamps light only where they are shadowed: unshadowed, a
    // lamp lights through its room's walls, so a view without shadows keeps
    // to the baked light. Where they light, what is indoors gives up its
    // baked light, and what is outdoors keeps it and takes none of theirs.
    const bool lamps_shown = shadows != 0 && OpenGL_preferred_state.lamp_lighting;
    const float baked_off = !OpenGL_preferred_state.baked_lighting && !plain_mirror ? 1.f : lamps_shown ? 2.f : 0.f;
    const float light_response = !lamps_shown || !OpenGL_preferred_state.lamp_response ? 0.f :
        OpenGL_preferred_state.baked_lighting ? -float(scene_lamps_from+1) : float(scene_lamps_from+1);
    // Only what goes into the world's own picture can be left past white: it is
    // brought into range when that picture is whole. A mirror's is by itself.
    const bool in_world = target.role == SceneOutputRole::MainWorld || (target.role == SceneOutputRole::SceneLayer && !cockpit_scene_frame_active);
    static const bool inspected = FindArg("-scene-shading-debug") || FindArg("-scene-shadow-debug") || FindArg("-scene-bounce-debug") || FindArg("-scene-fog-debug");
    if (target.role == SceneOutputRole::MainWorld) scene_picture_open = ScenePictureDeep() && !inspected;
    const float scene_range = !ScenePictureDeep() || !(in_world || target.role == SceneOutputRole::SceneLayer) ? 0.f : in_world && scene_picture_open ? 2.f : 1.f;
    const float lamps_off = !lamps_shown ? float(scene_lamps_from+1) : OpenGL_preferred_state.baked_lighting ? -float(scene_lamps_from+1) : 0.f;
    auto& view_program = SceneRasterProgram(fog_mode,uniform_lights,false,general_layer,primary_diffuse,shadows,cockpit);
    auto& volume_program = specialize_volumes ? SceneRasterProgram(fog_mode,uniform_lights,true,true) : view_program;
    auto& unlit_program = specialize_unlit ? SceneRasterProgram(fog_mode,uniform_lights,true,false) : view_program;
    auto& diffuse_program = specialize_diffuse && !primary_diffuse ?
        SceneRasterProgram(fog_mode,uniform_lights,false,general_layer,true,shadows,cockpit) : view_program;
    if (shadows) {
        SceneGpuTimer timed(*this,"shadow maps");
        DrawSceneShadows(presentation);
        check_scene_error("shadow maps");
    }
    // Where the lamps light, their light on the mine's own surfaces is read
    // from where it is kept, once it has been worked out.
    static const bool lamps_whole = FindArg("-capture-frame") && FindArg("-scene-lamps-unshared-reference");
    const float lamps_shared = target.role == SceneOutputRole::MainWorld && SupersamplingFactor() >= 2 && !lamps_whole ? 1.f : 0.f;
    float lamps_kept = 0, lamp_bounced = 0;
    if (lamps_shown && SceneLampCacheRequested()) {
        { SceneGpuTimer timed(*this,"kept lamp light"); UpdateSceneLampCache(presentation); }
        check_scene_error("kept lamp light");
        if (scene_lamp_cache_ready) { BindSceneLampCache(); lamps_kept = float(scene_lamps_from+1); }
        if (lamps_kept > 0) {
            SceneGpuTimer timed(*this,"bounced light");
            UpdateSceneLampBounce(presentation);
            check_scene_error("bounced light");
            if (scene_lamp_bounce.ready) { BindSceneLampBounce(); lamp_bounced = 1; }
        }
    }
    if (lighting_rehearses && owns_world_products) { SceneGpuTimer timed(*this,"lamp light to come"); RehearseLighting(presentation); check_scene_error("lamp light to come"); }
    // What moves is then left out of the lamps' own maps, and throws its shadows of their light by maps of its own.
    float mover_lamps = 0;
    if (lamps_shown && SceneMoverShadowsRequested()) {
        SceneGpuTimer timed(*this,"moving shadows");
        UpdateSceneMoverShadows(presentation);
        check_scene_error("moving shadows");
        if (scene_mover_ready) { BindSceneMoverShadows(); mover_lamps = float(scene_lamps_from+1); }
    }
    auto& scene_shader = view_program.shader;
    auto& scene_uniforms = view_program.uniforms;

    // The pass owns depth/blend/culling policy. No game draw-state capture and
    // no invocation of RenderMine/RenderTerrain/RenderObject occurs here.
    SetZBufferState(1);
    SetZBufferWriteMask(1);
    SetAlphaType(AT_ALWAYS);
    SetWrapType(WT_WRAP);
    SetFiltering(1);
    SetFogState(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LEQUAL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (writes_protection) post_protection_mask.UseSceneDrawBuffers(output.Handle(),false,false);
    const bool writes_motion = products.opaque_scene && SceneSurfaceTargetEnabled();
    bool depth_prepass = false;
    const auto bind_outputs = [&] {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,depth_prepass ? surface_records.surface_framebuffer : output.Handle());
        const bool record_output = writes_motion && (!products.surface_prepass || depth_prepass);
        const GLenum targets[5] = {static_cast<GLenum>(depth_prepass ? GL_NONE : GL_COLOR_ATTACHMENT0),
            static_cast<GLenum>(record_output ? GL_COLOR_ATTACHMENT1 : GL_NONE),
            static_cast<GLenum>(!depth_prepass && writes_protection && post_protection_mask.mask_texture ? GL_COLOR_ATTACHMENT2 : GL_NONE),
            GL_NONE,
            static_cast<GLenum>(record_output ? GL_COLOR_ATTACHMENT4 : GL_NONE)};
        glDrawBuffers(5,targets);
        glDisablei(GL_BLEND,1); glDisablei(GL_BLEND,4);
    };
    bind_outputs();
    output.MarkColorDirty();
    if (writes_target_depth) output.MarkDepthDirty();
    glViewport(raster.x,raster.y,raster.width,raster.height);
    if (output.Samples() >= 2) glEnable(GL_MULTISAMPLE); else glDisable(GL_MULTISAMPLE);
    if (view.clear_depth) {
        GLint previous_scissor[4]; glGetIntegerv(GL_SCISSOR_BOX,previous_scissor);
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        glEnable(GL_SCISSOR_TEST); glScissor(raster.x,raster.y,raster.width,raster.height);
        const GLfloat depth = 1; glClearBufferfv(GL_DEPTH,0,&depth);
        glScissor(previous_scissor[0],previous_scissor[1],previous_scissor[2],previous_scissor[3]);
        if (!scissor) glDisable(GL_SCISSOR_TEST);
    }
    if (writes_motion) {
        // This product belongs to the main scene, not StartFrame's legacy
        // canvas state. Clear background identity/velocity on every execution.
        if (products.surface_prepass) {
            opaque_scene.images.Update(framebuffer_logical_width,framebuffer_logical_height);
            surface_records.PrepareSurfaceTarget(opaque_scene.images.DepthTextureRaw());
        } else surface_records.ClearAttached(output.Handle());
        bind_outputs();
        surface_records.MarkDirty(); motion_vectors_dirty = true;
    }
    if (writes_protection) post_protection_mask.resolve_valid = false;
    if (clears_sky) {
        // Clear only this view's color attachment. Background geometry never
        // tests or writes world depth, including in auxiliary viewports.
        GLint viewport[4], previous_scissor[4]; GLfloat previous_color[4];
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        glGetIntegerv(GL_VIEWPORT,viewport);
        glGetIntegerv(GL_SCISSOR_BOX,previous_scissor);
        glGetFloatv(GL_COLOR_CLEAR_VALUE,previous_color);
        glEnable(GL_SCISSOR_TEST);
        glScissor(viewport[0],viewport[1],viewport[2],viewport[3]);
        const auto color = presentation.data().sky_color;
        const GLfloat clear_color[4] = {color.x,color.y,color.z,1};
        glClearBufferfv(GL_COLOR,0,clear_color);
        glClearColor(previous_color[0],previous_color[1],previous_color[2],previous_color[3]);
        glScissor(previous_scissor[0],previous_scissor[1],previous_scissor[2],previous_scissor[3]);
        if (!scissor) glDisable(GL_SCISSOR_TEST);
    }
    scene_shader.Use();
    const auto& camera = visibility.camera.transform;
    const auto clip = view.has_clip_plane ? view.clip_plane : d3scene::Plane{};
    const auto fog_clip = view.fog_path_origin == d3scene::FogPathOrigin::ClipPlane ? clip : d3scene::Plane{};
    const auto& projection = visibility.camera.projection;
    glUniform1i(scene_uniforms.surface_prepass,0);
    if (scene_uniforms.fragment_mapping >= 0) glUniform4f(scene_uniforms.fragment_mapping,1,1,0,0);
    if (scene_uniforms.volume_edge_only >= 0) glUniform1i(scene_uniforms.volume_edge_only,0);
    glUniform1i(scene_uniforms.scene_occlusion_enabled,0);
    if (specialize_diffuse && !primary_diffuse) {
        diffuse_program.shader.Use();
        glUniform1i(diffuse_program.uniforms.scene_occlusion_enabled,0);
        if (diffuse_program.uniforms.fragment_mapping >= 0) glUniform4f(diffuse_program.uniforms.fragment_mapping,1,1,0,0);
        if (diffuse_program.uniforms.volume_edge_only >= 0) glUniform1i(diffuse_program.uniforms.volume_edge_only,0);
        scene_shader.Use();
    }
    const auto fog_id = presentation.data().fog ? presentation.data().fog->id() : d3scene::AssetId{};
    // Boundary records belong to the immutable fog asset, not the last view.
    // Clear UI and auxiliary publications must not replace the world's data.
    // Per-view candidates, clip origin and optical fields remain independent.
    auto& fog_gpu = presentation.data().fog ? scene_fog_assets.get(presentation.data().fog) : scene_empty_fog;
    if (!fog_gpu.buffer) {
    PERF_MARKER_SCOPE("Scene.Upload.FogAsset");
    glGenBuffers(1,&fog_gpu.buffer); glGenTextures(1,&fog_gpu.texture);
    glBindBuffer(GL_TEXTURE_BUFFER,fog_gpu.buffer);
    std::vector<float> fog(fog_volumes.size()*12,0);
    for (size_t index = 0; index < fog_volumes.size(); ++index) {
        const auto& volume = fog_volumes[index];
        const auto& low = volume.bounds.minimum; const auto& high = volume.bounds.maximum;
        const float record[12] = {volume.color.x,volume.color.y,volume.color.z,volume.depth,
            low.x,low.y,low.z,0,high.x,high.y,high.z,float(fog.size()/4)};
        std::copy(record,record+12,fog.begin()+index*12);
        for (const auto& triangle : volume.boundary) {
            const auto& a=triangle.a; const auto& b=triangle.b; const auto& c=triangle.c;
            const d3scene::Vec3 ab{b.x-a.x,b.y-a.y,b.z-a.z},ac{c.x-a.x,c.y-a.y,c.z-a.z};
            const d3scene::Vec3 normal{ab.y*ac.z-ab.z*ac.y,ab.z*ac.x-ab.x*ac.z,ab.x*ac.y-ab.y*ac.x};
            // Plane coefficients are asset data, not per-ray arithmetic. Reuse
            // the padding in the existing three vertex records.
            fog.insert(fog.end(),{a.x,a.y,a.z,normal.x,b.x,b.y,b.z,normal.y,c.x,c.y,c.z,normal.z,
                triangle.inward.x,triangle.inward.y,triangle.inward.z,0});
        }
    }
    if (fog.empty()) fog.resize(4,0);
    glBufferData(GL_TEXTURE_BUFFER,fog.size()*sizeof(float),fog.data(),GL_STATIC_DRAW);
    glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_BUFFER,fog_gpu.texture);
    glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,fog_gpu.buffer);
    AutomatedCaptureLog("scene fog asset upload lifetime=%llu revision=%llu bytes=%u",
        static_cast<unsigned long long>(fog_id.lifetime),static_cast<unsigned long long>(fog_id.revision),
        unsigned(fog.size()*sizeof(float)));
    }
    // Normal execution never patches camera state into the geometry buffer.
    // Revisit containment only for this explicit boundary diagnostic.
    if (AutomatedCapturePending() && FindArg("-scene-fog-boundary-audit"))
    for (const auto index : scene_view_fog_volumes) {
        const int winding = d3scene::fogWinding(fog_volumes[index],camera.position);
        const float inside = winding > 0 ? 1.f : 0.f;
        {
            const auto& volume = fog_volumes[index];
            const bool room_member = std::find(volume.rooms.begin(),volume.rooms.end(),view.room) != volume.rooms.end();
            AutomatedCaptureLog("fog boundary volume=%u room=%d member=%d contains=%d depth=%.9g triangles=%u eye=%.9g,%.9g,%.9g",
                index,view.room,room_member,int(inside),volume.depth,unsigned(volume.boundary.size()),camera.position.x,camera.position.y,camera.position.z);
            for (auto number : volume.rooms) {
                const auto* found = presentation.roomIndices().find(number);
                if (!found) continue;
                const auto& geometry = presentation.data().rooms[found->second].asset->geometry();
                unsigned concave_planes = 0,nonplanar_faces = 0;
                for (const auto& face : geometry.polygons) {
                    if (!face.bounds_volume || face.corners.empty()) continue;
                    const auto a = geometry.vertices[face.corners[0].vertex]; const auto n = face.normal;
                    const auto side = [&](d3scene::Vec3 p) { return double(n.x)*(p.x-a.x)+double(n.y)*(p.y-a.y)+double(n.z)*(p.z-a.z); };
                    bool concave = false,nonplanar = false;
                    for (const auto& p : geometry.vertices) if (side(p) < -.01) { concave = true; break; }
                    for (const auto& c : face.corners) if (std::abs(side(geometry.vertices[c.vertex])) > .01) { nonplanar = true; break; }
                    concave_planes += concave; nonplanar_faces += nonplanar;
                }
                AutomatedCaptureLog("fog room=%d vertices=%u faces=%u concave_planes=%u nonplanar_faces=%u",
                    number,unsigned(geometry.vertices.size()),unsigned(geometry.polygons.size()),concave_planes,nonplanar_faces);
            }
            if (FindArg("-scene-fog-boundary-dump")) {
                AutomatedCaptureLog("fog camera right=%.9g,%.9g,%.9g up=%.9g,%.9g,%.9g forward=%.9g,%.9g,%.9g winding=%d",
                    camera.right.x,camera.right.y,camera.right.z,camera.up.x,camera.up.y,camera.up.z,
                    camera.forward.x,camera.forward.y,camera.forward.z,winding);
                for (const auto& t : volume.boundary)
                    AutomatedCaptureLog("fog triangle %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g",
                        t.a.x,t.a.y,t.a.z,t.b.x,t.b.y,t.b.z,t.c.x,t.c.y,t.c.z,t.inward.x,t.inward.y,t.inward.z);
            }
        }
    }
    if (AutomatedCapturePending() && FindArg("-scene-fog-boundary-dump")) {
        const auto* found = presentation.roomIndices().find(view.room);
        if (found) {
            const auto& room = presentation.data().rooms[found->second];
            const auto& geometry = room.asset->geometry();
            AutomatedCaptureLog("fog camera room=%d enabled=%d depth=%.9g flags=%u",room.number,int(room.fog_enabled),room.fog_depth,room.authored_flags);
            for (const auto& portal : room.portals) {
                const auto* other = presentation.roomIndices().find(portal.destination_room);
                if (!other || portal.polygon < 0 || size_t(portal.polygon) >= geometry.polygons.size()) continue;
                const auto& neighbor = presentation.data().rooms[other->second];
                const auto& face = geometry.polygons[portal.polygon];
                AutomatedCaptureLog("fog portal polygon=%d destination=%d enabled=%d depth=%.9g normal=%.9g,%.9g,%.9g",portal.polygon,neighbor.number,int(neighbor.fog_enabled),neighbor.fog_depth,face.normal.x,face.normal.y,face.normal.z);
                for (const auto& corner : face.corners) {
                    const auto p = geometry.vertices[corner.vertex];
                    AutomatedCaptureLog("fog portal vertex %.9g %.9g %.9g",p.x,p.y,p.z);
                }
            }
        }
    }
    glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_BUFFER,fog_gpu.texture);
    const auto& exterior_fog = presentation.data().exterior_fog;
    struct ViewRecord { std::array<float,64> values{}; std::array<uint32_t,4> deformer_keys{}; std::array<int32_t,4> options{}; } view_record;
    static_assert(sizeof(ViewRecord) == 18*16,"Scene view std140 layout mismatch");
    const auto put = [&](size_t row,d3scene::Vec3 v,float w = 0) {
        const float values[4] = {v.x,v.y,v.z,w}; std::copy_n(values,4,view_record.values.data()+row*4);
    };
    put(0,camera.position,projection.near_distance); put(1,camera.right,projection.orthographic_depth_scale);
    put(2,camera.up); put(3,camera.forward);
    put(4,clip.normal,clip.constant); put(5,fog_clip.normal,fog_clip.constant);
    put(6,{projection.x_scale,projection.y_scale,projection.x_offset},projection.y_offset);
    put(7,{2.f/view.viewport.width,2.f/view.viewport.height,float(output.Width())},float(output.Height()));
    std::copy_n(history.previous.view_projection.data(),16,view_record.values.data()+32);
    put(12,exterior_fog.color); put(13,{exterior_fog.start,exterior_fog.end,0});
    put(14,view.world_deformation.displacement); put(15,history.previous_deformation.displacement);
    view_record.deformer_keys = {{view.world_deformation.seed,history.previous_deformation.seed,0,0}};
    view_record.options = {{int32_t(presentation.data().lighting_quality == d3scene::LightingQuality::Pixel),
        int32_t(scene_view_fog.count),int32_t(scene_view_fog.offset),0}};
    if (!scene_view_buffer) glGenBuffers(1,&scene_view_buffer);
    glBindBuffer(GL_UNIFORM_BUFFER,scene_view_buffer);
    glBufferData(GL_UNIFORM_BUFFER,sizeof(view_record),&view_record,GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER,8,scene_view_buffer);
    // Experimental view-owned optical field. Resolution is deliberately
    // independent of SSAA/MSAA; all surface depths sample the same integral.
    float field_range = 0;
    bool display_ready=false;
    GLuint display_oracle=0;
    GLint saved_oracle_slot=0,saved_oracle_buffer=0;
    const bool want_display=DisplayFogRequested() && field_fog && view.collection==0 && products.occlusion && SupersamplingFactor()>1;
    GLuint field_queries[3]{}; // capture frame only; read after all view work
    if (field_fog) {
        PERF_MARKER_SCOPE("Scene.FogField");
        if (AutomatedCapturePending() && FindArg("-scene-fog-shape-audit")) {
            for (auto index : scene_view_fog_volumes) {
                const auto& volume = fog_volumes[index];
                AutomatedCaptureLog("fog shape volume=%u rooms=%u triangles=%u",index,unsigned(volume.rooms.size()),unsigned(volume.boundary.size()));
                for (auto number : volume.rooms) {
                    const auto* found = presentation.roomIndices().find(number);
                    if (!found) continue;
                    const auto& geometry = presentation.data().rooms[found->second].asset->geometry();
                    double outside = 0, nonplanar = 0;
                    for (const auto& polygon : geometry.polygons) {
                        if (polygon.corners.empty()) continue;
                        const auto& n = polygon.normal;
                        const auto& a = geometry.vertices[polygon.corners[0].vertex];
                        const double length = std::sqrt(double(n.x)*n.x+double(n.y)*n.y+double(n.z)*n.z);
                        if (!(length > 0)) { outside = 1.e30; continue; }
                        const auto side = [&](const d3scene::Vec3& p) {
                            return ((double(p.x)-a.x)*n.x+(double(p.y)-a.y)*n.y+(double(p.z)-a.z)*n.z)/length;
                        };
                        for (const auto& p : geometry.vertices) outside = (std::max)(outside,-side(p));
                        for (const auto& corner : polygon.corners) nonplanar = (std::max)(nonplanar,std::abs(side(geometry.vertices[corner.vertex])));
                    }
                    AutomatedCaptureLog("fog shape room=%d vertices=%u faces=%u outside=%.9g nonplanar=%.9g",number,
                        unsigned(geometry.vertices.size()),unsigned(geometry.polygons.size()),outside,nonplanar);
                }
            }
        }
        field_range = 1;
        // A shared color factors out of the optical integral: store the shape
        // of the scalar depth curve instead of separate color components.
        double density_bound = 0;
        for (auto index : scene_view_fog_volumes) {
            const auto& volume = fog_volumes[index];
            const auto& bounds = volume.bounds;
            const auto& n = camera.forward;
            const d3scene::Vec3 p{n.x >= 0 ? bounds.maximum.x : bounds.minimum.x,
                n.y >= 0 ? bounds.maximum.y : bounds.minimum.y,n.z >= 0 ? bounds.maximum.z : bounds.minimum.z};
            field_range = (std::max)(field_range,(p.x-camera.position.x)*n.x+(p.y-camera.position.y)*n.y+(p.z-camera.position.z)*n.z+1.f);
            density_bound += (std::max)({1.0,std::abs(double(volume.color.x)),std::abs(double(volume.color.y)),
                std::abs(double(volume.color.z))})/volume.depth;
        }
        // Every per-volume occupied prefix is bounded by the field's forward
        // range. Include repeated half-store rounding and a factor-two margin;
        // dense/long-range content keeps full precision rather than overflowing.
        const double storage_bound = density_bound*field_range;
        const bool half_field = !FindArg("-scene-fog-full-precision") &&
            d3scene::fogFieldFitsHalf(storage_bound,scene_view_fog_volumes.size());
        const int slices=FogDepthSlices(scalar_field);
        const GLenum field_format = half_field ? GL_RGBA16F : GL_RGBA32F;
        const bool compact_events = !ray_field && !(AutomatedCaptureFrameIndex() >= 0 && FindArg("-scene-fog-full-bins-reference"));
        const auto kernel=ray_field ? FogKernel::Intervals : compact_events ? FogKernel::CompactBins : FogKernel::FullBins;
        auto& program = FogProgram(scalar_field,half_field,kernel);
        auto& repair_program = (ray_field || compact_events) ? FogProgram(scalar_field,half_field,FogKernel::Repair) : program;
        auto& scene_fog_field_shader = program.shader;
        auto& scene_fog_field_range = program.range;
        const int field_rows = SceneFogGroupRows();
        const int width_arg = FindArg("-scene-fog-field-width");
        const char* width_text = width_arg ? GetArg(width_arg+1) : nullptr;
        if (width_arg && !width_text) Error("Fog field width requires a value");
        const int width = d3scene::fogFieldWidth(width_text);
        const int height = (std::max)(1,(std::min)(320,int(std::ceil(double(width)*view.viewport.height/view.viewport.width))));
        const auto allocate = [&](GLuint& texture,int depth,GLint format = GL_RGBA32F) {
            if (!texture) glGenTextures(1,&texture);
            glBindTexture(GL_TEXTURE_3D,texture);
            glTexImage3D(GL_TEXTURE_3D,0,format,width,height,depth,0,GL_RGBA,GL_FLOAT,nullptr);
            glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
            glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
            glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_R,GL_CLAMP_TO_EDGE);
        };
        glActiveTexture(GL_TEXTURE12);
        if (width != scene_fog_field_width || height != scene_fog_field_height || field_format != scene_fog_field_format || slices!=scene_fog_field_slices) {
            allocate(scene_fog_field_texture,slices+1,field_format);
            scene_fog_field_slices=slices;
            scene_fog_field_width = width; scene_fog_field_height = height;
            scene_fog_field_format = field_format;
        }
        // Wait for the preceding view's sampler reads before reusing scratch.
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT|GL_SHADER_STORAGE_BARRIER_BIT);
        scene_fog_field_shader.Use();
        glUniform1f(scene_fog_field_range,field_range);
        glUniform1i(program.overflow_offset,int(scene_fog_tile_words));
        if(ray_field) {
            // A one-layer array keeps this binding independent of the 2D
            // compositor scratch on the same unit. The projection and
            // interval samplers never coexist in a linked program.
            glActiveTexture(GL_TEXTURE14);
            if(!scene_fog_intervals) glGenTextures(1,&scene_fog_intervals);
            glBindTexture(GL_TEXTURE_2D_ARRAY,scene_fog_intervals);
            if(width!=scene_interval_width || height!=scene_interval_height) {
                glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA32F,width,height,1,0,GL_RGBA,GL_FLOAT,nullptr);
                glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
                scene_interval_width=width; scene_interval_height=height;
            }
            glBindImageTexture(0,scene_fog_intervals,0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA32F);
        } else glBindImageTexture(0,scene_fog_field_texture,0,GL_TRUE,0,GL_READ_WRITE,field_format);
        if (AutomatedCapturePending()) {
            glGenQueries(3,field_queries);
            glQueryCounter(field_queries[0],GL_TIMESTAMP);
        }
        PrepareFogTileProgram();
        if (!scene_fog_tile_buffer) glGenBuffers(1,&scene_fog_tile_buffer);
        GLint previous_tile_binding=0,previous_storage_binding=0;
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING,0,&previous_tile_binding);
        glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING,&previous_storage_binding);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER,scene_fog_tile_buffer);
        const size_t tile_bytes=(size_t(scene_fog_tile_words)+(compact_events || ray_field ? size_t(width)*height : 0))*sizeof(uint32_t);
        if (!scene_fog_tile_capacity || tile_bytes>scene_fog_tile_capacity) {
            scene_fog_tile_capacity=(std::max)(size_t(4096),(tile_bytes+4095)&~size_t(4095));
            glBufferData(GL_SHADER_STORAGE_BUFFER,scene_fog_tile_capacity,nullptr,GL_STREAM_DRAW);
        }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,0,scene_fog_tile_buffer);
        if (scene_fog_tile_max_stride) {
            scene_fog_tile_program.Use();
            glDispatchCompute((d3scene::FogFieldTileSide*d3scene::FogFieldTileSide+63)/64,scene_fog_tile_max_stride,scene_view_fog.count);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }
        scene_fog_field_shader.Use();
        if (field_queries[0]) glQueryCounter(field_queries[1],GL_TIMESTAMP);
        glDispatchCompute((width+SceneFogFieldColumns-1)/SceneFogFieldColumns,(height+field_rows-1)/field_rows,1);
        if (compact_events || ray_field) {
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
            if(ray_field) glBindImageTexture(0,scene_fog_field_texture,0,GL_TRUE,0,GL_READ_WRITE,field_format);
            repair_program.shader.Use();
            glUniform1f(repair_program.range,field_range);
            glUniform1i(repair_program.overflow_offset,int(scene_fog_tile_words));
            glDispatchCompute((width+SceneFogFieldColumns-1)/SceneFogFieldColumns,(height+field_rows-1)/field_rows,1);
        }
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
        if (field_queries[0]) glQueryCounter(field_queries[2],GL_TIMESTAMP);
        // Diagnostic only: ordinary frames never read overflow flags back.
        if (compact_events && AutomatedCapturePending()) {
            std::vector<uint32_t> overflow(size_t(width)*height);
            glGetBufferSubData(GL_SHADER_STORAGE_BUFFER,GLintptr(size_t(scene_fog_tile_words)*sizeof(uint32_t)),
                GLsizeiptr(overflow.size()*sizeof(uint32_t)),overflow.data());
            AutomatedCaptureLog("scene fog compact overflow=%u columns=%u",unsigned(std::count(overflow.begin(),overflow.end(),1u)),unsigned(overflow.size()));
        }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,0,GLuint(previous_tile_binding));
        glBindBuffer(GL_SHADER_STORAGE_BUFFER,GLuint(previous_storage_binding));
        glBindImageTexture(0,0,0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA32F);
        glActiveTexture(GL_TEXTURE12); glBindTexture(GL_TEXTURE_3D,scene_fog_field_texture);
        if(ray_field && AutomatedCapturePending() && FindArg("-scene-fog-field-audit")) {
            glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
            std::vector<float> records(size_t(width)*height*4);
            glActiveTexture(GL_TEXTURE14);
            glGetTexImage(GL_TEXTURE_2D_ARRAY,0,GL_RGBA,GL_FLOAT,records.data());
            glActiveTexture(GL_TEXTURE12);
            unsigned invalid=0,two=0;
            for(size_t n=0;n<size_t(width)*height*4;n+=4) {
                invalid+=records[n]<0; two+=records[n+3]!=0;
            }
            AutomatedCaptureLog("fog ray columns invalid=%u two=%u total=%d",invalid,two,width*height);
            AuditSceneFogField(view,visibility.camera,fog_volumes,scene_view_fog_volumes,width,height,field_range,true,field_color,records.data());
        }
        if (!ray_field && AutomatedCapturePending() && FindArg("-scene-fog-field-audit"))
            AuditSceneFogField(view,visibility.camera,fog_volumes,scene_view_fog_volumes,width,height,field_range,scalar_field,field_color);
        if (AutomatedCapturePending()) AutomatedCaptureLog("scene fog field %dx%dx%d range=%.6g storage=%d channels=%d bound=%.9g",
            width,height,slices,field_range,half_field ? 16 : 32,4,storage_bound);
    }
    scene_shader.Use();
    const auto set_ray_density=[&](GLint location) {
        if(ray_field) glUniform2f(location,1.f/fog_volumes[scene_view_fog_volumes.front()].depth,
            1.f/fog_volumes[scene_view_fog_volumes.back()].depth);
    };
    set_ray_density(scene_uniforms.fog_ray_density);
    glUniform1f(scene_uniforms.fog_field_range,field_range);
    glUniform4f(scene_uniforms.fog_field_color,field_color.x,field_color.y,field_color.z,scalar_field ? 1.f : 0.f);
    glUniform1i(scene_uniforms.fog_debug,FindArg("-scene-fog-debug") != 0);
    glUniform1f(scene_uniforms.dynamic_light_only,baked_off);
    glUniform1f(scene_uniforms.scene_lamps_off,lamps_off);
    if (scene_uniforms.scene_light_response >= 0) glUniform1f(scene_uniforms.scene_light_response,light_response);
    if (scene_uniforms.scene_range >= 0) glUniform1f(scene_uniforms.scene_range,scene_range);
    glUniform1f(scene_uniforms.scene_lamps_kept,lamps_kept);
    glUniform1f(scene_uniforms.scene_lamp_bounced,lamp_bounced);
    glUniform1f(scene_uniforms.scene_lamps_shared,lamps_shared);
    glUniform1f(scene_uniforms.scene_mover_lamps,mover_lamps);
    glUniform4fv(scene_uniforms.scene_mover_grid,1,scene_mover_grid);
    glUniform1f(scene_uniforms.scene_shadow_softness,SceneShadowSoftness());
    glUniform1f(scene_uniforms.scene_light_facing,SceneLightFacing());
    glUniform1f(scene_uniforms.scene_light_faceted,OpenGL_preferred_state.light_smoothing ? 0.f : 1.f);
    if (cockpit) SendSceneCockpit(scene_uniforms,presentation);
    for (auto* program : {specialize_volumes ? &volume_program : nullptr,specialize_unlit ? &unlit_program : nullptr,
        specialize_diffuse && !primary_diffuse ? &diffuse_program : nullptr}) {
        if (!program) continue;
        program->shader.Use();
        set_ray_density(program->uniforms.fog_ray_density);
        glUniform1f(program->uniforms.fog_field_range,field_range);
        glUniform4f(program->uniforms.fog_field_color,field_color.x,field_color.y,field_color.z,scalar_field ? 1.f : 0.f);
        glUniform1i(program->uniforms.fog_debug,FindArg("-scene-fog-debug") != 0);
        glUniform1f(program->uniforms.dynamic_light_only,baked_off);
        glUniform1f(program->uniforms.scene_lamps_off,lamps_off);
        if (program->uniforms.scene_light_response >= 0) glUniform1f(program->uniforms.scene_light_response,light_response);
        if (program->uniforms.scene_range >= 0) glUniform1f(program->uniforms.scene_range,scene_range);
        glUniform1f(program->uniforms.scene_lamps_kept,lamps_kept);
        glUniform1f(program->uniforms.scene_lamp_bounced,lamp_bounced);
        glUniform1f(program->uniforms.scene_lamps_shared,lamps_shared);
        glUniform1f(program->uniforms.scene_mover_lamps,mover_lamps);
        glUniform4fv(program->uniforms.scene_mover_grid,1,scene_mover_grid);
        glUniform1f(program->uniforms.scene_shadow_softness,SceneShadowSoftness());
        glUniform1f(program->uniforms.scene_light_facing,SceneLightFacing());
        glUniform1f(program->uniforms.scene_light_faceted,OpenGL_preferred_state.light_smoothing ? 0.f : 1.f);
        if (cockpit && program == &diffuse_program) SendSceneCockpit(program->uniforms,presentation);
    }
    scene_shader.Use();
    const auto exteriorRoom = [&](int room) {
        if (room < 0) return true;
        const auto* found = presentation.roomIndices().find(room);
        return !found || presentation.data().rooms[found->second].exterior;
    };
    // The contrast proof uses optical depth as the strongest color channel.
    // Signed, HDR and mixed-color media retain full vector field evaluation.
    const bool project_receivers=want_display && scalar_field &&
        field_color.x>=0 && field_color.x<=1 && field_color.y>=0 && field_color.y<=1 && field_color.z>=0 && field_color.z<=1;

    check_scene_error("pass setup");

    // Build compact GPU draw records once, then submit by buffer offset. The
    // program no longer receives dozens of individually named uniforms per face.
    auto& packets = scene_draw_packets; packets.resize(visibility.surfaces.size());
    if (!scene_draw_record_bytes) {
        GLint alignment = 16;
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT,&alignment);
        scene_draw_record_bytes = ((SceneDrawRecordWords*sizeof(float)+size_t(alignment)-1)/size_t(alignment))*size_t(alignment);
    }
    const size_t record_bytes = scene_draw_record_bytes;
    auto& records = scene_draw_records; records.assign(visibility.surfaces.size()*(record_bytes/sizeof(float)),0);
    {
    PERF_MARKER_SCOPE("Scene.DrawRecords");
    for (size_t item_index = 0; item_index < visibility.surfaces.size(); ++item_index) {
        const auto& item = visibility.surfaces[item_index];
        const d3scene::SurfaceBinding* binding;
        const d3scene::ResolvedModel* resolved_model = nullptr;
        const d3scene::PreparedModelPart* resolved_part = nullptr;
        SceneMeshGpu* mesh;
        ElementRange prepared_positions(0,0);
        if (item.mesh) {
            const auto& instance = presentation.data().meshes[item.mesh_index];
            const auto id = instance.asset->id();
            mesh = &scene_meshes.get(instance.asset); UploadSceneMesh(*mesh,id,instance.asset->geometry());
            binding = &instance.surface;
            prepared_positions = scene_mesh_position_ranges[item.mesh_index];
        } else if (item.terrain) {
            const auto& terrain = presentation.data().terrain;
            if (scene_terrain.size() <= item.terrain_patch) scene_terrain.resize(item.terrain_patch+1);
            auto& batches = scene_terrain[item.terrain_patch];
            if (batches.size() <= item.terrain_batch) batches.resize(item.terrain_batch+1);
            mesh = &batches[item.terrain_batch];
            UploadTerrainBatch(*mesh,terrain.asset->id(),terrain.asset->patches()[item.terrain_patch].batches[item.terrain_batch]);
            binding = &terrain.surface(item.terrain_patch,item.terrain_batch);
        } else if (item.model) {
            const auto& object = presentation.data().model_instances[item.model_instance_index];
            const auto& model = presentation.resolvedModel(item.model_instance_index,item.model_variant);
            resolved_model = &model; resolved_part = &model.parts[item.part_index];
            const auto id = model.asset->id();
            if (scene_models.size() <= id.slot) scene_models.resize(static_cast<size_t>(id.slot)+1);
            auto& parts = scene_models[id.slot];
            if (parts.size() <= item.part_index) parts.resize(static_cast<size_t>(item.part_index)+1);
            mesh = &parts[item.part_index];
            const auto& asset_part = model.asset->geometry().parts[item.part_index];
            UploadSceneMesh(*mesh,id,asset_part.geometry,&asset_part);
            binding = &model.parts[item.part_index].surface(model.asset->geometry().parts[item.part_index],item.polygon_index);
            prepared_positions = scene_part_ranges[model.parts[item.part_index].compiled_index].positions;
        } else {
            const auto& room = presentation.data().rooms[item.room_index];
            if (scene_rooms.size() <= static_cast<size_t>(room.number)) scene_rooms.resize(room.number+1);
            mesh = &scene_rooms[room.number];
            UploadSceneMesh(*mesh,room.asset->id(),room.asset->geometry());
            binding = &room.surfaces[item.polygon_index];
        }
        const auto& surface = *binding;

        const auto& gpu = *mesh;
        auto instance_modulation = resolved_model ? resolved_model->modulation : d3scene::SurfaceModulation{};
        instance_modulation.alpha *= item.view_alpha/255.f;
        const auto modulation = d3scene::modulatedSurface(surface,instance_modulation);
        const auto policy = d3scene::modulatedMaterialPolicy(surface,instance_modulation.alpha);
        const bool planar_image = policy.planar_slot && view.reflections == d3scene::ReflectionPolicy::Images;
        auto* record = records.data()+item_index*(record_bytes/sizeof(float));
        record[79] = policy.planar_slot ? policy.planar_glow ? 2.f : 1.f : 0.f;
        record[80] = float(planar_image);
        uint32_t surface_index = binding->compiled_index;
        if (item.terrain) surface_index = presentation.data().terrain.patches[item.terrain_patch].surface_base+item.terrain_batch;
        if (item.model) {
            const auto& model = *resolved_model;
            const auto& part = *resolved_part;
            surface_index = part.surface_base+(part.material_palette ?
                model.asset->geometry().parts[item.part_index].surface_for_polygon[item.polygon_index] : item.polygon_index);
        } else if (!item.mesh && !item.terrain) surface_index = presentation.data().rooms[item.room_index].surface_base+item.polygon_index;
        const auto& ranges = scene_surface_ranges[surface_index];
        const auto reflections = ranges.reflections;
        record[77] = float(reflections.offset);
        record[78] = float(surface.specular_image ? reflections.count : 0);
        record[52] = float(surface.specular_image ? surface.specular_strength : 0); record[53] = float(surface.specular_exponent); record[54] = float(surface.specular_lightmap_mix); record[55] = float(surface.specular_alpha_strength);
        record[64] = float(surface.static_specular_strength);
        auto influences = ranges.lights;
        if (item.model) {
            const auto& part = *resolved_part;
            if (part.light_influences_prepared) {
                influences = ElementRange();
                const uint32_t table = view.dynamic_lighting && !surface.unlit ? scene_part_ranges[part.compiled_index].light_table : 0;
                std::memcpy(record+94,&table,sizeof(table));
            }
        }
        record[62] = float(influences.offset);
        record[63] = float(view.dynamic_lighting && !surface.unlit ? influences.count : 0);
        // Short draw-uniform lists travel with their draw record. Larger and
        // per-polygon lists retain full indirection; no emitter is truncated.
        if(inline_lights && influences.count<=4 && view.dynamic_lighting && !surface.unlit) {
            for(uint32_t i=0;i<influences.count;++i) {
                const int32_t light=scene_influence_records.at(influences.offset+i);
                std::memcpy(record+96+i,&light,sizeof(light));
            }
        }
        record[68] = float(surface.unlit);
        record[66] = float(static_cast<unsigned>(surface.occlusion_class));
        record[67] = float(view.soft_particles && policy.layer == d3scene::RenderLayer::World ? surface.soft_depth_range : 0);
        record[69] = float(policy.medium_transport);
        record[70] = policy.blend == d3scene::BlendMode::PremultipliedAlpha ? 2.f : float(policy.blend == d3scene::BlendMode::Additive);
        record[71] = float(policy.blend == d3scene::BlendMode::Multiply);
        const bool exterior = item.terrain || (item.model ? exteriorRoom(presentation.data().model_instances[item.model_instance_index].room) :
            (item.mesh ? exteriorRoom(presentation.data().meshes[item.mesh_index].room) : presentation.data().rooms[item.room_index].exterior));
        record[72] = float(view.collection == 0 && exterior && exterior_fog.enabled);
        // Room/model/terrain positions project directly to the raster. A
        // transient mesh may expand its vertices in screen space (e.g. trails).
        // Leave those receivers, exterior fog and every blend on their own ray.
        if(project_receivers && policy.medium_transport && policy.blend==d3scene::BlendMode::Solid && !record[72] && !item.mesh)
            record[69]=2.f;
        const auto& world = visibility.world(item);
        if (item.mesh && presentation.data().meshes[item.mesh_index].raster_stroke_width > 0) {
            const auto side = d3scene::rasterStrokeSide(visibility.camera,world,view.viewport);
            record[81] = side.x; record[82] = side.y;
            record[83] = presentation.data().meshes[item.mesh_index].raster_stroke_width;
        }
        { const auto value = world.position; record[0] = value.x; record[1] = value.y; record[2] = value.z; } { const auto value = world.right; record[4] = value.x; record[5] = value.y; record[6] = value.z; }
        { const auto value = world.up; record[8] = value.x; record[9] = value.y; record[10] = value.z; } { const auto value = world.forward; record[12] = value.x; record[13] = value.y; record[14] = value.z; }
        d3scene::SurfaceMotion motion;
        motion.previous = world;
        if (resolved_part) {
            const auto& prepared = scene_part_ranges[resolved_part->compiled_index];
            motion.previous = prepared.previous_world; motion.identity = prepared.motion_identity;
            motion.valid = history.previous_valid && prepared.motion_valid;
        }
        if (item.mesh) {
            const auto& instance = presentation.data().meshes[item.mesh_index];
            const auto& trail = instance.raster_trail;
            if (d3scene::rasterTrailActive(instance,view,history.previous_valid,presentation.data().paused)) {
                auto previous_camera = visibility.camera; previous_camera.transform = history.previous_camera;
                motion.previous = d3scene::resolveMeshTransform(instance,previous_camera,nullptr,&instance.previous_world);
                record[88] = trail.minimum_delta; record[89] = trail.length;
                record[90] = trail.minimum_alpha; record[91] = trail.alpha_falloff;
                record[86] = trail.reference_length;
            }
            if (trail.length > 0 && AutomatedCapturePending()) AutomatedCaptureLog("scene raster trail kind=%u mesh_history=%d camera_history=%d active=%d marker_vertices=%u",
                unsigned(view.kind),instance.has_previous_world,history.previous_valid,record[89] > 0,unsigned(instance.asset->geometry().vertices.size()));
        }
        { const auto value = motion.previous.position; record[16] = value.x; record[17] = value.y; record[18] = value.z; } { const auto value = motion.previous.right; record[20] = value.x; record[21] = value.y; record[22] = value.z; }
        { const auto value = motion.previous.up; record[24] = value.x; record[25] = value.y; record[26] = value.z; } { const auto value = motion.previous.forward; record[28] = value.x; record[29] = value.y; record[30] = value.z; }
        const auto deformation = d3scene::deformationForGeometry(presentation.data(),item,surface.layer);
        if (!resolved_part && history.previous_valid && d3scene::hasDeformationMotion(view.world_deformation,history.previous_deformation,deformation.response))
            motion.valid = true;
        { const uint32_t value = uint32_t(motion.identity); std::memcpy(record+92,&value,sizeof(value)); }
        { const uint32_t value = uint32_t(motion.valid); std::memcpy(record+93,&value,sizeof(value)); }
        record[84] = deformation.response.vertices; record[85] = deformation.response.translation;
        std::memcpy(record+95,&deformation.identity,sizeof(deformation.identity));
        { const auto value = surface.base_color; record[40] = value.x; record[41] = value.y; record[42] = value.z; }
        { const auto value = modulation.color; record[44] = value.x; record[45] = value.y; record[46] = value.z; }
        { const auto value = modulation.ambient; record[32] = value.x; record[33] = value.y; record[34] = value.z; } { const auto value = surface.ambient_direction; record[36] = value.x; record[37] = value.y; record[38] = value.z; }
        record[47] = float(surface.directional_ambient);
        record[65] = float(!item.model && !item.mesh && !item.terrain &&
            presentation.data().rooms[item.room_index].uses_room_illumination ? presentation.data().rooms[item.room_index].light_scalar : surface.lighting_modulation);
        record[73] = float(surface.color_image != 0 || surface.view_image_slot != 0);
        record[74] = float(surface.baked_image != 0);
        record[75] = float(policy.texture_alpha != d3scene::TextureAlpha::Ignore);
        record[76] = float(policy.alpha_cutoff);
        // Shadow reception: the mine and terrain are sealed surfaces, a body's
        // polygons have a plane to compare from, camera-facing sprites do not.
        // What is outdoors adds a half.
        if (shadows) record[87] = (item.mesh ? 2.f : item.model ? 3.f : 1.f)+(exterior ? .5f : 0.f);
        // A room's faces find their patches of the kept lamp light by where the room's start in the table of them.
        if (lamps_kept > 0 && !item.model && !item.mesh && !item.terrain && !exterior)
            record[86] = float(SceneLampCacheTable(presentation.data().rooms[item.room_index].number));
        // And what moves, or stands about, finds its share of the bounced light.
        if (lamp_bounced > 0 && item.model && !exterior && !(record[89] > 0)) record[86] = SceneLampBounceBody(item.model_instance_index);
        record[60] = float(surface.lightmap_u_scale); record[61] = float(surface.lightmap_v_scale);
        const float time = float(presentation.data().simulation_time);
        record[58] = surface.u_offset+(surface.scroll_period.x ? std::fmod(time/surface.scroll_period.x,1.f) : 0.f);
        record[59] = surface.v_offset+(surface.scroll_period.y ? std::fmod(time/surface.scroll_period.y,1.f) : 0.f);
        record[56] = float(surface.texture_scale.x); record[57] = float(surface.texture_scale.y);
        { const auto value = surface.raster_stripe; record[48] = value.x; record[49] = value.y; record[50] = value.z; }
        record[51] = modulation.alpha;
        record[3] = float(surface.effect_depth_offset);
        auto range = item.terrain || item.mesh ? ElementRange(0,gpu.vertices.count) : gpu.polygons[item.polygon_index];
        ElementRange material_indices;
        if (item.model_material_group) {
            const auto group = resolved_model->asset->geometry().parts[item.part_index].surface_for_polygon[item.polygon_index];
            material_indices = gpu.material_groups[group];
        }
        range.offset += gpu.vertices.offset;
        const auto uv_range = ranges.uv;
        const auto texture_uv_range = ranges.texture_uv;
        const auto normals = ranges.normals;
        const auto field = ranges.field;
        record[39] = float(field.count != 0);
        record[43] = float(static_cast<int>(field.offset)-static_cast<int>(range.offset)*9);
        record[31] = float(normals.count != 0);
        record[35] = float(static_cast<int>(normals.offset)-static_cast<int>(range.offset));
        record[15] = float(uv_range.count != 0);
        record[19] = float(static_cast<int>(uv_range.offset)-static_cast<int>(range.offset));
        record[23] = float(texture_uv_range.count != 0);
        record[27] = float(static_cast<int>(texture_uv_range.offset)-static_cast<int>(range.offset));
        record[7] = float(prepared_positions.count != 0);
        record[11] = float(int64_t(prepared_positions.offset)-gpu.vertices.offset);
        // Disabled streams have no address. Canonical records let adjacent
        // draws share a UBO without introducing fragment-side draw indirection.
        for (const auto pair : {std::pair<int,int>{15,19},{23,27},{31,35},{39,43},{7,11},{63,62},{78,77}})
            if (!record[pair.first]) record[pair.second] = 0;

        packets[item_index] = {binding,gpu.vao,range,policy,
            item.model_material_group ? gpu.material_indices : 0,material_indices,GLint(gpu.vertices.offset),
            detailed_statistics ? d3scene::attributeDraw(presentation.data(),view,item) : d3scene::DrawAttribution::Other};
    }
    if (!scene_draw_buffer) glGenBuffers(1,&scene_draw_buffer);
    glBindBuffer(GL_UNIFORM_BUFFER,scene_draw_buffer);
    glBufferData(GL_UNIFORM_BUFFER,records.size()*sizeof(float),records.empty() ? nullptr : records.data(),GL_STREAM_DRAW);
    }

    PERF_MARKER_SCOPE("Scene.Submission");
    // Image inputs belong to this view, not the previous view's GL state.
    // Even a dynamically unused sampler must not retain this view's output:
    // the reflection image can still be bound from its previous consumer.
    // Material draws, depth snapshots, AO and compositing bind their own inputs
    // below. Keep the view's buffer textures and freshly built fog field intact.
    for (int unit : {0,1,7,8,10,11,14,15}) {
        glActiveTexture(GL_TEXTURE0+unit);
        glBindTexture(GL_TEXTURE_2D,0);
    }
    glActiveTexture(GL_TEXTURE0);
    if (shadows) BindSceneShadows();
    if (cockpit) BindSceneCockpit();
    // Diagnostic timestamps are confined to the requested screenshot frame.
    // Queue every marker before reading results so individual passes do not
    // acquire CPU/GPU synchronization points during execution.
    const bool measure_passes = AutomatedCapturePending();
    std::vector<GLuint> pass_queries(measure_passes ? passes.size()+1 : 0);
    if (measure_passes) glGenQueries(static_cast<GLsizei>(pass_queries.size()),pass_queries.data());
    size_t pass_query_index = 0;
    const bool measure_particles = measure_passes && FindArg("-scene-particle-stage-audit");
    // Capture-only: the fragments each pass shaded, and the samples of them that passed depth.
    const bool count_fragments = measure_passes && FindArg("-scene-pass-fragments");
    const GLenum fragments_shaded = 0x82F4; // GL_FRAGMENT_SHADER_INVOCATIONS
    std::vector<GLuint> fragment_queries(count_fragments ? passes.size()*2 : 0);
    if (count_fragments) glGenQueries(static_cast<GLsizei>(fragment_queries.size()),fragment_queries.data());
    static const int depth_first_stated = FindArg("-scene-depth-first") ? 1 : FindArg("-scene-no-depth-first") ? -1 : 0;
    std::vector<std::array<GLuint,4>> particle_queries;
    bool debug_occlusion = false;
    bool borrowed_readonly_depth = false;
    // Occlusion overscan widens the main view so depth-based estimates have
    // context beyond the screen edge. Only depth/surface records are consumed
    // there: presentation reads the visible rectangle alone. Shade world color
    // inside that rectangle (plus a filter guard), not across the whole margin.
    // Bloom is the exception: its filter chain gathers radiance from beyond
    // the screen edge, so the margin keeps its color whenever bloom is on.
    d3scene::Rect visible_color{};
    if (target.role == SceneOutputRole::MainWorld && !target.coverage.width &&
        !OpenGL_preferred_state.bloom_enabled &&
        !(FindArg("-capture-frame") && FindArg("-scene-overscan-color-reference"))) {
        const auto& anchor = view.projection_anchor;
        if (anchor.width > 0 && anchor.height > 0 && anchor.x >= 0 && anchor.y >= 0 &&
            anchor.x+anchor.width <= view.viewport.width && anchor.y+anchor.height <= view.viewport.height &&
            (anchor.width < view.viewport.width || anchor.height < view.viewport.height)) {
            const int guard = 2;
            const int left = (std::max)(0,anchor.x-guard), top = (std::max)(0,anchor.y-guard);
            const int right = (std::min)(view.viewport.width,anchor.x+anchor.width+guard);
            const int bottom = (std::min)(view.viewport.height,anchor.y+anchor.height+guard);
            visible_color = d3scene::rasterViewport({view.viewport.x+left,view.viewport.y+top,right-left,bottom-top},
                output.Height(),SupersamplingFactor(),framebuffer_logical_offset_x,framebuffer_logical_offset_y);
        }
    }
    GLint visible_color_restore[4]{};
    if (visible_color.width) glGetIntegerv(GL_SCISSOR_BOX,visible_color_restore);
    // Capture-only: waits for the card about the first draw of every program in every state it is drawn in, and says how
    // long that took. A driver may finish making a program only when it is first drawn in some new state.
    static const bool first_draws = FindArg("-capture-frame") && FindArg("-scene-first-draws");
    static std::set<std::array<int,16>> drawn_so_far;
    if (owns_world_products && level_programs_drawn != SIZE_MAX && prepared_level_family >= 0 && !packets.empty()) {
        // Linking a program is not the whole of making it: a driver may finish it only when it is first drawn, and again for
        // new ways it is blended or masked, a few milliseconds each and many at once where a flight first comes on fog. So
        // a level's first frames each draw triangles of no size with one of its programs in one of those ways. All of them
        // in one frame would be done sooner, but whatever next asks something of the driver then waits, for seconds, for all.
        enum Way { DepthAlone, LitAfterDepth, Solid, Alpha, Multiply, Behind };
        ShaderProgram* const previous_program = ShaderProgram::Current();
        size_t at = 0;
        bool drawn_one = false;
        const auto draw = [&](SceneProgram& program,Way way) {
            if (!program.shader.Handle() || at++ != level_programs_drawn || drawn_one) return;
            drawn_one = true;
            PERF_MARKER_SCOPE("Scene.DrawLevelProgram");
            if (!scene_nowhere_buffer) {
                const uint32_t nowhere[3] = {0,0,0};
                glGenBuffers(1,&scene_nowhere_buffer);
                glBindBuffer(GL_COPY_WRITE_BUFFER,scene_nowhere_buffer);
                glBufferData(GL_COPY_WRITE_BUFFER,sizeof(nowhere),nowhere,GL_STATIC_DRAW);
                glBindBuffer(GL_COPY_WRITE_BUFFER,0);
            }
            bind_outputs();
            if (output.Samples() >= 2 && !depth_prepass) glEnable(GL_MULTISAMPLE); else glDisable(GL_MULTISAMPLE);
            glBindVertexArray(packets.front().vao);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,scene_nowhere_buffer);
            glBindBufferRange(GL_UNIFORM_BUFFER,7,scene_draw_buffer,0,SceneDrawRecordWords*sizeof(float));
            program.shader.Use();
            const bool blended = way == Alpha || way == Multiply;
            if (blended) {
                glEnablei(GL_BLEND,0);
                if (way == Multiply) glBlendFuncSeparatei(0,GL_DST_COLOR,GL_ZERO,GL_ZERO,GL_ONE);
                else glBlendFuncSeparatei(0,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
            } else glDisablei(GL_BLEND,0);
            const GLboolean shown = way != DepthAlone, solid = way == LitAfterDepth || way == Solid, motion = solid && writes_motion;
            glColorMaski(0,shown,shown,shown,shown); glColorMaski(2,solid,solid,solid,solid);
            glColorMaski(1,motion,motion,motion,motion); glColorMaski(4,motion,motion,motion,motion);
            glDepthMask(way == DepthAlone || way == Solid);
            if (way == Behind) glDisable(GL_DEPTH_TEST);
            for (const GLenum front : {GLenum(0),GLenum(GL_CW),GLenum(GL_CCW)}) {
                if (front) { glEnable(GL_CULL_FACE); glFrontFace(front); glCullFace(GL_BACK); } else glDisable(GL_CULL_FACE);
                glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_INT,nullptr);
            }
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0); glBindVertexArray(0);
            glDisablei(GL_BLEND,0); glDisable(GL_CULL_FACE); glFrontFace(GL_CCW); glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
            glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        };
        for (size_t mode = 0; mode < 4; ++mode) {
            for (const bool diffuse : {true,false}) {
                auto& lit = scene_programs[SceneProgramIndex(mode,uniform_lights,false,false,diffuse,shadows,false)];
                if (shadows) { draw(lit,DepthAlone); draw(lit,LitAfterDepth); } else draw(lit,Solid);
                draw(lit,Alpha); draw(lit,Behind);
                if (products.surface_prepass) { depth_prepass = true; draw(lit,Solid); depth_prepass = false; }
            }
            auto& plain = scene_programs[SceneProgramIndex(mode,uniform_lights,true,false,false,0,false)];
            draw(plain,Solid); draw(plain,Alpha); draw(plain,Multiply);
            draw(scene_programs[SceneProgramIndex(mode,uniform_lights,true,true,false,0,false)],Alpha);
        }
        level_programs_drawn = drawn_one ? level_programs_drawn+1 : SIZE_MAX;
        if (drawn_one) {
            bind_outputs();
            if (output.Samples() >= 2) glEnable(GL_MULTISAMPLE); else glDisable(GL_MULTISAMPLE);
            if (previous_program) previous_program->Use(); else ShaderProgram::ClearBinding();
            check_scene_error("the level's programs drawn");
        } else AutomatedCaptureLog("the level's programs drawn frame=%d ways=%u",AutomatedCaptureFrameIndex(),unsigned(at));
    }
    static const char* const pass_names[] = {"pass 0","pass 1","pass 2","pass 3","pass 4","pass 5","pass 6","pass 7","pass 8","pass 9","pass 10","pass 11","pass more"};
    // Capture-only: every draw of one frame timed alone, and the dearest told with what they are.
    static const int costly_frame = FindArg("-capture-frame") && FindArg("-scene-costly-draws") ? std::atoi(GameArgs[FindArg("-scene-costly-draws")+1]) : -1;
    static GLuint costly_queries[2]{};
    struct CostlyDraw { double ms; uint32_t item; int pass, program, phase, joined; };
    std::vector<CostlyDraw> costly_draws;
    for (const auto& pass : passes) {
      SceneGpuTimer pass_timed(*this,pass_names[std::min(int(pass.kind),12)]);
      if (visible_color.width) glDisable(GL_SCISSOR_TEST); // every pass states its own clip
      if (measure_passes) glQueryCounter(pass_queries[pass_query_index++],GL_TIMESTAMP);
      if (count_fragments) {
          if (pass_query_index > 1) { glEndQuery(GL_SAMPLES_PASSED); glEndQuery(fragments_shaded); }
          glBeginQuery(GL_SAMPLES_PASSED,fragment_queries[(pass_query_index-1)*2]);
          glBeginQuery(fragments_shaded,fragment_queries[(pass_query_index-1)*2+1]);
      }
      if (debug_occlusion && (pass.kind == d3scene::ViewPassKind::OpaqueWorld ||
          pass.kind == d3scene::ViewPassKind::LateWorld || pass.kind == d3scene::ViewPassKind::UnlitWorld || pass.kind == d3scene::ViewPassKind::SoftVolumes ||
          pass.kind == d3scene::ViewPassKind::SnapshotOpaqueDepth)) continue;
      if (pass.kind == d3scene::ViewPassKind::EvaluateWorldOcclusion) {
        AOInputs inputs;
        inputs.depth = opaque_scene.images.DepthTextureForRead();
        inputs.surface_records = surface_records.TextureForRead(output.Handle());
        inputs.object_ids = surface_records.ObjectIdTextureForRead(output.Handle());
        inputs.width = opaque_scene.images.Width(); inputs.height = opaque_scene.images.Height();
        inputs.raster_width = surface_records.ReadWidth(); inputs.raster_height = surface_records.ReadHeight();
        inputs.raster_scale = surface_records.ReadWidth()/opaque_scene.images.Width();
        inputs.viewport = {framebuffer_logical_offset_x,framebuffer_logical_height-OpenGL_state.screen_height-framebuffer_logical_offset_y,
            OpenGL_state.screen_width,OpenGL_state.screen_height};
        inputs.current = scene_motion.camera.current; inputs.previous = scene_motion.camera.previous;
        inputs.previous_valid = scene_motion.camera.previous_valid;
        inputs.moving = !presentation.data().paused;
        inputs.reset_history = scene_temporal_reset;
        // Capture-only diagnostics must not mutate the user's saved preferences.
        auto ao_preferences = OpenGL_preferred_state;
        if (AutomatedCaptureFrameIndex() >= 0 && FindArg("-scene-ao-debug-probe"))
            ao_preferences.ao_debug_preview = true;
        // Temporal-noise fixture: expose what the spatial filter alone leaves.
        if (AutomatedCaptureFrameIndex() >= 0) if (const int probe = FindArg("-scene-ao-temporal-blend-probe"))
            if (const char* value = GetArg(probe+1)) ao_preferences.ao_temporal_blend = float(atof(value));
        const auto estimate = ao.Evaluate(inputs,ao_preferences);
        if(project_receivers && !estimate.debug_display) {
            const int ss=SupersamplingFactor(), lw=raster.width/ss,lh=raster.height/ss;
            BuildDisplayFog(inputs.depth,{raster.x/ss,raster.y/ss,lw,lh},visibility.camera.projection.near_distance,field_range,true);
            display_ready=true;
            if(AutomatedCapturePending() && FindArg("-scene-display-fog-oracle")) {
                glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING,&saved_oracle_buffer);
                glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING,4,&saved_oracle_slot);
                const GLuint zero[5]{};
                glGenBuffers(1,&display_oracle); glBindBuffer(GL_SHADER_STORAGE_BUFFER,display_oracle);
                glBufferData(GL_SHADER_STORAGE_BUFFER,sizeof(zero),zero,GL_STREAM_READ);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER,4,display_oracle);
            }
        }
        if (!estimate.ao_texture) Error("Scheduled occlusion estimate is missing");
        BindSceneTables();
        glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_BUFFER,fog_gpu.texture);
        glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D,depth_for_sampling);
        GL_BindFramebufferTexture(estimate.ao_texture,11,GL_LINEAR);
        for (auto* program : {&view_program,specialize_diffuse && !primary_diffuse ? &diffuse_program : nullptr}) {
            if (!program) continue;
            const auto& uniforms = program->uniforms;
            program->shader.Use();
            glUniform1i(uniforms.scene_occlusion_enabled,1);
            glUniform1f(uniforms.scene_occlusion_intensity,estimate.debug_display ? 1.f :
                (std::max)(0.f,(std::min)(4.f,OpenGL_preferred_state.ao_intensity)));
            glUniform1i(uniforms.scene_highlight_suppression,OpenGL_preferred_state.bloom_enabled && !estimate.debug_display);
            glUniform1f(uniforms.scene_highlight_gamma,OpenGL_preferred_state.gamma != 0 ? 1.f/OpenGL_preferred_state.gamma : 1.f);
            glUniform1f(uniforms.scene_highlight_threshold,OpenGL_preferred_state.bloom_threshold);
        }
        scene_shader.Use();
        glDepthFunc(GL_LEQUAL);
        bind_outputs();
        glViewport(raster.x,raster.y,raster.width,raster.height);
        debug_occlusion = estimate.debug_display;
        if (debug_occlusion) {
            if (!scene_ao_debug_shader.Handle()) {
                extern const char* blitVertexSrc;
                scene_ao_debug_shader.AttachSource(blitVertexSrc,R"GLSL(#version 450 core
uniform sampler2D estimate;
uniform int channel;
uniform vec2 extent;
uniform vec4 rectangle;
out vec4 color;
void main() {
    vec2 local = gl_FragCoord.xy-rectangle.xy;
    if (any(lessThan(local,vec2(0))) || any(greaterThanEqual(local,rectangle.zw))) discard;
    vec4 value = texture(estimate,gl_FragCoord.xy/extent);
    color = vec4(vec3(clamp(channel == 2 ? value.z : value.x,0,1)),0);
}
)GLSL");
            }
            scene_ao_debug_shader.Use();
            glUniform1i(scene_ao_debug_shader.FindUniform("estimate"),11);
            glUniform1i(scene_ao_debug_shader.FindUniform("channel"),estimate.debug_channel);
            glUniform2f(scene_ao_debug_shader.FindUniform("extent"),float(output.Width()),float(output.Height()));
            glUniform4f(scene_ao_debug_shader.FindUniform("rectangle"),float(raster.x),float(raster.y),float(raster.width),float(raster.height));
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,output.Handle()); glDrawBuffer(GL_COLOR_ATTACHMENT0);
            glViewport(0,0,output.Width(),output.Height());
            glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); glDisable(GL_BLEND);
            glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
            glBindVertexArray(GL_GetFramebufferVAO());
            glDrawArrays(GL_TRIANGLES,0,3); rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
        }
        continue;
      }
      if (pass.kind == d3scene::ViewPassKind::ExportOpaqueScene) {
        GLint viewport[4]; glGetIntegerv(GL_VIEWPORT,viewport);
        ExportOpaqueScene(products.surface_prepass);
        // Read the actual scene outputs at a few capture boundaries, including
        // the history fixture's cut. This never runs in interactive rendering.
        const int capture_frame = AutomatedCaptureFrameIndex();
        const bool export_history_probe = (FindArg("-scene-history-export-probe") || FindArg("-scene-independent-export-audit")) &&
            capture_frame >= 20 && capture_frame <= 22;
        const bool retirement_probe = FindArg("-scene-retirement-probe") &&
            capture_frame >= 20 && capture_frame <= 22;
        const bool deformation_probe = FindArg("-scene-view-deformation-probe") &&
            ((capture_frame >= 20 && capture_frame <= 22) || AutomatedCapturePending());
        const bool reload_probe = FindArg("-capture-reloadgame") && AutomatedCapturePending();
        if (writes_motion &&
            (((capture_frame == 0 || capture_frame == 30 || capture_frame == 31 || capture_frame == 59) && !FindArg("-capture-tour")) ||
                export_history_probe || deformation_probe || retirement_probe || reload_probe ||
                (FindArg("-scene-resource-probe") && capture_frame >= 10 && capture_frame <= 51 && capture_frame % 10 <= 1))) {
            if (export_history_probe && !history.previous_valid)
                Error("Independent save publication reset the main camera history");
            if (retirement_probe && history.previous_valid != (capture_frame > 20))
                Error("Retired scene did not restart and recover camera history");
            const size_t pixels = size_t(surface_records.ReadWidth())*surface_records.ReadHeight();
            std::vector<float> vectors(pixels*4);
            std::vector<GLuint> identities(pixels);
            const auto source = output.Handle();
            const auto velocity_texture = surface_records.TextureForRead(source);
            const auto identity_texture = surface_records.ObjectIdTextureForRead(source);
            GLint texture_binding; glGetIntegerv(GL_TEXTURE_BINDING_2D,&texture_binding);
            glBindTexture(GL_TEXTURE_2D,velocity_texture);
            glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_FLOAT,vectors.data());
            glBindTexture(GL_TEXTURE_2D,identity_texture);
            glGetTexImage(GL_TEXTURE_2D,0,GL_RED_INTEGER,GL_UNSIGNED_INT,identities.data());
            glBindTexture(GL_TEXTURE_2D,texture_binding);
            size_t model_pixels = 0, valid_pixels = 0, moving_pixels = 0, static_valid = 0, static_moving = 0;
            float maximum = 0;
            for (size_t pixel = 0; pixel < pixels; ++pixel) {
                const float x = vectors[pixel*4], y = vectors[pixel*4+1], valid = vectors[pixel*4+2];
                if (!std::isfinite(x) || !std::isfinite(y) || (valid != 0 && valid != 1))
                    Error("Invalid scene motion record at pixel %u",static_cast<unsigned>(pixel));
                const float magnitude = std::sqrt(x*x+y*y);
                if (identities[pixel]) {
                    ++model_pixels;
                    if (valid != 0) ++valid_pixels;
                    if (magnitude > 1.e-6f) ++moving_pixels;
                } else if (valid != 0) {
                    ++static_valid;
                    if (magnitude > 1.e-6f) ++static_moving;
                }
                maximum = (std::max)(maximum,magnitude);
            }
            if (!history.previous_valid && (valid_pixels || static_valid))
                Error("Scene motion retained valid pixels across an invalid view history");
            AutomatedCaptureLog("scene motion frame=%d camera_history=%d model_pixels=%u valid=%u moving=%u max_uv=%.9g static_valid=%u static_moving=%u",
                capture_frame,history.previous_valid,static_cast<unsigned>(model_pixels),
                static_cast<unsigned>(valid_pixels),static_cast<unsigned>(moving_pixels),maximum,unsigned(static_valid),unsigned(static_moving));
            check_scene_error("motion record readback");
        }
        bind_outputs();
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
        // Image-space resolve owns its own bindings. Resume the scene pipeline
        // explicitly, including buffer textures used by both shader stages.
        BindSceneTables();
        glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_BUFFER,fog_gpu.texture);
        glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D,depth_for_sampling);
        scene_shader.Use();
        glDepthFunc(GL_LEQUAL);
        continue;
      }
      if (pass.kind == d3scene::ViewPassKind::SnapshotOpaqueDepth) {
        const auto incoming_error = glGetError();
        if (incoming_error != GL_NO_ERROR) Error("Scene reached opaque-depth snapshot with prior GL error 0x%x",incoming_error);
        GLint viewport[4], previous_read, previous_draw;
        glGetIntegerv(GL_VIEWPORT,viewport);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&previous_read);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&previous_draw);
        const bool force_copy = AutomatedCaptureFrameIndex() >= 0 && FindArg("-scene-depth-copy-reference");
        const bool borrow_readonly_depth=pass.depth_remains_readonly && output.Samples()<2 &&
            output.depth_owner && scene_readonly_depth_supported[output.depth_owner->HasStencil() ? 1 : 0] &&
            !(FindArg("-capture-frame") && FindArg("-scene-readonly-depth-reference"));
        const bool resolved_storage = (output.Samples() >= 2 || borrow_readonly_depth) && !force_copy;
        borrowed_readonly_depth=borrow_readonly_depth && !force_copy;
        if (borrow_readonly_depth && !force_copy) glTextureBarrier();
        if (AutomatedCapturePending()) AutomatedCaptureLog("scene readonly-depth borrowed=%d",borrow_readonly_depth && !force_copy);
        if (resolved_storage) {
            // Single-sample depth is borrowed only under the prepared suffix's
            // read-only guarantee and the context's depth/stencil capabilities.
            // TextureBarrier publishes prior attachment writes before sampling.
            // The resolve texture is distinct from the multisampled draw depth.
            // LateWorld only writes the latter; no resolve occurs inside that
            // pass. Borrow this immutable opaque snapshot until the view ends,
            // rather than copying the full supersampled depth a second time.
            depth_for_sampling = output.DepthTextureForRead();
        } else {
        if (!depth.texture) glGenTextures(1,&depth.texture);
        if (!depth.framebuffer) glGenFramebuffers(1,&depth.framebuffer);
        glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D,depth.texture);
        if (depth.width != viewport[2] || depth.height != viewport[3]) {
            depth.width = viewport[2]; depth.height = viewport[3];
            // Scene render targets use 32-bit float depth, including MSAA. The
            // snapshot has identical pixel extent and resolves depth only.
            glTexImage2D(GL_TEXTURE_2D,0,GL_DEPTH_COMPONENT32F,viewport[2],viewport[3],0,GL_DEPTH_COMPONENT,GL_FLOAT,nullptr);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        }
        glBindFramebuffer(GL_FRAMEBUFFER,depth.framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,depth.texture,0);
        glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Error("Scene opaque-depth snapshot is incomplete");
        // All depth consumers share nearest-surface sample selection. A raw
        // MSAA depth blit can choose a different sample from motion/identity.
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        glDisable(GL_SCISSOR_TEST);
        if (!output.depth_owner) Error("Opaque-depth snapshot has no source storage");
        output.depth_owner->CopyDepthRegionTo(depth.framebuffer,viewport[0],viewport[1],viewport[2],viewport[3],0,0,viewport[2],viewport[3]);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        depth_for_sampling = depth.texture;
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER,previous_read); glBindFramebuffer(GL_DRAW_FRAMEBUFFER,previous_draw);
        const auto snapshot_error = glGetError();
        if (snapshot_error != GL_NO_ERROR) Error("Scene opaque-depth snapshot failed: GL 0x%x source=%d viewport=%d,%d,%d,%d",
            snapshot_error,previous_draw,viewport[0],viewport[1],viewport[2],viewport[3]);
        glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D,depth_for_sampling);
        scene_shader.Use();
        glUniform2i(scene_uniforms.depth_snapshot_origin,resolved_storage ? 0 : viewport[0],resolved_storage ? 0 : viewport[1]);
        continue;
      }
      // Image consumers do not write clip distances; never leak this state.
      depth_prepass = pass.kind == d3scene::ViewPassKind::DepthSurface;
      const bool volume_layer = pass.kind == d3scene::ViewPassKind::SoftVolumes;
      GLuint* particle_query = nullptr;
      if (volume_layer && measure_particles) {
          particle_queries.emplace_back();
          particle_query = particle_queries.back().data();
          glGenQueries(4,particle_query);
          glQueryCounter(particle_query[0],GL_TIMESTAMP);
      }
      const bool unlit_pass = pass.kind == d3scene::ViewPassKind::UnlitWorld && specialize_unlit;
      // Scheduling admits only unlit read-only materials to this pass. Its
      // program can omit lit varyings without changing material interpretation.
      auto& raster_program = volume_layer && specialize_volumes ? volume_program :
          (unlit_pass ? unlit_program : (!pass.specular ? diffuse_program : view_program));
      auto& scene_shader = raster_program.shader;
      auto& scene_uniforms = raster_program.uniforms;
      scene_shader.Use();
      if(scene_uniforms.display_fog_active>=0) {
          const bool use=display_ready && pass.kind==d3scene::ViewPassKind::OpaqueWorld;
          glActiveTexture(GL_TEXTURE14); glBindTexture(GL_TEXTURE_2D,use ? display_fog_image : 0);
          glUniform1i(scene_uniforms.display_fog_active,use ? (display_oracle ? 2 : 1) : 0);
          if(use) glUniform4f(scene_uniforms.display_fog_mapping,float(raster.x),float(raster.y),1.f/raster.width,1.f/raster.height);
          glActiveTexture(GL_TEXTURE0);
      }
      if ((volume_layer && specialize_volumes) || unlit_pass || !pass.specular)
          glUniform2i(scene_uniforms.depth_snapshot_origin,depth_for_sampling == depth.texture ? raster.x : 0,
              depth_for_sampling == depth.texture ? raster.y : 0);
      const int volume_width = (std::max)(1,raster.width/SupersamplingFactor());
      const int volume_height = (std::max)(1,raster.height/SupersamplingFactor());
      d3scene::Rect volume_coverage = raster;
      if (volume_layer) {
          double left=1,right=-1,bottom=1,top=-1;
          bool crosses_near = false;
          for (uint32_t i=pass.begin;i<pass.end && !crosses_near;++i) {
              const auto& item = visibility.surfaces[i];
              const auto& mesh = presentation.data().meshes[item.mesh_index];
              const auto& vertices = mesh.vertices.empty() ? mesh.asset->geometry().vertices : mesh.vertices;
              for (const auto& vertex : vertices) {
                  const auto p = d3scene::project(visibility.camera,d3scene::transformPoint(visibility.world(item),vertex));
                  if (p.w <= visibility.camera.projection.near_distance) { crosses_near=true; break; }
                  left=(std::min)(left,p.x/p.w); right=(std::max)(right,p.x/p.w);
                  bottom=(std::min)(bottom,p.y/p.w); top=(std::max)(top,p.y/p.w);
              }
          }
          if (!crosses_near) {
              const int padding = 2*SupersamplingFactor(); // include bilinear reconstruction footprint
              const auto edge = [&](double ndc,int extent,int margin) {
                  const double clipped=(std::max)(-1.0,(std::min)(1.0,ndc));
                  return (std::max)(0,(std::min)(extent,int(std::floor((clipped+1)*.5*extent))+margin));
              };
              const int x=edge(left,raster.width,-padding), y=edge(bottom,raster.height,-padding);
              volume_coverage={raster.x+x,raster.y+y,edge(right,raster.width,padding+1)-x,edge(top,raster.height,padding+1)-y};
          }
      }
      bind_outputs();
      if (target.coverage.width) {
          glEnable(GL_SCISSOR_TEST);
          glScissor(target.coverage.x,target.coverage.y,target.coverage.width,target.coverage.height);
      } else if (visible_color.width && !depth_prepass && !volume_layer) {
          glEnable(GL_SCISSOR_TEST);
          glScissor(visible_color.x,visible_color.y,visible_color.width,visible_color.height);
      }
      if (depth_prepass) {
          glViewport(raster.x/SupersamplingFactor(),raster.y/SupersamplingFactor(),
              raster.width/SupersamplingFactor(),raster.height/SupersamplingFactor());
          glDisable(GL_MULTISAMPLE);
      } else {
          glViewport(raster.x,raster.y,raster.width,raster.height);
          if (output.Samples() >= 2) glEnable(GL_MULTISAMPLE); else glDisable(GL_MULTISAMPLE);
      }
      glUniform1i(scene_uniforms.surface_prepass,depth_prepass);
      if (volume_layer) {
          // This main-world phase precedes SSAA reduction. Its RGBA16F
          // destination has no live color yet: borrow it for the ordered
          // particle run, then consume that color before reduction overwrites
          // it. No extra full-display allocation or per-frame storage churn.
          // Image/auxiliary views and native rendering never borrow it.
          // Allocation may bind textures: do not clobber the opaque-depth
          // sampler on unit 7 when this destination is first materialized.
          glActiveTexture(GL_TEXTURE14);
          resolved_framebuffer.Update(framebuffer_logical_width,framebuffer_logical_height,0);
          if (volume_width > int(resolved_framebuffer.Width()) || volume_height > int(resolved_framebuffer.Height()))
              Error("Soft volume layer exceeds its reduction scratch");
          glBindFramebuffer(GL_DRAW_FRAMEBUFFER,resolved_framebuffer.Handle());
          if (AutomatedCapturePending())
              AutomatedCaptureLog("scene particle layer active=%dx%d storage=%ux%u reused=world-reduction precision=RGBA16F",
                  volume_width,volume_height,resolved_framebuffer.Width(),resolved_framebuffer.Height());
          glDrawBuffer(GL_COLOR_ATTACHMENT0);
          glEnable(GL_SCISSOR_TEST); glScissor(0,0,volume_width,volume_height);
          glColorMaski(0,GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
          const GLfloat clear[4]{}; glClearBufferfv(GL_COLOR,0,clear);
          glDisable(GL_SCISSOR_TEST);
          glViewport(0,0,volume_width,volume_height); glDisable(GL_MULTISAMPLE);
          glUniform4f(scene_uniforms.fragment_mapping,float(raster.width)/volume_width,float(raster.height)/volume_height,float(raster.x),float(raster.y));
      }
      const bool repair_edges = volume_layer && !FindArg("-scene-particle-bilinear-reference");
      const bool stencil_repair = repair_edges && output.depth_owner && output.depth_owner->HasStencil();
      for (int particle_phase = 0; particle_phase < (repair_edges ? 2 : 1); ++particle_phase) {
      if (particle_phase) {
          bind_outputs();
          glViewport(raster.x,raster.y,raster.width,raster.height);
          if (output.Samples() >= 2) glEnable(GL_MULTISAMPLE);
          glUniform4f(scene_uniforms.volume_mapping,float(raster.width)/volume_width,float(raster.height)/volume_height,float(raster.x),float(raster.y));
          glUniform1i(scene_uniforms.volume_edge_only,1);
          if (stencil_repair) {
              glStencilMask(0); glStencilFunc(GL_EQUAL,0,0xff); glStencilOp(GL_KEEP,GL_KEEP,GL_KEEP);
              glUniform1i(scene_uniforms.volume_edge_only,0);
          }
      }
      if (view.has_clip_plane) glEnable(GL_CLIP_DISTANCE0);
      else glDisable(GL_CLIP_DISTANCE0);
      // State is scoped to this pass, not guessed from a prior view or an
      // image-space consumer. Preserve draw order while sharing consecutive
      // raster policies; texture/geometry identities do not change that policy.
      using RasterKey = std::tuple<d3scene::RenderLayer,d3scene::BlendMode,d3scene::DepthMode,bool,bool>;
      RasterKey previous_raster;
      bool raster_bound = false;
      GLuint previous_vao = 0;
      struct ImageBinding { uint32_t image = 0; bool wrap = false; d3scene::TextureFilter filter = d3scene::TextureFilter::Default; };
      std::array<ImageBinding,9> image_bindings{};
      const auto bind_image = [&](uint32_t image,int unit,bool wrap,bool baked,d3scene::TextureFilter filter = d3scene::TextureFilter::Default) {
          if (!image) return;
          auto& previous = image_bindings[unit];
          // Each unit has a fixed baked/non-baked role throughout this pass.
          if (previous.image == image && previous.wrap == wrap && previous.filter == filter) return;
          BindSceneImage(presentation.image(image),unit,wrap,baked,filter);
          previous = {image,wrap,filter};
      };
      const auto compatible = [&](uint32_t first,uint32_t next) {
          const auto& a = packets[first]; const auto& b = packets[next];
          const auto& x = *a.binding; const auto& y = *b.binding;
          const auto& ia = visibility.surfaces[first]; const auto& ib = visibility.surfaces[next];
          const auto images = [](const d3scene::SurfaceBinding& s) {
              return std::make_tuple(s.color_image,s.baked_image,s.specular_image,s.texture_wrap,s.lightmap_wrap,s.texture_filter);
          };
          const auto raster = [](const d3scene::MaterialPolicy& p) { return std::make_tuple(p.layer,p.blend,p.depth); };
          return !a.index_buffer && !b.index_buffer && a.vao == b.vao && images(x) == images(y) && raster(a.policy) == raster(b.policy) &&
              ia.model == ib.model &&
              (ia.terrain || ia.model_material_group || (ia.mesh && !x.two_sided)) ==
                  (ib.terrain || ib.model_material_group || (ib.mesh && !y.two_sided)) &&
              !x.view_image_slot && !y.view_image_slot && !a.policy.planar_slot && !b.policy.planar_slot &&
              std::memcmp(records.data()+first*(record_bytes/sizeof(float)),
                  records.data()+next*(record_bytes/sizeof(float)),SceneDrawRecordWords*sizeof(float)) == 0;
      };
      static thread_local std::vector<GLint> draw_starts;
      static thread_local std::vector<GLsizei> draw_counts;
      // Where each fragment's light is dear, as it is where the level's lamps
      // light, the pass lays down its depth first and then lights only what
      // shows: a surface that something nearer goes on to cover is never lit.
      const bool depth_first = shadows != 0 && pass.kind == d3scene::ViewPassKind::OpaqueWorld &&
          (depth_first_stated ? depth_first_stated > 0 : lamps_shown);
      // Capture-only (-scene-lit-again <every> <times>): on every so many frames the lit pass of the main view is drawn over
      // itself that many times and the least time is taken, which other programs on the card do not reach.
      static const int again_asked = FindArg("-capture-frame") ? FindArg("-scene-lit-again") : 0;
      static const int again_every = again_asked ? std::max(1,std::atoi(GameArgs[again_asked+1])) : 0;
      static const int again_times = again_asked ? std::max(1,std::min(64,std::atoi(GameArgs[again_asked+2]))) : 0;
      const int again = again_every && pass.kind == d3scene::ViewPassKind::OpaqueWorld && target.role == SceneOutputRole::MainWorld &&
          AutomatedCaptureFrameIndex() > 0 && AutomatedCaptureFrameIndex()%again_every == 0 ? again_times : 0;
      std::vector<GLuint> again_queries(again ? size_t(again)+2 : 0);
      if (again) glGenQueries(GLsizei(again_queries.size()),again_queries.data());
      for (int depth_round = depth_first ? 0 : 1; depth_round < 2+again; ++depth_round) {
      const int depth_phase = std::min(depth_round,1);
      if (again && depth_round) glQueryCounter(again_queries[size_t(depth_round)-1],GL_TIMESTAMP);
      if (depth_first) {
          scene_shader.Use();
          glUniform1i(scene_uniforms.surface_prepass,depth_phase == 0);
          const GLboolean shown = depth_phase ? GL_TRUE : GL_FALSE;
          glColorMaski(0,shown,shown,shown,shown);
          raster_bound = false;
      }
      for (uint32_t item_index = pass.begin; item_index < pass.end; ++item_index) {
        const auto& item = visibility.surfaces[item_index];
        const auto& packet = packets[item_index];
        const auto* binding = packet.binding;
        const auto& surface = *binding;
        const auto range = packet.range;
        const auto& policy = packet.policy;
        if (borrowed_readonly_depth && policy.writesDepth())
            Error("Read-only opaque depth lease encountered a depth writer");
        if (surface.view_image_slot && FindArg("-scene-cross-publication-image-probe") && AutomatedCapturePending())
            AutomatedCaptureLog("scene image material publication=%llu collection=%llu slot=%llu alpha=%.6g modulation=%.6g light=%.6g texture_alpha=%d medium=%d unlit=%d",
                (unsigned long long)presentation.data().sequence,(unsigned long long)view.collection,
                (unsigned long long)surface.view_image_slot,surface.alpha,surface.color_modulation.x,
                surface.lighting_modulation,int(policy.texture_alpha),policy.medium_transport,surface.unlit);
        if ((surface.bitmap >= 0 && !surface.color_image) || (surface.lightmap_bitmap >= 0 && !surface.baked_image) ||
            (surface.specular_bitmap >= 0 && !surface.specular_image))
            Error("Scene surface reached execution without prepared image assets");
        bind_image(surface.color_image,0,surface.texture_wrap,false,surface.texture_filter);
        const auto bind_view_image = [&](uint64_t slot,int unit) -> const SceneViewImageGpu& {
            const auto& input = d3scene::viewImageInput(view,slot);
            const auto sequence = input.producer ? input.producer->data().sequence : presentation.data().sequence;
            const auto found = scene_view_images.find(input.image);
            if (found == scene_view_images.end() || found->second.sequence != sequence)
                throw std::logic_error("Surface requested a missing, stale or in-flight view image");
            if (found->second.Color().Handle() == output.Handle() || found->second.buffer.Handle() == output.Handle())
                throw std::logic_error("View image cannot sample its own render target");
            GLint draw, read;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw); glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
            const auto texture = found->second.Color().ColorTextureForRead();
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw); glBindFramebuffer(GL_READ_FRAMEBUFFER,read);
            image_bindings = {};
            BindSceneSampler(unit,false,surface.texture_filter != d3scene::TextureFilter::Nearest,false);
            glActiveTexture(GL_TEXTURE0+unit); glBindTexture(GL_TEXTURE_2D,texture);
            return found->second;
        };
        const bool display_image_composition = (target.role == SceneOutputRole::Display || target.role == SceneOutputRole::ModalUI) &&
            policy.blend == d3scene::BlendMode::PremultipliedAlpha;
        if (display_image_composition) {
            if (!scene_image_compositor.Handle()) {
                scene_image_compositor.AttachSource(SceneVertexShader.c_str(),SceneImageFragmentShader.c_str());
                scene_image_compositor.Use();
                glUniformBlockBinding(scene_image_compositor.Handle(),glGetUniformBlockIndex(scene_image_compositor.Handle(),"SceneDrawBlock"),7);
                glUniformBlockBinding(scene_image_compositor.Handle(),glGetUniformBlockIndex(scene_image_compositor.Handle(),"SceneViewBlock"),8);
                glUniform1i(scene_image_compositor.FindUniform("colortexture"),0);
                glUniform1i(scene_image_compositor.FindUniform("scene_lights"),2);
                glUniform1i(scene_image_compositor.FindUniform("scene_influences"),3);
                glUniform1i(scene_image_compositor.FindUniform("instance_uvs"),4);
                glUniform1i(scene_image_compositor.FindUniform("instance_positions"),5);
                glUniform1i(scene_image_compositor.FindUniform("scene_reflections"),9);
                glUniform1i(scene_image_compositor.FindUniform("image_display_backdrop"),15);
                scene_image_gamma = scene_image_compositor.FindUniform("image_display_gamma");
                scene_image_origin = scene_image_compositor.FindUniform("image_display_origin");
                scene_image_encoded_overlay = scene_image_compositor.FindUniform("image_encoded_overlay");
            }
            if (AutomatedCapturePending() && FindArg("-scene-image-alpha-audit"))
                AutomatedCaptureLog("scene display image transfer frame=%d gamma=%.6f",AutomatedCaptureFrameIndex(),
                    OpenGL_preferred_state.gamma != 0 ? OpenGL_preferred_state.gamma : 1.f);
            // A nonlinear display transfer cannot be applied to premultiplied
            // RGB before blending. Snapshot only this view's canvas region,
            // then decode/composite/encode in the image draw. Each ordered draw
            // sees its actual predecessor, never samples its own attachment.
            GLint read; glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
            const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
            scene_display_backdrop.Update((std::max)(scene_display_backdrop.Width(),unsigned(raster.width)),
                (std::max)(scene_display_backdrop.Height(),unsigned(raster.height)),0,display_format);
            glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,output.Handle()); glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_display_backdrop.Handle());
            glBlitFramebuffer(raster.x,raster.y,raster.x+raster.width,raster.y+raster.height,
                0,0,raster.width,raster.height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
            scene_display_backdrop.MarkColorDirty();
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,output.Handle()); glBindFramebuffer(GL_READ_FRAMEBUFFER,read);
            if (scissor) glEnable(GL_SCISSOR_TEST);
            BindSceneSampler(15,false,false,false);
            glActiveTexture(GL_TEXTURE15); glBindTexture(GL_TEXTURE_2D,scene_display_backdrop.ColorTextureRaw());
        }
        if (surface.view_image_slot) bind_view_image(surface.view_image_slot,0);
        const bool planar_image = policy.planar_slot && view.reflections == d3scene::ReflectionPolicy::Images;
        if (planar_image) {
            const auto& image = bind_view_image(policy.planar_slot,10);
            scene_shader.Use();
            glUniformMatrix4fv(scene_uniforms.planar_projection,1,GL_FALSE,image.matrices.view_projection.data());
        }
        bind_image(surface.baked_image,1,surface.lightmap_wrap,true);
        bind_image(surface.specular_image,8,surface.texture_wrap,false);
        if (display_image_composition) {
            scene_image_compositor.Use();
            glUniform1f(scene_image_gamma,OpenGL_preferred_state.gamma != 0 ? 1.f/OpenGL_preferred_state.gamma : 1.f);
            glUniform2i(scene_image_origin,raster.x,raster.y);
            glUniform1i(scene_image_encoded_overlay,target.role == SceneOutputRole::ModalUI);
        } else scene_shader.Use();
        glBindBufferRange(GL_UNIFORM_BUFFER,7,scene_draw_buffer,item_index*record_bytes,SceneDrawRecordWords*sizeof(float));
        const bool cull = item.terrain || item.model_material_group || (item.mesh && !surface.two_sided);
        // Authored polymodel fronts use clockwise winding, unlike the
        // terrain batches. CPU face-normal culling previously hid this
        // distinction; grouped model draws must preserve it explicitly.
        const bool clockwise = cull && ((d3scene::reversesWinding(camera) != d3scene::reversesWinding(visibility.world(item))) != item.model);
        const RasterKey raster_key{policy.layer,policy.blend,policy.depth,cull,clockwise};
        if (!raster_bound || raster_key != previous_raster) {
        if(policy.blended() && !display_image_composition) {
            glEnablei(GL_BLEND,0);
            if (policy.blend == d3scene::BlendMode::Multiply) glBlendFuncSeparatei(0,GL_DST_COLOR,GL_ZERO,GL_ZERO,GL_ONE);
            else if (policy.blend == d3scene::BlendMode::Additive) glBlendFuncSeparatei(0,GL_SRC_ALPHA,GL_ONE,GL_ZERO,GL_ONE);
            else if (policy.blend == d3scene::BlendMode::PremultipliedAlpha) glBlendFuncSeparatei(0,GL_ONE,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
            else glBlendFuncSeparatei(0,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
        } else glDisablei(GL_BLEND,0);
        // Metadata belongs to the solid depth sample. Blended radiance changes
        // color/remaining opaque coverage, never the hidden surface's class.
        const GLboolean solid = policy.writesSolidDepth() && depth_phase ? GL_TRUE : GL_FALSE;
        glDisablei(GL_BLEND,2);
        glColorMaski(2,solid,solid,solid,solid);
        const GLboolean motion_write = solid && writes_motion ? GL_TRUE : GL_FALSE;
        glColorMaski(1,motion_write,motion_write,motion_write,motion_write);
        glColorMaski(4,motion_write,motion_write,motion_write,motion_write);
        glDepthMask(policy.writesDepth() && !(depth_first && depth_phase) ? GL_TRUE : GL_FALSE);
        if (policy.testsDepth() && (!volume_layer || particle_phase)) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (cull) {
            glEnable(GL_CULL_FACE);
            glFrontFace(clockwise ? GL_CW : GL_CCW);
            glCullFace(GL_BACK);
        }
        else glDisable(GL_CULL_FACE);
        previous_raster = raster_key; raster_bound = true;
        }
        if (packet.vao != previous_vao) { glBindVertexArray(packet.vao); previous_vao = packet.vao; }
        // Validate inherited as well as explicitly requested inputs. The
        // bind_view_image ownership check alone cannot catch a stale sampler.
        // Capture-only: never put synchronous state queries on ordinary frames.
        if (measure_passes && item_index == pass.begin) {
            std::array<GLint,5> outputs{};
            size_t index = 0;
            for (GLenum attachment : {GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1,
                    GL_COLOR_ATTACHMENT2,GL_COLOR_ATTACHMENT4,GL_DEPTH_ATTACHMENT}) {
                GLint type = 0;
                glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,attachment,
                    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,&type);
                if (type == GL_TEXTURE)
                    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,attachment,
                        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,&outputs[index]);
                ++index;
            }
            GLint active = 0;
            glGetIntegerv(GL_ACTIVE_TEXTURE,&active);
            for (int unit : {0,1,7,8,10,11,14,15}) {
                GLint input = 0;
                glActiveTexture(GL_TEXTURE0+unit);
                glGetIntegerv(GL_TEXTURE_BINDING_2D,&input);
                if (input && std::find(outputs.begin(),outputs.end(),input) != outputs.end()) {
                    const bool depth_lease = unit==7 && borrowed_readonly_depth && input==outputs.back() &&
                        std::find(outputs.begin(),outputs.end()-1,input)==outputs.end()-1;
                    GLboolean writes_depth=GL_TRUE;
                    if(depth_lease) glGetBooleanv(GL_DEPTH_WRITEMASK,&writes_depth);
                    if(!depth_lease || writes_depth)
                        Error("Scene image input unit %d aliases a writable output texture (%d)",unit,input);
                }
            }
            glActiveTexture(active);
        }
        auto attribution = packet.attribution;
        uint32_t end = item_index+1;
        while (end < pass.end && compatible(item_index,end)) {
            if (detailed_statistics) attribution = d3scene::mergeDrawAttribution(attribution,packets[end].attribution);
            ++end;
        }
        std::array<int,16> drawn{};
        bool first_draw = false;
        std::chrono::steady_clock::time_point first_draw_begun;
        const bool draw_timed = AutomatedCaptureFrameIndex() == costly_frame && costly_frame >= 0;
        if (draw_timed) {
            if (!costly_queries[0]) glGenQueries(2,costly_queries);
            glFinish(); glQueryCounter(costly_queries[0],GL_TIMESTAMP);
        }
        if (first_draws) {
            drawn = {int(view.kind),int(target.role),int(pass.kind),int(&raster_program-scene_programs.data()),int(output.Samples()),
                int(policy.blend),int(policy.layer),int(policy.depth),int(cull),int(clockwise),depth_phase,int(depth_first),int(view.has_clip_plane),particle_phase,int(depth_prepass),0};
            first_draw = drawn_so_far.insert(drawn).second;
            if (first_draw) { glFinish(); first_draw_begun = std::chrono::steady_clock::now(); }
        }
        if (packet.index_buffer) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,packet.index_buffer);
            glDrawElementsBaseVertex(GL_TRIANGLES,packet.indices.count,GL_UNSIGNED_INT,
                reinterpret_cast<void*>(size_t(packet.indices.offset)*sizeof(uint32_t)),packet.base_vertex);
        }
        else if (end == item_index+1) glDrawArrays(GL_TRIANGLES,range.offset,range.count);
        else {
            // Same shader, UBO, textures, raster state and geometry allocation.
            // Keep primitive order exactly; only eliminate redundant submissions.
            draw_starts.clear(); draw_counts.clear();
            for (uint32_t i = item_index; i < end; ++i) {
                draw_starts.push_back(GLint(packets[i].range.offset));
                draw_counts.push_back(GLsizei(packets[i].range.count));
            }
            glMultiDrawArrays(GL_TRIANGLES,draw_starts.data(),draw_counts.data(),GLsizei(draw_starts.size()));
            item_index = end-1;
        }
        if (draw_timed) {
            glQueryCounter(costly_queries[1],GL_TIMESTAMP);
            GLuint64 began = 0, ended = 0;
            glGetQueryObjectui64v(costly_queries[0],GL_QUERY_RESULT,&began); glGetQueryObjectui64v(costly_queries[1],GL_QUERY_RESULT,&ended);
            costly_draws.push_back({double(ended-began)*1.e-6,item_index,int(pass.kind),int(&raster_program-scene_programs.data()),depth_phase,int(end-item_index)});
        }
        if (first_draw) {
            glFinish();
            AutomatedCaptureLog("first draw frame=%d view=%d target=%d pass=%d program=%d samples=%d blend=%d layer=%d depth=%d cull=%d clockwise=%d depth_phase=%d of %d clip=%d particle_phase=%d prepass=%d ms=%.1f",
                AutomatedCaptureFrameIndex(),drawn[0],drawn[1],drawn[2],drawn[3],drawn[4],drawn[5],drawn[6],drawn[7],drawn[8],drawn[9],drawn[10],drawn[11],drawn[12],drawn[13],drawn[14],
                std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-first_draw_begun).count());
        }
        // One count per native submission, even when MultiDraw joins several
        // sources. Attribution never splits a batch or mutates compatibility state.
        using Attribution = d3scene::DrawAttribution;
        if (!detailed_statistics) rend_RecordDrawCall(RENDERER_DRAW_CALL_3D);
        else if (attribution == Attribution::Text) rend_RecordDrawCall(RENDERER_DRAW_CALL_FONT);
        else if (attribution == Attribution::Canvas) rend_RecordDrawCall(RENDERER_DRAW_CALL_2D);
        else {
            renderer_draw_call_3d_category source = RENDERER_DRAW_CALL_3D_OTHER;
            switch (attribution) {
            case Attribution::Room: source = RENDERER_DRAW_CALL_3D_ROOM; break;
            case Attribution::Terrain: source = RENDERER_DRAW_CALL_3D_TERRAIN; break;
            case Attribution::Model: source = RENDERER_DRAW_CALL_3D_OBJECT; break;
            case Attribution::Cockpit: source = RENDERER_DRAW_CALL_3D_COCKPIT; break;
            case Attribution::Gauge: source = RENDERER_DRAW_CALL_3D_GAUGE; break;
            case Attribution::Effect: source = RENDERER_DRAW_CALL_3D_EFFECT; break;
            default: break;
            }
            rend_RecordDrawCall(RENDERER_DRAW_CALL_3D,source);
        }
      }
      }
      if (again) {
          glQueryCounter(again_queries.back(),GL_TIMESTAMP);
          std::vector<GLuint64> times(again_queries.size());
          for (size_t i = 0; i < times.size(); ++i) glGetQueryObjectui64v(again_queries[i],GL_QUERY_RESULT,&times[i]);
          glDeleteQueries(GLsizei(again_queries.size()),again_queries.data());
          std::vector<double> took;
          for (size_t i = 1; i+1 < times.size(); ++i) took.push_back(double(times[i+1]-times[i])*1.e-6);
          std::sort(took.begin(),took.end());
          AutomatedCaptureLog("lit again frame=%d first=%.3f least=%.3f middle=%.3f",AutomatedCaptureFrameIndex(),
              double(times[1]-times[0])*1.e-6,took.front(),took[took.size()/2]);
      }
      if (depth_first) glDepthMask(GL_TRUE);
      // Image-space consumers and the remaining canvas adapter own their
      // texture policies. Scene samplers must not override those policies.
      glBindSampler(0,0); glBindSampler(1,0); glBindSampler(8,0);
      glDisable(GL_CLIP_DISTANCE0);
      if (volume_layer && !particle_phase) {
          if (particle_query) glQueryCounter(particle_query[1],GL_TIMESTAMP);
          PrepareVolumeComposite();
          glBindFramebuffer(GL_DRAW_FRAMEBUFFER,output.Handle()); glDrawBuffer(GL_COLOR_ATTACHMENT0);
          glViewport(raster.x,raster.y,raster.width,raster.height);
          glEnable(GL_SCISSOR_TEST);
          glScissor(volume_coverage.x,volume_coverage.y,volume_coverage.width,volume_coverage.height);
          if (output.Samples() >= 2) glEnable(GL_MULTISAMPLE);
          glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); glDisable(GL_CULL_FACE);
          if (stencil_repair) {
              // The composite already discards repair pixels. Mark only the
              // pixels it draws; repair consumes the unmarked complement.
              glEnable(GL_STENCIL_TEST); glStencilMask(0xff);
              const GLint clear=0; glClearBufferiv(GL_STENCIL,0,&clear);
              glStencilFunc(GL_ALWAYS,1,0xff); glStencilOp(GL_KEEP,GL_KEEP,GL_REPLACE);
          }
          glEnablei(GL_BLEND,0);
          glBlendFuncSeparatei(0,GL_ONE,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
          scene_volume_composite.Use();
          glUniform4f(scene_volume_rectangle,float(raster.x),float(raster.y),float(raster.width),float(raster.height));
          glUniform4f(scene_volume_extent,float(volume_width),float(volume_height),1.f/resolved_framebuffer.Width(),1.f/resolved_framebuffer.Height());
          glUniform4f(scene_volume_mapping,float(raster.width)/volume_width,float(raster.height)/volume_height,float(raster.x),float(raster.y));
          glUniform1i(scene_volume_edge,repair_edges);
          glUniform2i(scene_volume_depth_origin,depth_for_sampling == depth.texture ? raster.x : 0,depth_for_sampling == depth.texture ? raster.y : 0);
          glActiveTexture(GL_TEXTURE14); glBindTexture(GL_TEXTURE_2D,resolved_framebuffer.ColorTextureRaw());
          glBindSampler(14,scene_volume_sampler);
          glBindVertexArray(GL_GetFramebufferVAO()); glDrawArrays(GL_TRIANGLES,0,3);
          glBindSampler(14,0); glBindTexture(GL_TEXTURE_2D,0);
          rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
          scene_shader.Use(); glUniform4f(scene_uniforms.fragment_mapping,1,1,0,0);
          if (particle_query) glQueryCounter(particle_query[2],GL_TIMESTAMP);
      }
      }
      if (particle_query) glQueryCounter(particle_query[3],GL_TIMESTAMP);
      if (scene_uniforms.volume_edge_only >= 0) glUniform1i(scene_uniforms.volume_edge_only,0);
      if (stencil_repair) {
          glDisable(GL_STENCIL_TEST); glStencilMask(0xff);
          glStencilFunc(GL_ALWAYS,0,0xff); glStencilOp(GL_KEEP,GL_KEEP,GL_KEEP);
      }
      if (volume_layer) {
          glDisable(GL_SCISSOR_TEST);
          glScissor(inherited_scissor_box[0],inherited_scissor_box[1],inherited_scissor_box[2],inherited_scissor_box[3]);
      }
    }
    if (!costly_draws.empty()) {
        std::sort(costly_draws.begin(),costly_draws.end(),[](const CostlyDraw& a,const CostlyDraw& b) { return a.ms > b.ms; });
        double whole = 0; for (const auto& each : costly_draws) whole += each.ms;
        AutomatedCaptureLog("costly draws frame=%d view=%d target=%d draws=%u together ms=%.2f",AutomatedCaptureFrameIndex(),int(view.kind),int(target.role),unsigned(costly_draws.size()),whole);
        for (size_t i = 0; i < costly_draws.size() && i < 24; ++i) {
            const auto& each = costly_draws[i];
            const auto& item = visibility.surfaces[each.item];
            const auto& surface = *packets[each.item].binding;
            const float* record = records.data()+size_t(each.item)*(record_bytes/sizeof(float));
            const bool in_room = !item.model && !item.mesh && !item.terrain;
            const auto* room = in_room ? &presentation.data().rooms[item.room_index] : nullptr;
            AutomatedCaptureLog("costly draw ms=%.2f pass=%d program=%d phase=%d joined=%d %s room=%d polygon=%u corners=%u two_sided=%d kept=%.0f lights=%.0f specular=%.2f blend=%d alpha=%.2f cutoff=%.4f texture_alpha=%.0f corners_table=%u",
                each.ms,each.pass,each.program,each.phase,each.joined,item.model ? "model" : item.mesh ? "mesh" : item.terrain ? "terrain" : "room",
                room ? room->number : -1,unsigned(item.polygon_index),room ? unsigned(room->asset->geometry().polygons[item.polygon_index].corners.size()) : 0u,
                int(surface.two_sided),record[86],record[63],record[52],int(packets[each.item].policy.blend),surface.alpha,record[76],record[75],reinterpret_cast<const uint32_t*>(record)[94]);
        }
    }
    if (view.motion_composition == d3scene::View::MotionComposition::Stationary &&
        target.role == SceneOutputRole::SceneLayer && SceneSurfaceTargetEnabled()) {
        // A declared independent scene layer owns this rectangle's temporal
        // interpretation. Do not masquerade it as a dynamic gameplay object.
        const auto map_x = [&](int x) { return int(int64_t(x)*surface_records.width/output.Width()); };
        const auto map_y = [&](int y) { return int(int64_t(y)*surface_records.height/output.Height()); };
        const int left = map_x(raster.x), bottom = map_y(raster.y);
        surface_records.WriteStationaryRectangle({left,bottom,map_x(raster.x+raster.width)-left,map_y(raster.y+raster.height)-bottom});
        motion_vectors_dirty = true;
        check_scene_error("stationary layer motion");
        if (AutomatedCapturePending() && FindArg("-scene-auxiliary-replay-probe")) {
            const auto velocity_texture = surface_records.TextureForRead(output.Handle());
            const auto identity_texture = surface_records.ObjectIdTextureForRead(output.Handle());
            const size_t width = surface_records.ReadWidth(), height = surface_records.ReadHeight();
            std::vector<float> velocities(width*height*4); std::vector<GLuint> identities(width*height);
            GLint active,binding; glGetIntegerv(GL_ACTIVE_TEXTURE,&active); glActiveTexture(GL_TEXTURE0);
            glGetIntegerv(GL_TEXTURE_BINDING_2D,&binding);
            glBindTexture(GL_TEXTURE_2D,velocity_texture); glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_FLOAT,velocities.data());
            glBindTexture(GL_TEXTURE_2D,identity_texture); glGetTexImage(GL_TEXTURE_2D,0,GL_RED_INTEGER,GL_UNSIGNED_INT,identities.data());
            glBindTexture(GL_TEXTURE_2D,binding); glActiveTexture(active);
            const size_t x = size_t((raster.x+raster.width/2)*double(width)/output.Width());
            const size_t y = size_t((raster.y+raster.height/2)*double(height)/output.Height());
            if (x >= width || y >= height) Error("Stationary layer audit is outside its product");
            const size_t pixel = y*width+x;
            if (velocities[pixel*4] != 0 || velocities[pixel*4+1] != 0 || velocities[pixel*4+2] != 1 || identities[pixel] != 0)
                Error("Independent layer did not publish stationary motion without an object identity");
            AutomatedCaptureLog("scene stationary layer key=%llu sample=%u,%u valid=1 identity=0",
                static_cast<unsigned long long>(view.history_key),unsigned(x),unsigned(y));
            check_scene_error("stationary layer readback");
        }
    }
    if(display_oracle) {
        GLuint v[5]{}; glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT); glBindBuffer(GL_SHADER_STORAGE_BUFFER,display_oracle);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER,0,sizeof(v),v);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,4,GLuint(saved_oracle_slot)); glBindBuffer(GL_SHADER_STORAGE_BUFFER,GLuint(saved_oracle_buffer));
        glDeleteBuffers(1,&display_oracle);
        AutomatedCaptureLog("display fog oracle samples=%u hits=%u missed_repairs=%u error_excess=%u worst=%.8f",v[0],v[1],v[2],v[3],double(v[4])/16777216.0);
    }
    if (measure_passes) {
        glQueryCounter(pass_queries.back(),GL_TIMESTAMP);
        if (count_fragments && pass_query_index) {
            glEndQuery(GL_SAMPLES_PASSED); glEndQuery(fragments_shaded);
            for (size_t i = 0; i < pass_query_index; ++i) {
                GLuint64 samples = 0, shaded = 0;
                glGetQueryObjectui64v(fragment_queries[i*2],GL_QUERY_RESULT,&samples);
                glGetQueryObjectui64v(fragment_queries[i*2+1],GL_QUERY_RESULT,&shaded);
                AutomatedCaptureLog("scene pass fragments kind=%d shaded=%llu samples=%llu area=%lld",int(passes[i].kind),
                    static_cast<unsigned long long>(shaded),static_cast<unsigned long long>(samples),
                    static_cast<long long>(raster.width)*raster.height);
            }
            glDeleteQueries(static_cast<GLsizei>(fragment_queries.size()),fragment_queries.data());
        }
        for (auto& queries : particle_queries) {
            GLuint64 times[4]{};
            for (int i=0;i<4;++i) glGetQueryObjectui64v(queries[i],GL_QUERY_RESULT,&times[i]);
            AutomatedCaptureLog("scene particles GPU shade=%.6f composite=%.6f repair=%.6f",
                double(times[1]-times[0])*1.e-6,double(times[2]-times[1])*1.e-6,double(times[3]-times[2])*1.e-6);
            glDeleteQueries(4,queries.data());
        }
        if (field_queries[0]) {
            GLuint64 begin = 0,tiles = 0,end = 0;
            glGetQueryObjectui64v(field_queries[0],GL_QUERY_RESULT,&begin);
            glGetQueryObjectui64v(field_queries[1],GL_QUERY_RESULT,&tiles);
            glGetQueryObjectui64v(field_queries[2],GL_QUERY_RESULT,&end);
            AutomatedCaptureLog("scene fog field GPU ms=%.6f",double(end-begin)*1.e-6);
            AutomatedCaptureLog("scene fog tiles GPU ms=%.6f integration=%.6f",double(tiles-begin)*1.e-6,double(end-tiles)*1.e-6);
            glDeleteQueries(3,field_queries);
        }
        uint64_t geometry_bytes = 0;
        for (uint32_t page = 0; page < scene_geometry_allocator.pageCount(); ++page)
            geometry_bytes += uint64_t(scene_geometry_allocator.capacity(page))*sizeof(SceneVertex);
        AutomatedCaptureLog("scene geometry pages=%u bytes=%llu",unsigned(scene_geometry_pages.size()),
            static_cast<unsigned long long>(geometry_bytes));
        GLuint64 previous = 0;
        glGetQueryObjectui64v(pass_queries[0],GL_QUERY_RESULT,&previous);
        for (size_t i = 0; i < passes.size(); ++i) {
            GLuint64 current = 0;
            glGetQueryObjectui64v(pass_queries[i+1],GL_QUERY_RESULT,&current);
            AutomatedCaptureLog("scene pass GPU kind=%d items=%u ms=%.6f",int(passes[i].kind),
                passes[i].end-passes[i].begin,double(current-previous)*1.e-6);
            previous = current;
        }
        glDeleteQueries(static_cast<GLsizei>(pass_queries.size()),pass_queries.data());
    }
    glDepthMask(GL_TRUE); glEnable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    // A view owns its raster rectangle only during execution. The surrounding
    // canvas may continue drawing without another legacy StartFrame call.
    glViewport(inherited_viewport[0],inherited_viewport[1],inherited_viewport[2],inherited_viewport[3]);
    if (target.coverage.width) {
        glScissor(inherited_scissor_box[0],inherited_scissor_box[1],inherited_scissor_box[2],inherited_scissor_box[3]);
        glDisable(GL_SCISSOR_TEST);
    }
    if (visible_color.width) {
        // The clip belongs to this view's color passes; resolves, reductions
        // and later canvases must never inherit it.
        glScissor(visible_color_restore[0],visible_color_restore[1],visible_color_restore[2],visible_color_restore[3]);
        glDisable(GL_SCISSOR_TEST);
    }
    if (inherited_scissor) glEnable(GL_SCISSOR_TEST);
    output.MarkColorDirty();
    if (writes_target_depth) output.MarkDepthDirty();
    if (writes_protection) {
        post_protection_mask_dirty = true;
        post_protection_mask.resolve_valid = false;
    }
    ShaderProgram::ClearBinding();
    // The remaining canvas adapter maintains its own texture binding cache.
    // Invalidate that cache rather than lying about scene-owned GL names.
    ClearBoundTextures();
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    rend_RestoreLegacy();
    if (writes_target_depth && target.role != SceneOutputRole::Image) rend_NotifyDepthBufferWrite();
    target.history.commit(history);
    // Broad-phase geometry inspection is NOT gameplay visibility. Do not mark
    // every submitted room explored merely because it was depth-tested.
    d3scene::VisibilityReport result;
    result.frame_sequence=presentation.data().sequence;
    result.scene_lifetime=presentation.data().scene_lifetime;
    result.view_history_key=view.history_key;
    return result;
}
