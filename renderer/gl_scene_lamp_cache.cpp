// Descent 3MASTERED - GPL-3.0-or-later
//
// The light of the level's lamps, kept on the mine's own surfaces.
//
// A lamp stays where it is, and so do the walls it lights and the walls that
// stand in its way. What it gives a point of a wall is therefore the same in
// every frame, and working it out again for every pixel of every frame is
// most of what a room lit by its lamps costs. Here it is worked out once, as
// each lamp first comes within reach of the watcher, and set down on the
// surfaces themselves: every face of every room owns a patch of a sheet, at
// so many texels to a unit of the world, and a lamp's light is added into
// the patches of the faces it reaches. A frame then reads one texel of that
// sheet where it would have gone over a face's lamps and their maps.
//
// The sum is the same one the receiving shader makes for a pixel: the same
// falloff with distance and with the angle a surface is met at, the same
// soft-edged shadow, asked of a map drawn from the lamp. It differs in three
// ways. The map is the lamp's own, drawn for the purpose with the mine alone
// in it, so that every lamp is shadowed and not only those nearest the
// watcher. What moves is not in it: a robot, a door or the ship casts no
// shadow of a lamp's light onto a wall here, though each is still lit and
// shadowed by the lamps as before, pixel by pixel. And the light is as fine
// as the sheet's texels, where the other is as fine as the screen's.
//
// A patch holds the face's plane. Texels whose centres lie on the face, and
// those its edges pass through, hold the light at a point of the face; the
// rest hold nothing and are marked so, and a read between texels counts only
// those that hold something. A face's patch can therefore stand against its
// neighbour's with nothing bled between them and nothing dark at its edge.
#include "gl_local.h"
#include "SceneLighting.h"
#include "gameloop.h"
#include "args.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

extern int Last_texel_unit_set;

namespace {
float CacheSetting(const char* name,float fallback,float low,float high) {
    const int at = FindArg(const_cast<char*>(name));
    return at && at+1 < MAX_ARGS ? std::max(low,std::min(float(std::atof(GameArgs[at+1])),high)) : fallback;
}
// Points of a unit disc along a spiral: the count, then the points.
std::string Disc(const std::string& name,int count,bool search) {
    std::string text = "#define "+name+" "+std::to_string(count)+"\n#define "+name+"_POINTS ";
    for (int i = 0; i < count; ++i) {
        const float radius = search ? float(i)/count : std::sqrt((i+.5f)/count), angle = i*2.39996323f;
        char point[96];
        snprintf(point,sizeof(point),"%svec3(%.6f,%.6f,%.6f)",i ? "," : "",radius*std::cos(angle),radius*std::sin(angle),radius);
        text += point;
    }
    return text+"\n";
}
d3scene::Vec3 Minus(d3scene::Vec3 a,d3scene::Vec3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
float Dot(d3scene::Vec3 a,d3scene::Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
d3scene::Vec3 Cross(d3scene::Vec3 a,d3scene::Vec3 b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
void Enable(GLenum state,GLboolean on) { if (on) glEnable(state); else glDisable(state); }
}

std::string GL4Renderer::SceneLightGatherDefinitions(int search,int taps) {
    return "#extension GL_ARB_gpu_shader5 : require\n#define SCENE_SHADOW_RECEIVER 1\n#define SCENE_SHADOW_NEAR "+
        std::to_string(SceneShadowNear)+"\n#define SCENE_SHADOW_SPREAD "+std::to_string(SceneShadowSpread)+
        "\n#define SCENE_SHADOW_EMBEDDED 0.1\n#define SCENE_SHADOW_BIAS_TEXELS 4.0\n"
        "#define SCENE_SHADOW_SOFT_BIAS_TEXELS 2.0\n#define SCENE_SHADOW_CONE "+std::to_string(SceneShadowCone)+"\n#define SCENE_SHADOW_SLACK "+std::to_string(SceneShadowSlack)+"\n"+
        "#define SCENE_MOVER_TRIAL "+std::to_string(FindArg(const_cast<char*>("-mover-trial")) ? std::atoi(GameArgs[FindArg(const_cast<char*>("-mover-trial"))+1]) : 0)+"\n"+
        "#define SCENE_MOVER_GRID_X "+std::to_string(SceneMoverGridX)+"\n#define SCENE_MOVER_GRID_Y "+std::to_string(SceneMoverGridY)+
        "\n#define SCENE_MOVER_GRID_Z "+std::to_string(SceneMoverGridZ)+"\n#define SCENE_MOVER_COVER 0\n"+
        Disc("SCENE_SHADOW_SEARCH",search,true)+Disc("SCENE_SHADOW_TAPS",taps,false)+
        Disc("SCENE_SHADOW_SEARCH_FEW",4,true)+Disc("SCENE_SHADOW_TAPS_FEW",4,false)+
        // Every emitter is asked in full here, however little it gives: what is
        // under half a display step shown straight is several as the lamps are shown.
        SceneLightResponseDefinitions()+
        "#define SCENE_SHADOW_UNSEEN .00005\n#define SCENE_LAMP_UNSEEN .00005\n#define SCENE_SHADOW_DIM 0.0\n#define SCENE_SHADOW_MID 0.0\n#define SCENE_SHADOW_DEBUG 0\n#define SCENE_SHADING_DEBUG 0\n"
        "#define SCENE_HIGHLIGHTS 0\n#define SCENE_UNLIT_PASS 0\n";
}
std::string GL4Renderer::SceneShadowDisc(const std::string& name,int count,bool search) { return Disc(name,count,search); }

// A trial within a trial: with the lamps lighting, their light on the mine's
// own surfaces is kept rather than worked out for every pixel.
bool GL4Renderer::SceneLampCacheRequested() const {
    return OpenGL_preferred_state.lamp_lighting && OpenGL_preferred_state.lamp_cache && SceneShadowsRequested();
}

void GL4Renderer::DestroySceneLampCache() {
    scene_lamp_bake_program.Destroy();
    if (scene_lamp_cache_texture) glDeleteTextures(1,&scene_lamp_cache_texture);
    if (scene_lamp_faces_texture) glDeleteTextures(1,&scene_lamp_faces_texture);
    if (scene_lamp_faces_buffer) glDeleteBuffers(1,&scene_lamp_faces_buffer);
    if (scene_lamp_lights_texture) glDeleteTextures(1,&scene_lamp_lights_texture);
    if (scene_lamp_lights_buffer) glDeleteBuffers(1,&scene_lamp_lights_buffer);
    if (scene_lamp_draw_buffer) glDeleteBuffers(1,&scene_lamp_draw_buffer);
    if (scene_lamp_map_texture) glDeleteTextures(1,&scene_lamp_map_texture);
    if (scene_lamp_stencil) glDeleteRenderbuffers(1,&scene_lamp_stencil);
    if (scene_lamp_framebuffers[0]) glDeleteFramebuffers(2,scene_lamp_framebuffers);
    scene_lamp_cache_texture = scene_lamp_faces_texture = scene_lamp_faces_buffer = scene_lamp_lights_texture = 0;
    scene_lamp_lights_buffer = scene_lamp_draw_buffer = scene_lamp_map_texture = scene_lamp_stencil = 0;
    scene_lamp_framebuffers[0] = scene_lamp_framebuffers[1] = 0;
    scene_lamp_cache_rooms.clear(); scene_lamp_cache_lamps.clear(); scene_lamp_cache_scenery.clear(); scene_lamp_cache_departed.clear();
    scene_lamp_cache_lifetime = 0; scene_lamp_cache_sequence = UINT64_MAX; scene_lamp_cache_state = 0;
    scene_lamp_cache_layers = scene_lamp_cache_side = scene_lamp_map_side = 0;
    scene_lamp_cache_ready = false;
    DestroySceneLampBounce();
}

void GL4Renderer::BindSceneLampCache() {
    if (!scene_lamp_cache_texture) return;
    glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit);
    glBindSampler(SceneLampCacheUnit,0);
    glBindTexture(GL_TEXTURE_2D_ARRAY,scene_lamp_cache_texture);
    glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+1);
    glBindSampler(SceneLampCacheUnit+1,0);
    glBindTexture(GL_TEXTURE_BUFFER,scene_lamp_faces_texture);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
}

// The record a room's faces start at in the table of patches, plus one; nothing for a room that has none.
uint32_t GL4Renderer::SceneLampCacheTable(int32_t room) const {
    if (!scene_lamp_cache_ready || room < 0 || size_t(room) >= scene_lamp_cache_rooms.size()) return 0;
    const auto& held = scene_lamp_cache_rooms[size_t(room)];
    return held.laid ? held.first+1 : 0;
}

// Gives every face of every room its patch. A face's patch lies in the
// face's own plane, along its longest edge, with a texel to spare all round.
bool GL4Renderer::LayoutSceneLampCache(const d3scene::FrameData& data) {
    static const float stated = CacheSetting("-lamp-cache-density",2,.25f,32);
    static const float budget = CacheSetting("-lamp-cache-megabytes",512,16,8192);
    GLint largest = 0, most_layers = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE,&largest); glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS,&most_layers);
    const int side = std::min(2048,int(largest));
    using Patch = SceneLampPatch;
    auto& patches = scene_lamp_patches;
    auto& records = scene_lamp_face_records;
    // What the faces give one another is laid out over these patches, and anew with them.
    scene_lamp_bounce.laid = scene_lamp_bounce.tried = false;
    float density = stated;
    int layers = 0;
    uint64_t texels = 0;
    double area = 0;
    size_t rooms = 0;
    for (int attempt = 0; attempt < 6; ++attempt) {
        patches.clear(); texels = 0; area = 0; rooms = 0;
        uint32_t record = 0;
        scene_lamp_cache_rooms.clear();
        for (size_t r = 0; r < data.rooms.size(); ++r) {
            const auto& room = data.rooms[r];
            if (!room.asset || room.number < 0) continue;
            if (scene_lamp_cache_rooms.size() <= size_t(room.number)) scene_lamp_cache_rooms.resize(size_t(room.number)+1);
            auto& held = scene_lamp_cache_rooms[size_t(room.number)];
            const auto& geometry = room.asset->geometry();
            held = {}; held.asset = room.asset->id(); held.first = record; held.count = uint32_t(geometry.polygons.size());
            record += held.count*SceneLampFaceRecords;
            // What is outdoors keeps its baked light, and takes none of the lamps'.
            if (room.exterior) continue;
            held.laid = true; ++rooms;
            for (size_t p = 0; p < geometry.polygons.size(); ++p) {
                const auto& polygon = geometry.polygons[p];
                if (polygon.corners.size() < 3 || p >= room.surfaces.size() || !room.surfaces[p].draw_surface || room.surfaces[p].two_sided) continue;
                const float length = std::sqrt(Dot(polygon.normal,polygon.normal));
                if (!(length > 1.e-6f)) continue;
                const d3scene::Vec3 normal{polygon.normal.x/length,polygon.normal.y/length,polygon.normal.z/length};
                const auto corner = [&](size_t i) { return geometry.vertices[polygon.corners[i%polygon.corners.size()].vertex]; };
                d3scene::Vec3 across{}; float longest = 0;
                for (size_t i = 0; i < polygon.corners.size(); ++i) {
                    auto edge = Minus(corner(i+1),corner(i));
                    const float off = Dot(edge,normal);
                    edge = {edge.x-normal.x*off,edge.y-normal.y*off,edge.z-normal.z*off};
                    const float square = Dot(edge,edge);
                    if (square > longest) { longest = square; across = edge; }
                }
                if (!(longest > 1.e-8f)) continue;
                const float edge = std::sqrt(longest);
                across = {across.x/edge,across.y/edge,across.z/edge};
                const auto up = Cross(normal,across);
                const auto origin = corner(0);
                float low_u = 0, high_u = 0, low_v = 0, high_v = 0;
                for (size_t i = 1; i < polygon.corners.size(); ++i) {
                    const auto from = Minus(corner(i),origin);
                    const float u = Dot(from,across), v = Dot(from,up);
                    low_u = std::min(low_u,u); high_u = std::max(high_u,u); low_v = std::min(low_v,v); high_v = std::max(high_v,v);
                }
                const float wide = high_u-low_u, tall = high_v-low_v;
                if (!(wide > 1.e-4f) || !(tall > 1.e-4f)) continue;
                // A narrow face is given two texels across at the least, and
                // no face more than a sheet holds.
                const auto scale = [&](float extent) {
                    return std::min(std::max(density,std::min(2/extent,64.f)),float(side-2)/extent);
                };
                const float scale_u = scale(wide), scale_v = scale(tall);
                const int width = std::min(side,int(std::ceil(wide*scale_u))+2), height = std::min(side,int(std::ceil(tall*scale_v))+2);
                patches.push_back({uint32_t(room.number),uint32_t(p),width,height,origin,across,up,low_u,low_v,wide,tall,scale_u,scale_v});
                texels += uint64_t(width)*uint64_t(height); area += double(wide)*tall;
            }
        }
        records.assign(size_t(record)*4,0.f);
        for (size_t i = 0; i < records.size(); i += SceneLampFaceRecords*4) records[i+3] = -1;
        // Shelves: a room's patches tallest first, each row as tall as its first.
        size_t from = 0;
        int layer = 0, x = 0, y = 0, shelf = 0;
        while (from < patches.size()) {
            size_t to = from;
            while (to < patches.size() && patches[to].room == patches[from].room) ++to;
            std::stable_sort(patches.begin()+from,patches.begin()+to,[](const Patch& a,const Patch& b) { return a.height > b.height; });
            auto& held = scene_lamp_cache_rooms[patches[from].room];
            for (size_t i = from; i < to; ++i) {
                const auto& patch = patches[i];
                if (x+patch.width > side) { x = 0; y += shelf; shelf = 0; }
                if (y+patch.height > side) { ++layer; x = y = shelf = 0; }
                shelf = std::max(shelf,patch.height);
                if (i == from) held.layer_low = layer;
                held.layer_high = layer;
                float* const out = records.data()+(size_t(held.first)+size_t(patch.polygon)*SceneLampFaceRecords)*4;
                // A point's place in the sheet, as a share of its side: the
                // patch's corner, a texel in, and what the face leaves of its
                // last texel shared between its two ends.
                const float spare_u = float(patch.width-2)-patch.wide*patch.scale_u, spare_v = float(patch.height-2)-patch.tall*patch.scale_v;
                out[0] = patch.origin.x; out[1] = patch.origin.y; out[2] = patch.origin.z; out[3] = float(layer);
                out[4] = patch.across.x*patch.scale_u/side; out[5] = patch.across.y*patch.scale_u/side; out[6] = patch.across.z*patch.scale_u/side;
                out[7] = (float(x)+1+.5f*spare_u-patch.low_u*patch.scale_u)/side;
                out[8] = patch.up.x*patch.scale_v/side; out[9] = patch.up.y*patch.scale_v/side; out[10] = patch.up.z*patch.scale_v/side;
                out[11] = (float(y)+1+.5f*spare_v-patch.low_v*patch.scale_v)/side;
                x += patch.width;
            }
            from = to;
        }
        layers = patches.empty() ? 0 : layer+1;
        const double megabytes = double(layers)*side*side*8/1048576.;
        if (megabytes <= budget && layers <= most_layers) break;
        // Too much for what is allowed: coarser, by the share it was over.
        density *= float(std::sqrt(std::min(budget/megabytes,double(most_layers)/std::max(1,layers)))*.95);
    }
    if (!layers) { scene_lamp_cache_rooms.clear(); return false; }

    if (scene_lamp_cache_texture && (layers != scene_lamp_cache_layers || side != scene_lamp_cache_side)) {
        glDeleteTextures(1,&scene_lamp_cache_texture); scene_lamp_cache_texture = 0;
    }
    scene_lamp_cache_layers = layers; scene_lamp_cache_side = side;
    if (!scene_lamp_cache_texture) {
        glGenTextures(1,&scene_lamp_cache_texture);
        glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit); glBindSampler(SceneLampCacheUnit,0);
        glBindTexture(GL_TEXTURE_2D_ARRAY,scene_lamp_cache_texture);
        glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA16F,side,side,layers,0,GL_RGBA,GL_HALF_FLOAT,nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    }
    if (!scene_lamp_faces_buffer) {
        glGenBuffers(1,&scene_lamp_faces_buffer); glGenTextures(1,&scene_lamp_faces_texture);
        glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+1); glBindSampler(SceneLampCacheUnit+1,0);
        glBindTexture(GL_TEXTURE_BUFFER,scene_lamp_faces_texture);
        glBindBuffer(GL_TEXTURE_BUFFER,scene_lamp_faces_buffer);
        glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,scene_lamp_faces_buffer);
    }
    glBindBuffer(GL_TEXTURE_BUFFER,scene_lamp_faces_buffer);
    glBufferData(GL_TEXTURE_BUFFER,records.size()*sizeof(float),records.data(),GL_STATIC_DRAW);
    glBindBuffer(GL_TEXTURE_BUFFER,0);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    if (!scene_lamp_stencil) glGenRenderbuffers(1,&scene_lamp_stencil);
    glBindRenderbuffer(GL_RENDERBUFFER,scene_lamp_stencil);
    glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH24_STENCIL8,side,side);
    glBindRenderbuffer(GL_RENDERBUFFER,0);
    if (!scene_lamp_framebuffers[0]) glGenFramebuffers(2,scene_lamp_framebuffers);
    AutomatedCaptureLog("lamp cache layout rooms=%u faces=%u area=%.0f texels=%llu sheets=%d side=%d density=%.2f (asked %.2f) megabytes=%.0f",
        unsigned(rooms),unsigned(patches.size()),area,static_cast<unsigned long long>(texels),layers,side,density,stated,
        double(layers)*side*side*8/1048576.);
    return true;
}

void GL4Renderer::PrepareSceneLampBakeProgram() {
    if (scene_lamp_bake_program.Settled()) return;
    static const int search = int(CacheSetting("-lamp-cache-search",12,4,64)), taps = int(CacheSetting("-lamp-cache-taps",24,4,64));
    static const int turns = int(CacheSetting("-lamp-cache-turns",2,1,8));
    std::string fragment = SceneLightingSource();
    fragment.insert(fragment.find('\n')+1,SceneLightGatherDefinitions(search,taps)+
        "#define SCENE_BOUNCE 0\n#define SCENE_LAMP_BAKE 1\n"
        "#define SCENE_LAMP_TURNS "+std::to_string(turns)+"\n");
    fragment += R"GLSL(
uniform int lamp_record;    // the lamp's place in the table handed over with it
uniform int lamp_marking;   // 1 while the faces' own texels are marked, before any lamp
uniform float lamp_scale;   // what the lamp's light is multiplied by: less than nothing takes it out again
in vec3 lamp_world, lamp_normal, lamp_shading;
layout(location=0) out vec4 lamp_light;
void main() {
    if (lamp_marking == 1) { lamp_light = vec4(0.0,0.0,0.0,1.0); return; }
    scene_shadow_normal = lamp_normal*inversesqrt(max(dot(lamp_normal,lamp_normal),1.e-30));
    float carried = dot(lamp_shading,lamp_shading);
    scene_shading_normal = carried > 1.e-12 && scene_light_faceted == 0.0 ? lamp_shading*inversesqrt(carried) : scene_shadow_normal;
    if (dot(scene_shading_normal,scene_shadow_normal) < 0.0) scene_shading_normal = -scene_shading_normal;
    scene_shadow_position = lamp_world;
    scene_shadow_side = float(textureSize(scene_shadow_maps,0).x);
    vec3 incident;
    vec4 position_radius, color_falloff, traits;
    float attenuation = sceneEmitterAttenuation(lamp_record,lamp_world,incident,position_radius,color_falloff,traits);
    vec3 sum = vec3(0.0);
    if (attenuation != 0.0) {
        attenuation *= sceneEmitterFacing(position_radius,traits);
        if (attenuation > 0.0) {
            // The pattern of directions is turned from texel to texel, and a
            // texel is asked at more than one turn: what a read between
            // texels then blends is already even.
            float turn = fract(52.9829189*fract(dot(gl_FragCoord.xy,vec2(.06711056,.00583715))));
            float visible = 0.0;
            for (int i = 0; i < SCENE_LAMP_TURNS; ++i) {
                float angle = 6.2831853*(turn+float(i)/float(SCENE_LAMP_TURNS));
                scene_shadow_spin = vec4(cos(angle),sin(angle),-sin(angle),cos(angle));
                visible += sceneEmitterVisibility(position_radius,traits,1.0);
            }
            sum = color_falloff.rgb*(attenuation*visible/float(SCENE_LAMP_TURNS));
        }
    }
    lamp_light = vec4(sum*lamp_scale,0.0);
}
)GLSL";
    if (!scene_lamp_bake_program.AttachSource(R"GLSL(#version 330 core
layout(location=0) in vec3 position;
layout(location=4) in vec3 normal;
layout(location=7) in uint polygon;
layout(location=8) in vec3 shading_normal;
uniform samplerBuffer lamp_faces;
uniform int lamp_table;     // the record this room's faces start at
uniform float lamp_sheet;   // the sheet being drawn into
out vec3 lamp_world, lamp_normal, lamp_shading;
void main() {
    int record = lamp_table+int(polygon)*4;
    vec4 origin = texelFetch(lamp_faces,record), across = texelFetch(lamp_faces,record+1), up = texelFetch(lamp_faces,record+2);
    lamp_world = position; lamp_normal = normal; lamp_shading = shading_normal;
    vec3 from = position-origin.xyz;
    vec2 at = vec2(dot(from,across.xyz)+across.w,dot(from,up.xyz)+up.w);
    // A face of some other sheet, or of none, is put where nothing is drawn.
    gl_Position = origin.w == lamp_sheet ? vec4(at*2.0-1.0,0.0,1.0) : vec4(2.0,2.0,2.0,1.0);
})GLSL",fragment.c_str())) return;
    const GLuint handle = scene_lamp_bake_program.Handle();
    const GLuint draw = glGetUniformBlockIndex(handle,"SceneDrawBlock"), view = glGetUniformBlockIndex(handle,"SceneViewBlock");
    if (draw != GL_INVALID_INDEX) glUniformBlockBinding(handle,draw,SceneLampDrawBinding);
    // Nothing a lamp's light is worked out from reads the view; whatever the block holds will do.
    if (view != GL_INVALID_INDEX) glUniformBlockBinding(handle,view,8);
    scene_lamp_uniforms.record = scene_lamp_bake_program.FindUniform("lamp_record");
    scene_lamp_uniforms.marking = scene_lamp_bake_program.FindUniform("lamp_marking");
    scene_lamp_uniforms.scale = scene_lamp_bake_program.FindUniform("lamp_scale");
    scene_lamp_uniforms.table = scene_lamp_bake_program.FindUniform("lamp_table");
    scene_lamp_uniforms.sheet = scene_lamp_bake_program.FindUniform("lamp_sheet");
    scene_lamp_uniforms.softness = scene_lamp_bake_program.FindUniform("scene_shadow_softness");
    scene_lamp_uniforms.facing = scene_lamp_bake_program.FindUniform("scene_light_facing");
    scene_lamp_uniforms.faceted = scene_lamp_bake_program.FindUniform("scene_light_faceted");
    scene_lamp_bake_program.Use();
    glUniform1i(scene_lamp_bake_program.FindUniform("lamp_faces"),SceneLampCacheUnit+1);
    glUniform1i(scene_lamp_bake_program.FindUniform("scene_lights"),SceneLampCacheUnit+2);
    glUniform1i(scene_lamp_bake_program.FindUniform("scene_shadow_maps"),SceneLampCacheUnit+3);
    glUniform1i(scene_lamp_bake_program.FindUniform("scene_shadow_depths"),SceneLampCacheUnit+4);
    glUniform1f(scene_lamp_bake_program.FindUniform("scene_lamps_off"),0);
    glUniform1f(scene_lamp_bake_program.FindUniform("scene_lamps_kept"),0);
    // Named by the shared text, though nothing here reads what is kept.
    glUniform1i(scene_lamp_bake_program.FindUniform("scene_lamp_cache"),SceneLampCacheUnit);
    glUniform1i(scene_lamp_bake_program.FindUniform("scene_lamp_faces"),SceneLampCacheUnit+1);
    glUniform1i(scene_lamp_bake_program.FindUniform("scene_lamp_bounce"),SceneLampBounceUnit);
    // Every face it draws is one of the mine's own: sealed, and indoors.
    if (!scene_lamp_draw_buffer) {
        std::vector<float> block(100,0.f);
        block[87] = 1;
        glGenBuffers(1,&scene_lamp_draw_buffer);
        glBindBuffer(GL_UNIFORM_BUFFER,scene_lamp_draw_buffer);
        glBufferData(GL_UNIFORM_BUFFER,block.size()*sizeof(float),block.data(),GL_STATIC_DRAW);
        glBindBuffer(GL_UNIFORM_BUFFER,0);
    }
}

// Once a frame, before the first view that reads the kept light. Lays the
// patches out when the level is new, with the light of every lamp in reach;
// adds the light of those that come within reach later, the nearest first and
// a few a frame; takes out again the light of a lamp that has gone out; and
// where a piece of the level's fixed furnishing has come, gone or been moved,
// takes the light of each lamp about it out as it was and puts it back as it
// now falls. That too is a few lamps a frame, each of them wholly in one, so
// that no surface is ever seen without a lamp's light or with it twice over.
void GL4Renderer::UpdateSceneLampCache(const d3scene::Presentation& frame) {
    const auto& data = frame.data();
    if (scene_lamp_cache_sequence == data.sequence && scene_lamp_cache_frame_lifetime == data.scene_lifetime) return;
    scene_lamp_cache_sequence = data.sequence; scene_lamp_cache_frame_lifetime = data.scene_lifetime;
    if (!SceneLampCacheRequested() || !data.has_shadow_focus || data.lighting_quality != d3scene::LightingQuality::Pixel ||
        !scene_shadow_texture) { scene_lamp_cache_ready = scene_lamp_cache_whole = false; return; }
    const auto clock = [] { return std::chrono::steady_clock::now(); };
    const auto started = clock();

    // The level's lamps close the table.
    size_t first_lamp = data.lights.size();
    while (first_lamp > 0 && data.lights[first_lamp-1].area > 0) --first_lamp;
    // A level's patches are laid out once, and again should a room be rebuilt.
    bool laid = scene_lamp_cache_lifetime == data.scene_lifetime && scene_lamp_cache_texture != 0;
    for (size_t r = 0; laid && r < data.rooms.size(); ++r) {
        const auto& room = data.rooms[r];
        if (!room.asset || room.number < 0) continue;
        laid = size_t(room.number) < scene_lamp_cache_rooms.size() && scene_lamp_cache_rooms[size_t(room.number)].asset == room.asset->id() &&
            scene_lamp_cache_rooms[size_t(room.number)].laid == !room.exterior;
    }
    static const int map_side = int(CacheSetting("-lamp-cache-map",1024,128,4096));
    // What the kept light was worked out under. Anything else, and it is worked out again.
    const float softness = SceneShadowSoftness(), facing = SceneLightFacing(), faceted = OpenGL_preferred_state.light_smoothing ? 0.f : 1.f;
    // Where what moves throws its shadows apart, a door that has stood shut is kept as shut.
    const bool rests = SceneMoverShadowsRequested();
    if (rests) UpdateSceneDoorRests(frame);
    uint64_t state = 1469598103934665603ull;
    for (const float part : {softness,facing,faceted,float(data.lamp_epoch),float(map_side),rests ? 1.f : 0.f}) {
        uint32_t bits; std::memcpy(&bits,&part,sizeof(bits));
        state = (state^bits)*1099511628211ull;
    }
    bool fresh = false;
    if (!laid) {
        scene_lamp_cache_ready = false;
        if (first_lamp == data.lights.size()) return;   // no lamp in reach yet: nothing to lay out for
        if (!LayoutSceneLampCache(data)) return;
        scene_lamp_cache_lifetime = data.scene_lifetime;
        fresh = true;
    }
    // For a check: at a stated frame of a capture, all of it anew. The image must be what adding and taking out had come to.
    static const int anew = int(CacheSetting("-lamp-cache-anew-at",0,0,100000));
    if (anew && AutomatedCaptureFrameIndex() == anew) scene_lamp_cache_state = 0;
    if (fresh || state != scene_lamp_cache_state) {
        scene_lamp_cache_state = state; scene_lamp_cache_lamps.clear(); scene_lamp_cache_scenery.clear(); scene_lamp_cache_departed.clear(); fresh = true;
        for (auto& room : scene_lamp_cache_rooms) { room.solids.clear(); room.changes = 0; }
    }
    auto& lamps = scene_lamp_cache_lamps;

    // The level's fixed furnishing, as it stands now; and where it differs from what the kept light last saw.
    struct Piece { uint64_t identity, sum; d3scene::Bounds bounds; uint32_t instance; int32_t rest = -1; };
    static thread_local std::vector<Piece> scenery;
    static thread_local std::vector<d3scene::Bounds> changed;
    scenery.clear(); changed.clear();
    // Inspection: no furnishing at all, or none from a stated frame of a capture on.
    static const bool never = FindArg("-lamp-cache-rooms-only") != 0;
    static const int until = int(CacheSetting("-lamp-cache-furnishing-until",0,0,100000));
    const bool bare = never || (until && AutomatedCaptureFrameIndex() >= until);
    for (size_t i = 0; i < data.model_instances.size() && !bare; ++i) {
        const auto& instance = data.model_instances[i];
        if (!instance.visible || instance.collection || !instance.model_count || !instance.has_render_bounds || !instance.has_owner) continue;
        const auto* owner = frame.objectIndices().find(instance.owner);
        if (!owner || !data.objects[owner->second].scenery) continue;
        uint64_t sum = 1469598103934665603ull;
        const auto& t = instance.current;
        for (const float part : {t.position.x,t.position.y,t.position.z,t.right.x,t.right.y,t.right.z,t.up.x,t.up.y,t.up.z,
            t.forward.x,t.forward.y,t.forward.z}) {
            uint32_t bits; std::memcpy(&bits,&part,sizeof(bits));
            sum = (sum^bits)*1099511628211ull;
        }
        scenery.push_back({instance.identity,sum,instance.render_bounds,uint32_t(i)});
    }
    // And every door that has been seen to stand shut, as it stood then, however it stands now.
    if (rests && !bare) for (size_t d = 0; d < scene_door_rests.size(); ++d) {
        const auto& rest = scene_door_rests[d];
        if (rest.instance == UINT32_MAX || rest.poses.empty()) continue;
        scenery.push_back({rest.identity,rest.sum,rest.bounds,rest.instance,int32_t(d)});
    }
    const auto before = [](uint64_t a,bool a_rest,uint64_t b,bool b_rest) { return a < b || (a == b && a_rest < b_rest); };
    std::sort(scenery.begin(),scenery.end(),[&](const Piece& a,const Piece& b) { return before(a.identity,a.rest >= 0,b.identity,b.rest >= 0); });
    // held and scenery then name the same pieces in the same order.
    auto& held = scene_lamp_cache_scenery;
    auto& departed = scene_lamp_cache_departed;
    auto& version = scene_lamp_cache_version;
    bool same = !fresh && held.size() == scenery.size();
    for (size_t i = 0; same && i < held.size(); ++i)
        same = held[i].identity == scenery[i].identity && held[i].sum == scenery[i].sum && held[i].rest == (scenery[i].rest >= 0);
    if (!same) {
        ++version;
        static thread_local std::vector<SceneLampCacheScenery> now;
        now.clear();
        size_t a = 0;
        const auto leave = [&](SceneLampCacheScenery& piece) {
            changed.push_back(piece.bounds); piece.died = version;
            // One that never came to throw a shadow is in no lamp's light.
            if (piece.read) departed.push_back(std::move(piece));
        };
        for (const auto& piece : scenery) {
            while (a < held.size() && before(held[a].identity,held[a].rest,piece.identity,piece.rest >= 0)) leave(held[a++]);
            const bool known = a < held.size() && held[a].identity == piece.identity && held[a].rest == (piece.rest >= 0);
            if (known && held[a].sum == piece.sum) { now.push_back(std::move(held[a++])); continue; }
            if (known) leave(held[a++]);
            SceneLampCacheScenery come;
            come.identity = piece.identity; come.sum = piece.sum; come.bounds = piece.bounds; come.rest = piece.rest >= 0; come.born = version;
            changed.push_back(piece.bounds);
            now.push_back(std::move(come));
        }
        while (a < held.size()) leave(held[a++]);
        held.swap(now);
        if (fresh) { changed.clear(); departed.clear(); }
    }
    const auto touches = [](const d3scene::Light& light,const d3scene::Bounds& b) {
        const float at[3] = {light.position.x,light.position.y,light.position.z};
        const float low[3] = {b.minimum.x,b.minimum.y,b.minimum.z}, high[3] = {b.maximum.x,b.maximum.y,b.maximum.z};
        float apart = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const float out = at[axis] < low[axis] ? low[axis]-at[axis] : at[axis] > high[axis] ? at[axis]-high[axis] : 0;
            apart += out*out;
        }
        return apart < light.radius*light.radius;
    };

    for (const auto& bounds : changed)
        for (auto& lamp : lamps) if (lamp.state == 1 && !lamp.stale && touches(lamp.light,bounds)) lamp.stale = true;

    // What is to be put in or taken out, and by which of the level's versions the shadows fall.
    struct Work { uint32_t lamp; float scale; uint32_t version; };
    static thread_local std::vector<Work> work;
    work.clear();
    unsigned taken = 0, again = 0, waiting = 0;
    // A lamp gone out is taken out as it was put in.
    for (const uint32_t k : data.lamps_out)
        if (k < lamps.size() && lamps[k].state == 1) {
            work.push_back({k,-1.f,lamps[k].baked}); ++taken;
            lamps[k].state = 2; lamps[k].stale = false;
        }
    // The lamps not yet added and those to be worked out again, the nearest first. A lamp comes within reach long before
    // its light does, and what has changed about one is a shadow somewhere: neither is missed for some frames.
    struct Wanted { float apart; uint32_t lamp; int32_t light; };
    static thread_local std::vector<Wanted> wanted;
    wanted.clear();
    const auto apart = [&](const d3scene::Vec3& p) {
        const float x = p.x-data.shadow_focus.x, y = p.y-data.shadow_focus.y, z = p.z-data.shadow_focus.z;
        return x*x+y*y+z*z;
    };
    size_t bakes = 0;
    for (size_t i = first_lamp; i < data.lights.size(); ++i) {
        const auto& light = data.lights[i];
        if (light.id.source != d3scene::LightSource::Fixture) continue;
        const auto k = size_t(light.id.owner);
        if (k < lamps.size() && lamps[k].state) continue;
        if (lamps.size() <= k) lamps.resize(k+1);
        wanted.push_back({apart(light.position),uint32_t(k),int32_t(i)}); ++bakes;
    }
    for (size_t k = 0; k < lamps.size(); ++k)
        if (lamps[k].stale) { wanted.push_back({apart(lamps[k].light.position),uint32_t(k),-1}); bakes += 2; }
    static thread_local std::vector<uint32_t> pending;
    pending.clear();
    if (!wanted.empty()) {
        // As many a frame as a sixteenth of what there is, so that a great many, as when the ship is put down somewhere
        // new, are most of them in within a quarter of a second.
        static const int least = int(CacheSetting("-lamp-cache-a-frame",4,1,100000));
        // Where the kept light is only being made ready, and nothing shows it yet, so it is from the first.
        size_t share = fresh ? lighting_rehearses ? 0 : bakes : std::max(size_t(least),(bakes+15)/16);
        if (!fresh) std::sort(wanted.begin(),wanted.end(),[](const Wanted& a,const Wanted& b) { return a.apart < b.apart || (a.apart == b.apart && a.lamp < b.lamp); });
        for (const auto& each : wanted) {
            if (!share) { ++waiting; continue; }
            if (each.light >= 0) { pending.push_back(uint32_t(each.light)); --share; continue; }
            work.push_back({each.lamp,-1.f,lamps[each.lamp].baked}); work.push_back({each.lamp,1.f,version}); ++again;
            lamps[each.lamp].stale = false; lamps[each.lamp].baked = version;
            share -= std::min(share,size_t(2));
        }
    }
    if (!pending.empty()) {
        // The rooms each of them reaches, out of the rooms' own lists.
        static thread_local std::vector<int> lamp_of;
        lamp_of.assign(data.lights.size(),-1);
        for (const uint32_t index : pending) {
            const auto& light = data.lights[index];
            auto& lamp = lamps[size_t(light.id.owner)];
            lamp.light = light; lamp.rooms.clear(); lamp.state = 1; lamp.stale = false; lamp.baked = version;
            lamp_of[index] = int(light.id.owner);
            work.push_back({uint32_t(light.id.owner),1.f,version});
        }
        for (size_t r = 0; r < data.rooms.size(); ++r) {
            const auto& room = data.rooms[r];
            if (!room.asset || room.number < 0 || !room.light_influences_prepared) continue;
            for (const uint32_t named : data.lightCandidates(room.light_candidates))
                if (named < lamp_of.size() && lamp_of[named] >= 0) {
                    auto& list = lamps[size_t(lamp_of[named])].rooms;
                    if (list.empty() || list.back() != room.number) list.push_back(room.number);
                }
        }
    }
    scene_lamp_cache_whole = !fresh && !waiting;
    if (work.empty() && !fresh) { scene_lamp_cache_ready = true; return; }
    PERF_MARKER_SCOPE("Scene.LampCache");
    PrepareSceneShadowProgram();
    PrepareSceneLampBakeProgram();
    const auto laid_out = clock();

    // State kept for what follows.
    GLint previous_framebuffer = 0, previous_viewport[4]{}, blend_source = GL_ONE, blend_target = GL_ZERO, blend_source_alpha = GL_ONE, blend_target_alpha = GL_ZERO;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&previous_framebuffer);
    glGetIntegerv(GL_VIEWPORT,previous_viewport);
    glGetIntegerv(GL_BLEND_SRC_RGB,&blend_source); glGetIntegerv(GL_BLEND_DST_RGB,&blend_target);
    glGetIntegerv(GL_BLEND_SRC_ALPHA,&blend_source_alpha); glGetIntegerv(GL_BLEND_DST_ALPHA,&blend_target_alpha);
    const GLboolean clip = glIsEnabled(GL_CLIP_DISTANCE0), multisample = glIsEnabled(GL_MULTISAMPLE), blend = glIsEnabled(GL_BLEND);
    const GLboolean depth_test = glIsEnabled(GL_DEPTH_TEST), stencil_test = glIsEnabled(GL_STENCIL_TEST), scissor = glIsEnabled(GL_SCISSOR_TEST);
    ShaderProgram* const previous_program = ShaderProgram::Current();
    glDisable(GL_CLIP_DISTANCE0); glDisable(GL_MULTISAMPLE); glDisable(GL_SCISSOR_TEST);

    // Every room's vertices on the card, and what each draws.
    using Run = SceneLampRun;
    const auto join = [](std::vector<Run>& runs,GLint first,GLsizei count,GLenum front) {
        if (!runs.empty() && runs.back().front == front && runs.back().first+runs.back().count == first) runs.back().count += count;
        else runs.push_back({first,count,front});
    };
    struct Drawn { bool read = false; GLuint vao = 0; GLint first = 0; GLsizei count = 0; };
    static thread_local std::vector<Drawn> drawn;
    drawn.assign(data.rooms.size(),{});
    const auto room_draw = [&](uint32_t r) -> const Drawn& {
        auto& out = drawn[r];
        if (out.read) return out;
        out.read = true;
        const auto& room = data.rooms[r];
        if (scene_rooms.size() <= size_t(room.number)) scene_rooms.resize(size_t(room.number)+1);
        auto& gpu = scene_rooms[size_t(room.number)];
        UploadSceneMesh(gpu,room.asset->id(),room.asset->geometry());
        out.vao = gpu.vao; out.first = GLint(gpu.vertices.offset); out.count = GLsizei(gpu.vertices.count);
        std::vector<Run> solid;
        for (size_t polygon = 0; polygon < gpu.polygons.size() && polygon < room.surfaces.size(); ++polygon) {
            const auto range = gpu.polygons[polygon];
            if (!range.count || !SceneStopsLight(frame,room.surfaces[polygon])) continue;
            join(solid,GLint(gpu.vertices.offset+range.offset),GLsizei(range.count),room.surfaces[polygon].two_sided ? 0 : GL_CCW);
        }
        auto& known = scene_lamp_cache_rooms[size_t(room.number)];
        if (known.solids.empty()) known.solids.push_back({0,std::move(solid)});
        else if (!(known.solids.back().runs == solid) && known.changes < 16) {
            // The room itself lets light by otherwise than it did. The lamps that reach it are worked out again in frames
            // to come. A room that goes on changing, as by a picture that moves, is left as it is after some times.
            ++known.changes; ++version;
            known.solids.push_back({version,std::move(solid)});
            for (auto& lamp : lamps)
                if (lamp.state == 1 && std::find(lamp.rooms.begin(),lamp.rooms.end(),room.number) != lamp.rooms.end()) lamp.stale = true;
        }
        return out;
    };
    const auto solid_at = [&](uint32_t r,uint32_t at) -> const std::vector<Run>& {
        const auto& solids = scene_lamp_cache_rooms[size_t(data.rooms[r].number)].solids;
        size_t i = solids.size()-1;
        while (i > 0 && solids[i].born > at) --i;
        return solids[i].runs;
    };
    // And every piece of furnishing a lamp is near: the parts of it that stay as they are.
    const auto piece_draw = [&](size_t s) {
        auto& out = held[s];
        if (out.read) {
            // Its shape is on the card still, unless its place there was given to another.
            bool there = true;
            for (const auto& part : out.parts)
                there = there && part.slot < scene_models.size() && part.part < scene_models[part.slot].size() && scene_models[part.slot][part.part].id == part.asset;
            if (there) return;
            out.parts.clear();
        }
        out.read = true;
        const size_t i = scenery[s].instance;
        const auto& instance = data.model_instances[i];
        const auto& model = frame.resolvedModel(i,instance.lod_models[0]);
        if (!model.asset || model.modulation.alpha < .999f) return;
        const auto id = model.asset->id();
        if (scene_models.size() <= id.slot) scene_models.resize(size_t(id.slot)+1);
        if (scene_models[id.slot].size() < model.parts.size()) scene_models[id.slot].resize(model.parts.size());
        const SceneDoorRest* const rest = scenery[s].rest >= 0 ? &scene_door_rests[size_t(scenery[s].rest)] : nullptr;
        for (size_t j = 0; j < model.parts.size(); ++j) {
            const auto& part = model.parts[j];
            if (rest ? j >= rest->cast.size() || !rest->cast[j] : !part.draw || !part.has_render_bounds) continue;
            // A part that turns or swings is no fixed thing, whatever it is fastened to.
            if (!rest && part.has_previous && std::memcmp(&part.current,&part.previous,sizeof(part.current))) continue;
            const auto& asset = model.asset->geometry().parts[j];
            UploadSceneMesh(scene_models[id.slot][j],id,asset.geometry,&asset);
            const auto& gpu = scene_models[id.slot][j];
            SceneLampCastPart made;
            made.slot = id.slot; made.part = uint32_t(j); made.asset = id;
            made.vao = gpu.vao; made.pose = rest ? rest->poses[j] : d3scene::compose(instance.current,part.current);
            const bool reversed = d3scene::reversesWinding(made.pose);
            for (size_t polygon = 0; polygon < gpu.polygons.size(); ++polygon) {
                const auto range = gpu.polygons[polygon];
                if (!range.count) continue;
                const auto& surface = part.surface(asset,polygon);
                if (SceneStopsLight(frame,surface))
                    join(made.runs,GLint(gpu.vertices.offset+range.offset),GLsizei(range.count),surface.two_sided ? 0 : reversed ? GL_CW : GL_CCW);
            }
            if (!made.runs.empty()) out.parts.push_back(std::move(made));
        }
    };
    static thread_local std::vector<uint32_t> rooms;
    const auto rooms_of = [&](uint32_t lamp) {
        rooms.clear();
        for (const int32_t number : lamps[lamp].rooms) {
            const auto* at = frame.roomIndices().find(number);
            if (at && data.rooms[at->second].asset) rooms.push_back(uint32_t(at->second));
        }
    };

    const int side = scene_lamp_cache_side;
    const auto sheet = [&](int layer) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_lamp_framebuffers[0]);
        glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,scene_lamp_cache_texture,0,layer);
        glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_RENDERBUFFER,scene_lamp_stencil);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glViewport(0,0,side,side);
    };
    unsigned calls = 0;
    // A texel is written once: by the face its centre lies on, or else by an
    // edge that passes through it, at a point of that edge.
    const auto faces = [&](const std::vector<uint32_t>& in,int layer) {
        glStencilMask(0xff); glClearStencil(0); glClear(GL_STENCIL_BUFFER_BIT);
        glStencilFunc(GL_NOTEQUAL,1,0xff); glStencilOp(GL_KEEP,GL_KEEP,GL_REPLACE);
        glUniform1f(scene_lamp_uniforms.sheet,float(layer));
        for (int pass = 0; pass < 2; ++pass) {
            glPolygonMode(GL_FRONT_AND_BACK,pass ? GL_LINE : GL_FILL);
            for (const uint32_t r : in) {
                const auto& room = data.rooms[r];
                const auto& held = scene_lamp_cache_rooms[size_t(room.number)];
                if (!held.laid || layer < held.layer_low || layer > held.layer_high) continue;
                const auto& mesh = room_draw(r);
                if (!mesh.count) continue;
                glBindVertexArray(mesh.vao);
                glUniform1i(scene_lamp_uniforms.table,int(held.first));
                glDrawArrays(GL_TRIANGLES,mesh.first,mesh.count);
                ++calls;
            }
        }
        glPolygonMode(GL_FRONT_AND_BACK,GL_FILL);
    };
    static thread_local std::vector<uint8_t> sheets;
    // The faces of the rooms last named, in every sheet any of them has a face in.
    const auto over_sheets = [&] {
        sheets.assign(size_t(scene_lamp_cache_layers),0);
        for (const uint32_t r : rooms) {
            const auto& held = scene_lamp_cache_rooms[size_t(data.rooms[r].number)];
            if (held.laid) for (int layer = held.layer_low; layer <= held.layer_high; ++layer) sheets[size_t(layer)] = 1;
        }
        for (int layer = 0; layer < scene_lamp_cache_layers; ++layer) if (sheets[size_t(layer)]) { sheet(layer); faces(rooms,layer); }
    };
    const auto bake_state = [&] {
        glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); glDisable(GL_CULL_FACE); glDisable(GL_POLYGON_OFFSET_FILL);
        glEnable(GL_STENCIL_TEST);
        scene_lamp_bake_program.Use();
        glBindBufferRange(GL_UNIFORM_BUFFER,SceneLampDrawBinding,scene_lamp_draw_buffer,0,100*sizeof(float));
        glUniform1f(scene_lamp_uniforms.softness,softness);
        glUniform1f(scene_lamp_uniforms.facing,facing);
        glUniform1f(scene_lamp_uniforms.faceted,faceted);
        glUniform1f(scene_lamp_uniforms.scale,1);
    };
    glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+1); glBindSampler(SceneLampCacheUnit+1,0);
    glBindTexture(GL_TEXTURE_BUFFER,scene_lamp_faces_texture);

    if (fresh) {
        // Nothing kept, and each face's own texels marked.
        rooms.clear();
        for (size_t r = 0; r < data.rooms.size(); ++r) {
            const auto& room = data.rooms[r];
            if (room.asset && room.number >= 0 && scene_lamp_cache_rooms[size_t(room.number)].laid) rooms.push_back(uint32_t(r));
        }
        bake_state();
        glDisable(GL_BLEND); glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        glUniform1i(scene_lamp_uniforms.marking,1);
        const GLfloat nothing[4] = {0,0,0,0};
        for (int layer = 0; layer < scene_lamp_cache_layers; ++layer) {
            sheet(layer);
            if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Error("Lamp light framebuffer incomplete");
            glClearBufferfv(GL_COLOR,0,nothing);
            faces(rooms,layer);
        }
        glUniform1i(scene_lamp_uniforms.marking,0);
    }
    // Only where that is what is being measured: wait for the card, to say what the work came to.
    static const bool waits = FindArg("-lamp-cache-timing") != 0;
    if (waits && fresh) glFinish();
    const auto marked = clock();

    if (!work.empty()) {
        // The lamps' records, as the receiving shader reads them.
        static thread_local std::vector<float> records;
        records.clear();
        const auto record_of = [&](const d3scene::Light& light) {
            const float record[16] = {light.position.x,light.position.y,light.position.z,light.radius,
                light.color.x,light.color.y,light.color.z,light.area > 0 ? -light.area : light.falloff,
                light.direction.x,light.direction.y,light.direction.z,light.cone,
                light.directional ? 1.f : 0.f,light.source_radius,0,1.5f};
            records.insert(records.end(),record,record+16);
        };
        for (const auto& item : work) record_of(lamps[item.lamp].light);
        if (!scene_lamp_lights_buffer) { glGenBuffers(1,&scene_lamp_lights_buffer); glGenTextures(1,&scene_lamp_lights_texture); }
        glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+2); glBindSampler(SceneLampCacheUnit+2,0);
        glBindTexture(GL_TEXTURE_BUFFER,scene_lamp_lights_texture);
        glBindBuffer(GL_TEXTURE_BUFFER,scene_lamp_lights_buffer);
        glBufferData(GL_TEXTURE_BUFFER,records.size()*sizeof(float),records.data(),GL_STREAM_DRAW);
        glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,scene_lamp_lights_buffer);
        glBindBuffer(GL_TEXTURE_BUFFER,0);
        // One lamp's map at a time: a cube about it, as any emitter's is.
        if (scene_lamp_map_texture && scene_lamp_map_side != map_side) { glDeleteTextures(1,&scene_lamp_map_texture); scene_lamp_map_texture = 0; }
        if (!scene_lamp_map_texture) {
            scene_lamp_map_side = map_side;
            glGenTextures(1,&scene_lamp_map_texture);
            glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+3); glBindSampler(SceneLampCacheUnit+3,0);
            glBindTexture(GL_TEXTURE_2D_ARRAY,scene_lamp_map_texture);
            glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_DEPTH_COMPONENT24,map_side,map_side,6,0,GL_DEPTH_COMPONENT,GL_UNSIGNED_INT,nullptr);
            glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_COMPARE_MODE,GL_COMPARE_REF_TO_TEXTURE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_COMPARE_FUNC,GL_LEQUAL);
        }
        glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+3); glBindSampler(SceneLampCacheUnit+3,0);
        glBindTexture(GL_TEXTURE_2D_ARRAY,scene_lamp_map_texture);
        glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+4); glBindSampler(SceneLampCacheUnit+4,scene_shadow_depth_sampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY,scene_lamp_map_texture);

        static thread_local std::vector<GLint> firsts;
        static thread_local std::vector<GLsizei> counts;
        const auto cast_runs = [&](const std::vector<Run>& runs) {
            for (const GLenum front : {GLenum(GL_CCW),GLenum(GL_CW),GLenum(0)}) {
                firsts.clear(); counts.clear();
                for (const auto& run : runs) if (run.front == front) { firsts.push_back(run.first); counts.push_back(run.count); }
                if (firsts.empty()) continue;
                if (front) { glEnable(GL_CULL_FACE); glFrontFace(front); } else glDisable(GL_CULL_FACE);
                glMultiDrawArrays(GL_TRIANGLES,firsts.data(),counts.data(),GLsizei(firsts.size()));
                ++calls;
            }
        };
        static thread_local std::vector<const SceneLampCacheScenery*> near_pieces;
        const GLfloat lit = 1;
        for (size_t i = 0; i < work.size(); ++i) {
            const auto& light = lamps[work[i].lamp].light;
            rooms_of(work[i].lamp);
            // The furnishing it could throw a shadow of. One that the lamp sits in the middle of is the lamp's own housing.
            near_pieces.clear();
            const uint32_t at = work[i].version;
            const auto casts = [&](const d3scene::Bounds& b) {
                return touches(light,b) && !(std::fabs(light.position.x-(b.minimum.x+b.maximum.x)*.5f) < (b.maximum.x-b.minimum.x)*.25f &&
                    std::fabs(light.position.y-(b.minimum.y+b.maximum.y)*.5f) < (b.maximum.y-b.minimum.y)*.25f &&
                    std::fabs(light.position.z-(b.minimum.z+b.maximum.z)*.5f) < (b.maximum.z-b.minimum.z)*.25f);
            };
            for (size_t s = 0; s < held.size(); ++s) if (held[s].born <= at && casts(held[s].bounds)) { piece_draw(s); near_pieces.push_back(&held[s]); }
            for (const auto& piece : departed) if (piece.born <= at && at < piece.died && casts(piece.bounds)) near_pieces.push_back(&piece);
            for (const uint32_t r : rooms) room_draw(r);
            // Its map: the fronts of the mine's solid faces and of its furnishing, set back as any caster is.
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_lamp_framebuffers[1]);
            glDrawBuffer(GL_NONE);
            glViewport(0,0,map_side,map_side);
            glDisable(GL_STENCIL_TEST); glDisable(GL_BLEND);
            glCullFace(GL_BACK);
            glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(SceneShadowSlopeBias,2);
            glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glDepthMask(GL_TRUE);
            scene_shadow_program.Use();
            glUniform4f(scene_shadow_light,light.position.x,light.position.y,light.position.z,light.radius);
            const GLfloat identity[16] = {1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
            for (int face = 0; face < 6; ++face) {
                glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,scene_lamp_map_texture,0,face);
                glClearBufferfv(GL_DEPTH,0,&lit);
                glUniform1i(scene_shadow_face,face);
                glUniform4fv(scene_shadow_model,4,identity);
                for (const uint32_t r : rooms) {
                    const auto& solid = solid_at(r,at);
                    if (solid.empty()) continue;
                    glBindVertexArray(room_draw(r).vao);
                    cast_runs(solid);
                }
                for (const auto* piece : near_pieces)
                    for (const auto& part : piece->parts) {
                        const auto& t = part.pose;
                        const GLfloat matrix[16] = {t.right.x,t.right.y,t.right.z,0,t.up.x,t.up.y,t.up.z,0,
                            t.forward.x,t.forward.y,t.forward.z,0,t.position.x,t.position.y,t.position.z,1};
                        glUniform4fv(scene_shadow_model,4,matrix);
                        glBindVertexArray(part.vao);
                        cast_runs(part.runs);
                    }
            }
            glDisable(GL_CULL_FACE); glFrontFace(GL_CCW);
            // Its light, added to every sheet a room it reaches has faces in.
            bake_state();
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE,GL_ONE);
            glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_FALSE);
            glUniform1i(scene_lamp_uniforms.record,int(i)*4);
            glUniform1f(scene_lamp_uniforms.scale,work[i].scale);
            over_sheets();
        }
    }
    // Once no lamp's light is of an older version, what is gone need not be known any more.
    if (std::none_of(lamps.begin(),lamps.end(),[](const SceneLampCacheLamp& lamp) { return lamp.stale; })) {
        departed.clear();
        for (auto& lamp : lamps) lamp.baked = version;
        for (auto& room : scene_lamp_cache_rooms) if (room.solids.size() > 1) room.solids.erase(room.solids.begin(),room.solids.end()-1);
    }
    // Where the lamps' light has changed, so has what the walls there give one another.
    const auto changed_in = [&](uint32_t lamp) {
        for (const int32_t room : lamps[lamp].rooms)
            if (size_t(room) < scene_lamp_bounce.rooms.size() && scene_lamp_bounce.rooms[size_t(room)].count) scene_lamp_bounce.rooms[size_t(room)].dirty = true;
    };
    for (const auto& item : work) changed_in(item.lamp);
    if (fresh) for (auto& room : scene_lamp_bounce.rooms) room.dirty = room.count != 0;
    {
        const auto handed = clock();
        if (waits) glFinish();
        AutomatedCaptureLog("lamp cache: frame=%d lamps added %u, taken out %u, worked out anew %u, left for later %u, beside changed furnishing=%u; "
            "%u in reach, %u pieces of furnishing, laid anew=%d, draws=%u, handed over in %.2f ms, done in %.2f ms (laying out %.2f, marking %.2f, lamps %.2f)",
            AutomatedCaptureFrameIndex(),unsigned(pending.size()),taken,again,waiting,
            unsigned(changed.size()),unsigned(data.lights.size()-first_lamp),unsigned(scenery.size()),int(fresh),calls,
            std::chrono::duration<double,std::milli>(handed-started).count(),std::chrono::duration<double,std::milli>(clock()-started).count(),
            std::chrono::duration<double,std::milli>(laid_out-started).count(),std::chrono::duration<double,std::milli>(marked-laid_out).count(),
            std::chrono::duration<double,std::milli>(clock()-marked).count());
    }

    glBindVertexArray(0);
    glDisable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(0,0);
    glStencilMask(0xff); glStencilFunc(GL_ALWAYS,0,0xff); glStencilOp(GL_KEEP,GL_KEEP,GL_KEEP);
    Enable(GL_STENCIL_TEST,stencil_test); Enable(GL_DEPTH_TEST,depth_test);
    Enable(GL_BLEND,blend); Enable(GL_SCISSOR_TEST,scissor);
    Enable(GL_MULTISAMPLE,multisample); Enable(GL_CLIP_DISTANCE0,clip);
    glBlendFuncSeparate(GLenum(blend_source),GLenum(blend_target),GLenum(blend_source_alpha),GLenum(blend_target_alpha));
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE); glDepthMask(GL_TRUE); glDepthFunc(GL_LEQUAL);
    for (int unit = 2; unit <= 4; ++unit) {
        glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+unit); glBindSampler(SceneLampCacheUnit+unit,0);
    }
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,GLuint(previous_framebuffer));
    glViewport(previous_viewport[0],previous_viewport[1],previous_viewport[2],previous_viewport[3]);
    if (previous_program) previous_program->Use(); else ShaderProgram::ClearBinding();
    scene_lamp_cache_ready = true;
}
