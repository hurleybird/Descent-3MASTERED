// Descent 3MASTERED - GPL-3.0-or-later
//
// Shadows that moving things throw of the level's lamps' light.
//
// Where the lamps' light on the mine's own surfaces is kept rather than
// worked out for every pixel (gl_scene_lamp_cache.cpp), what is kept holds
// the shadows of everything that stays where it is, and of nothing else. A
// robot crossing a hall would then darken no wall. Putting what moves back
// into every lamp's map, and asking every lamp's map for every pixel, is the
// work the kept light was made to save.
//
// So the two are held apart. A lamp's own map, like its kept light, holds
// only what stays where it is, and is drawn once. Each thing that moves is
// then given small maps of its own: for each of the few lamps that light it
// most, the thing alone as that lamp sees it, in a frame fitted about the
// thing's box. A point in the world lies in the shadow such a thing throws
// of such a lamp only behind the thing as the lamp sees it, and only there
// is anything asked: the small map says how much of the lamp the thing
// hides, the lamp's own map whether the point saw the lamp to begin with, and
// that share of that lamp's light is taken off again.
//
// Which shadows a point need ask about at all is set down beforehand. The
// space about the watcher is cut into cells, and each cell names the shadows
// that pass through it; each frame is cut eight by eight, and the squares
// the thing's parts show in are marked. A cell names a shadow only where a
// marked square is carried through it, and a point asks a map only from
// behind a marked square.
//
// A door is the one thing that moves and yet mostly stands still, and
// standing shut it keeps a lamp's light out of a whole room. So a door that
// stands shut is counted with what stays where it is: it is in the lamps' own
// maps, and from the first time it is seen shut the kept light holds it as
// shut for good. While it stands otherwise it is given two maps for a lamp,
// how it stood shut and how it stands now, and what it lets through now of
// what it kept out then is put back.
//
// A map fitted to one thing spends all of its texels on that thing, and its
// depths span only the thing's own thickness: a small one is sharper than a
// thing's share of a lamp's whole cube was, and whatever lies past the thing
// lies behind all of it.
//
// What is given up: a thing throws shadows only of the few lamps that give
// it most, and only of lamps near enough the watcher to have a map of their
// own; a lamp that sees a thing very wide throws none of it; highlights are
// not shadowed by what moves; and through a door that is kept as shut and
// stands open, only the light of lamps that have a map comes. A door first seen open is
// treated as anything else that moves until it shuts, and the light of the
// lamps about it is worked out anew the once when it does.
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
float MoverSetting(const char* name,float fallback,float low,float high) {
    const int at = FindArg(const_cast<char*>(name));
    return at && at+1 < MAX_ARGS ? std::max(low,std::min(float(std::atof(GameArgs[at+1])),high)) : fallback;
}
d3scene::Vec3 Cross(d3scene::Vec3 a,d3scene::Vec3 b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
void Enable(GLenum state,GLboolean on) { if (on) glEnable(state); else glDisable(state); }
}

// They go with the kept light: without it every lamp's map holds what moves
// as well, and every pixel asks every lamp, as before.
bool GL4Renderer::SceneMoverShadowsRequested() const {
    return OpenGL_preferred_state.lamp_movers && SceneLampCacheRequested();
}

// Read off smaller and smaller copies of a thing's map how much of the lamp it hides from what lies behind it, rather than
// asking the map direction by direction. The other way is there to compare with.
bool GL4Renderer::SceneMoverCoverRequested() {
    static const bool asked = !FindArg("-no-mover-cover");
    return asked;
}

void GL4Renderer::DestroySceneMoverShadows() {
    scene_mover_program.Destroy(); scene_mover_cover_program.Destroy();
    if (scene_mover_cover_texture) glDeleteTextures(1,&scene_mover_cover_texture);
    if (scene_mover_cover_framebuffer) glDeleteFramebuffers(1,&scene_mover_cover_framebuffer);
    scene_mover_cover_texture = scene_mover_cover_framebuffer = 0;
    if (scene_mover_texture) glDeleteTextures(1,&scene_mover_texture);
    if (scene_mover_framebuffer) glDeleteFramebuffers(1,&scene_mover_framebuffer);
    if (scene_mover_depth_sampler) glDeleteSamplers(1,&scene_mover_depth_sampler);
    if (scene_mover_table_texture) glDeleteTextures(1,&scene_mover_table_texture);
    if (scene_mover_table_buffer) glDeleteBuffers(1,&scene_mover_table_buffer);
    if (scene_mover_cell_texture) glDeleteTextures(1,&scene_mover_cell_texture);
    if (scene_mover_cell_buffer) glDeleteBuffers(1,&scene_mover_cell_buffer);
    scene_mover_texture = scene_mover_framebuffer = scene_mover_depth_sampler = scene_mover_table_texture = scene_mover_table_buffer = 0;
    scene_mover_cell_texture = scene_mover_cell_buffer = 0;
    scene_mover_side = scene_mover_layers = 0;
    scene_mover_lifetime = 0; scene_mover_sequence = UINT64_MAX;
    scene_mover_ready = false;
}

void GL4Renderer::BindSceneMoverShadows() {
    if (!scene_mover_texture || !scene_mover_table_texture) return;
    glActiveTexture(GL_TEXTURE0+SceneMoverUnit);
    glBindSampler(SceneMoverUnit,0);
    glBindTexture(GL_TEXTURE_2D,scene_mover_texture);
    glActiveTexture(GL_TEXTURE0+SceneMoverUnit+1);
    glBindSampler(SceneMoverUnit+1,scene_mover_depth_sampler);
    glBindTexture(GL_TEXTURE_2D,scene_mover_texture);
    glActiveTexture(GL_TEXTURE0+SceneMoverCoverUnit);
    glBindSampler(SceneMoverCoverUnit,0);
    glBindTexture(GL_TEXTURE_2D,scene_mover_cover_texture);
    glActiveTexture(GL_TEXTURE0+SceneMoverUnit+2);
    glBindSampler(SceneMoverUnit+2,0);
    glBindTexture(GL_TEXTURE_BUFFER,scene_mover_table_texture);
    glActiveTexture(GL_TEXTURE0+SceneMoverUnit+3);
    glBindSampler(SceneMoverUnit+3,0);
    glBindTexture(GL_TEXTURE_BUFFER,scene_mover_cell_texture);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
}

// The doors that have been seen to stand shut, and how each stood. Once a
// frame, before anything asks. A door that stands shut is, for as long as it
// does, part of what stays where it is: it is drawn into the lamps' own maps
// with the furnishing. And the lamps' kept light holds it as shut from the
// first time it is seen so, whatever it does afterwards: a door spends most
// of its time shut, and its shadow then costs nothing. Only while it stands
// otherwise is anything worked out for it.
void GL4Renderer::UpdateSceneDoorRests(const d3scene::Presentation& frame) {
    const auto& data = frame.data();
    if (scene_door_rests_lifetime != data.scene_lifetime) {
        scene_door_rests.clear(); scene_door_rests_lifetime = data.scene_lifetime; scene_door_rests_sequence = UINT64_MAX;
    }
    if (scene_door_rests_sequence == data.sequence) return;
    scene_door_rests_sequence = data.sequence;
    auto& rests = scene_door_rests;
    for (auto& rest : rests) rest.instance = UINT32_MAX;
    for (size_t i = 0; i < data.model_instances.size(); ++i) {
        const auto& instance = data.model_instances[i];
        if (!instance.visible || instance.collection || !instance.model_count || !instance.has_render_bounds || !instance.has_owner) continue;
        const auto* owner = frame.objectIndices().find(instance.owner);
        if (!owner) continue;
        const bool shut = data.objects[owner->second].shut;
        auto found = std::lower_bound(rests.begin(),rests.end(),instance.identity,
            [](const SceneDoorRest& rest,uint64_t identity) { return rest.identity < identity; });
        const bool known = found != rests.end() && found->identity == instance.identity;
        if (!shut && !known) continue;
        if (!known) { found = rests.insert(found,SceneDoorRest{}); found->identity = instance.identity; }
        const bool stood = known && found->shut && found->sum;
        found->instance = uint32_t(i); found->shut = shut;
        // How it stands is read when it comes to stand shut, not for every frame it goes on standing so.
        if (!shut || stood) continue;
        found->poses.clear(); found->cast.clear(); found->boxes.clear(); found->sum = 0; found->bounds = instance.render_bounds;
        const auto& model = frame.resolvedModel(i,instance.lod_models[0]);
        if (!model.asset || model.modulation.alpha < .999f) continue;
        uint64_t sum = 1469598103934665603ull;
        found->poses.resize(model.parts.size()); found->cast.assign(model.parts.size(),0); found->boxes.assign(model.parts.size(),{});
        for (size_t j = 0; j < model.parts.size(); ++j) {
            const auto& part = model.parts[j];
            if (!part.draw || !part.has_render_bounds) continue;
            found->cast[j] = 1; found->boxes[j] = part.render_bounds;
            const auto t = found->poses[j] = d3scene::compose(instance.current,part.current);
            for (const float value : {float(j),t.position.x,t.position.y,t.position.z,t.right.x,t.right.y,t.right.z,t.up.x,t.up.y,t.up.z,
                t.forward.x,t.forward.y,t.forward.z}) {
                uint32_t bits; std::memcpy(&bits,&value,sizeof(bits));
                sum = (sum^bits)*1099511628211ull;
            }
        }
        found->sum = sum | 1;
    }
    // A door that is gone, blown away or taken out of the level, is kept as nothing.
    rests.erase(std::remove_if(rests.begin(),rests.end(),[](const SceneDoorRest& rest) { return rest.instance == UINT32_MAX; }),rests.end());
}

void GL4Renderer::PrepareSceneMoverProgram() {
    PrepareSceneMoverCoverProgram();
    if (scene_mover_program.Settled()) return;
    if (!scene_mover_program.AttachSource(R"GLSL(#version 330 core
layout(location=0) in vec3 position;
uniform vec4 model[4];  // right, up, forward, origin
uniform vec4 emitter;   // the lamp's place, and the farthest the thing comes to it
uniform vec4 across;    // the frame's own right, and the nearest the thing comes
uniform vec4 upward;    // the frame's own up, and the tangent of half its width
uniform vec3 toward;    // the way from the lamp to the thing
void main() {
    vec3 world = model[3].xyz+model[0].xyz*position.x+model[1].xyz*position.y+model[2].xyz*position.z;
    vec3 p = world-emitter.xyz;
    float along = dot(p,toward), n = across.w, f = emitter.w;
    gl_Position = vec4(dot(p,across.xyz)/upward.w,dot(p,upward.xyz)/upward.w,((f+n)*along-2.0*f*n)/(f-n),along);
})GLSL",R"GLSL(#version 330 core
void main() {}
)GLSL")) return;
    scene_mover_uniforms.model = scene_mover_program.FindUniform("model[0]");
    scene_mover_uniforms.emitter = scene_mover_program.FindUniform("emitter");
    scene_mover_uniforms.across = scene_mover_program.FindUniform("across");
    scene_mover_uniforms.upward = scene_mover_program.FindUniform("upward");
    scene_mover_uniforms.toward = scene_mover_program.FindUniform("toward");
}
void GL4Renderer::PrepareSceneMoverCoverProgram() {
    if (scene_mover_cover_program.Settled()) return;
    // The first of the smaller copies: of each four texels, how many the thing shows in, and their depths by that much.
    if (!scene_mover_cover_program.AttachSource(R"GLSL(#version 400 core
void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0,gl_VertexID == 2 ? 3.0 : -1.0,0.0,1.0); }
)GLSL",R"GLSL(#version 400 core
uniform sampler2D depths;
out vec2 cover;
void main() {
    vec4 four = textureGather(depths,gl_FragCoord.xy*2.0/vec2(textureSize(depths,0)));
    vec4 shows = vec4(lessThan(four,vec4(1.0)));
    cover = vec2(dot(shows,vec4(.25)),dot(shows*four,vec4(.25)));
})GLSL")) return;
    scene_mover_cover_program.Use();
    glUniform1i(scene_mover_cover_program.FindUniform("depths"),SceneMoverUnit+1);
}

// Once a frame, after the frame's emitters have been given their maps and
// before the first view that reads them: chooses which thing is to throw a
// shadow of which lamp, draws each such thing's map, and sets down for every
// room the lamps and things its surfaces must ask.
void GL4Renderer::UpdateSceneMoverShadows(const d3scene::Presentation& frame) {
    const auto& data = frame.data();
    if (scene_mover_sequence == data.sequence && scene_mover_lifetime == data.scene_lifetime) return;
    scene_mover_sequence = data.sequence; scene_mover_lifetime = data.scene_lifetime;
    scene_mover_ready = false;
    if (!SceneMoverShadowsRequested() || !data.has_shadow_focus || data.lighting_quality != d3scene::LightingQuality::Pixel ||
        !scene_shadow_texture) return;
    // Which rooms name which lamp was read out of the rooms' lists when the lamps' own maps were looked to.
    if (scene_shadow_reach_lifetime != data.scene_lifetime || scene_shadow_reach_sequence != data.sequence) return;
    PERF_MARKER_SCOPE("Scene.MoverShadows");
    const auto clock = [] { return std::chrono::steady_clock::now(); };
    const auto started = clock();
    static const int per_mover = int(MoverSetting("-mover-lamps",4,1,64));
    // A thing that fills this much of a lamp's view, as an area in tangents, shadows that lamp whatever else it shadows:
    // a shut door a lamp stands before keeps most of that lamp's light out of the room behind it.
    static const float fills = MoverSetting("-mover-fills",1.e6f,0,1.e6f);
    // A lamp that gives a thing less than this share of what the lamp that gives it most does throws no shadow of it worth asking for.
    static const float share = MoverSetting("-mover-share",.2f,0,1);
    static const int per_wide_mover = int(MoverSetting("-mover-lamps-wide",24,1,64));
    static const int most = int(MoverSetting("-mover-pairs",128,1,float(SceneMoverPairCapacity)));
    static const int side = int(MoverSetting("-mover-map",256,32,1024));
    // Maps to a row of the sheet they are drawn on: room for every shadow, and for a second map of some.
    static const int row = int(std::ceil(std::sqrt(float(most)*1.25f)));
    static const float far_off = MoverSetting("-mover-range",300,20,100000);
    static const float least = MoverSetting("-mover-least",.03f,0,10);
    static const float cell = MoverSetting("-mover-cell",16,2,100);
    constexpr size_t per_cell = 24;  // a cell's record has five bits for how many it names
    const float softness = SceneShadowSoftness();
    UpdateSceneDoorRests(frame);

    // The lamps that hold a map of what stays where it is: only such a lamp can say whether a point sees it.
    struct Lamp { uint32_t light; int slot; float weight; };
    static thread_local std::vector<Lamp> lamps;
    lamps.clear();
    for (int s = 0; s < scene_shadow_budget; ++s) {
        const auto& slot = scene_shadow_slots[size_t(s)];
        if (!slot.used || !(slot.weight > 0) || slot.light < 0 || size_t(slot.light) >= data.lights.size()) continue;
        if (data.lights[size_t(slot.light)].id.source != d3scene::LightSource::Fixture) continue;
        lamps.push_back({uint32_t(slot.light),s,std::min(1.f,slot.weight)});
    }
    if (lamps.empty()) return;

    // What moves: every model that is not part of the level's fixed furnishing, and of the furnishing the parts that turn.
    // rest: where the thing is a door that is kept as shut, its place among those.
    struct Mover { uint32_t instance; d3scene::Vec3 centre; float radius, watched; bool furnishing; d3scene::Bounds box; int32_t rest; };
    static thread_local std::vector<Mover> movers;
    movers.clear();
    const auto still = [](const d3scene::PreparedModelPart& part) {
        return !(part.has_previous && std::memcmp(&part.current,&part.previous,sizeof(part.current)));
    };
    for (size_t i = 0; i < data.model_instances.size(); ++i) {
        const auto& instance = data.model_instances[i];
        if (!instance.visible || instance.collection || !instance.model_count || !instance.has_render_bounds) continue;
        auto bounds = instance.render_bounds;
        const auto* owner = instance.has_owner ? frame.objectIndices().find(instance.owner) : nullptr;
        const bool furnishing = owner && data.objects[owner->second].scenery;
        {
            const float x = (bounds.minimum.x+bounds.maximum.x)*.5f-data.shadow_focus.x, y = (bounds.minimum.y+bounds.maximum.y)*.5f-data.shadow_focus.y,
                z = (bounds.minimum.z+bounds.maximum.z)*.5f-data.shadow_focus.z;
            if (x*x+y*y+z*z > far_off*far_off) continue;
        }
        // A door that stands shut is in the lamps' own maps, and in their kept light.
        if (owner && data.objects[owner->second].shut) continue;
        // One that has stood shut and does not now: both how it stood and how it stands are wanted, over the room both take up.
        int32_t rest = -1;
        if (owner && !furnishing) {
            const auto found = std::lower_bound(scene_door_rests.begin(),scene_door_rests.end(),instance.identity,
                [](const SceneDoorRest& kept,uint64_t identity) { return kept.identity < identity; });
            if (found != scene_door_rests.end() && found->identity == instance.identity && !found->poses.empty()) {
                rest = int32_t(found-scene_door_rests.begin());
                const auto& b = found->bounds;
                bounds.minimum = {std::min(bounds.minimum.x,b.minimum.x),std::min(bounds.minimum.y,b.minimum.y),std::min(bounds.minimum.z,b.minimum.z)};
                bounds.maximum = {std::max(bounds.maximum.x,b.maximum.x),std::max(bounds.maximum.y,b.maximum.y),std::max(bounds.maximum.z,b.maximum.z)};
            }
        }
        if (furnishing) {
            // Only what turns or swings on it, and only if something does.
            const auto& model = frame.resolvedModel(i,instance.lod_models[0]);
            bool any = false;
            for (size_t j = 0; j < model.parts.size(); ++j) {
                const auto& part = model.parts[j];
                if (!part.draw || !part.has_render_bounds || still(part)) continue;
                if (!any) bounds = part.render_bounds;
                else {
                    bounds.minimum = {std::min(bounds.minimum.x,part.render_bounds.minimum.x),std::min(bounds.minimum.y,part.render_bounds.minimum.y),
                        std::min(bounds.minimum.z,part.render_bounds.minimum.z)};
                    bounds.maximum = {std::max(bounds.maximum.x,part.render_bounds.maximum.x),std::max(bounds.maximum.y,part.render_bounds.maximum.y),
                        std::max(bounds.maximum.z,part.render_bounds.maximum.z)};
                }
                any = true;
            }
            if (!any) continue;
        }
        const d3scene::Vec3 centre{(bounds.minimum.x+bounds.maximum.x)*.5f,(bounds.minimum.y+bounds.maximum.y)*.5f,(bounds.minimum.z+bounds.maximum.z)*.5f};
        const float x = bounds.maximum.x-centre.x, y = bounds.maximum.y-centre.y, z = bounds.maximum.z-centre.z;
        const float radius = std::sqrt(x*x+y*y+z*z);
        if (!(radius > .05f)) continue;
        const float wx = centre.x-data.shadow_focus.x, wy = centre.y-data.shadow_focus.y, wz = centre.z-data.shadow_focus.z;
        movers.push_back({uint32_t(i),centre,radius,std::sqrt(wx*wx+wy*wy+wz*wz),furnishing,bounds,rest});
    }

    // What a lamp gives at a distance, at most, as a share of full display brightness.
    const auto gives_at = [](const d3scene::Light& light,float distance) {
        const float at = std::min(distance,light.radius*.98f);
        float gives;
        if (light.area > 0) {
            float part = at/light.radius;
            part *= part; part = 1-part*part;
            gives = light.area/(3.14159265f*at*at+light.area)*part*part;
        } else gives = std::pow(std::max(0.f,1-at/light.radius),light.falloff);
        return gives*std::max({std::fabs(light.color.x),std::fabs(light.color.y),std::fabs(light.color.z)});
    };
    // For each of them, the lamps that give it most; and of all those, the ones whose shadows could show most.
    struct Pair {
        uint32_t mover, lamp; float given, score; d3scene::Vec3 axis; float distance, tangent, nearest, farthest, cone;
        float wide;                    // how much of the lamp's view the thing's box fills, as an area in tangents
        d3scene::Vec3 across, upward;  // the frame's own two directions
        float fit[4];                  // the thing's box in that frame, as tangents: least across and up, then most
        int32_t tile = 0, rest_tile = -1;  // its map's place on the sheet; and that of a door's map as it stood shut
        uint64_t mask = 0;                 // the frame cut eight by eight: the squares the thing shows in
    };
    static thread_local std::vector<Pair> pairs, found;
    pairs.clear();
    // A frame is fitted to the thing's own box as the lamp sees it, not to a ball about it: a door is wide and thin, and
    // a lamp set in the wall beside it sees it very wide indeed. So wide a frame, as the tangent of half of it, and no wider.
    static const float widest = MoverSetting("-mover-widest",8,.05f,50);
    for (size_t m = 0; m < movers.size(); ++m) {
        const auto& mover = movers[m];
        const auto& box = mover.box;
        found.clear();
        for (size_t l = 0; l < lamps.size(); ++l) {
            const auto& light = data.lights[lamps[l].light];
            const float x = mover.centre.x-light.position.x, y = mover.centre.y-light.position.y, z = mover.centre.z-light.position.z;
            const float distance = std::sqrt(x*x+y*y+z*z);
            if (distance-mover.radius >= light.radius || !(distance > 1.e-3f)) continue;
            const float gives = gives_at(light,distance);
            if (!(gives >= least)) continue;
            Pair pair;
            pair.mover = uint32_t(m); pair.lamp = uint32_t(l); pair.given = gives;
            pair.axis = {x/distance,y/distance,z/distance};
            pair.distance = distance;
            // The frame, which the receiving shader makes again from the way alone, turned over once as every map's is.
            const d3scene::Vec3 pick = std::fabs(pair.axis.y) < .9f ? d3scene::Vec3{0,1,0} : d3scene::Vec3{1,0,0};
            auto across = Cross(pair.axis,pick);
            const float length = std::sqrt(across.x*across.x+across.y*across.y+across.z*across.z);
            pair.across = {across.x/length,across.y/length,across.z/length};
            pair.upward = Cross(pair.across,pair.axis);
            // The box's corners in it: how near and far they come along the way, and how far aside they are seen.
            float along[8], aside[8], above[8], nearest = 1.e30f, farthest = 0;
            for (int c = 0; c < 8; ++c) {
                const float cx = (c&1 ? box.maximum.x : box.minimum.x)-light.position.x, cy = (c&2 ? box.maximum.y : box.minimum.y)-light.position.y,
                    cz = (c&4 ? box.maximum.z : box.minimum.z)-light.position.z;
                along[c] = cx*pair.axis.x+cy*pair.axis.y+cz*pair.axis.z;
                aside[c] = cx*pair.across.x+cy*pair.across.y+cz*pair.across.z;
                above[c] = cx*pair.upward.x+cy*pair.upward.y+cz*pair.upward.z;
                nearest = std::min(nearest,along[c]); farthest = std::max(farthest,along[c]);
            }
            // A lamp that stands inside the thing, or hard against it, has no such shadow.
            if (!(nearest > .05f)) continue;
            pair.fit[0] = pair.fit[1] = 1.e30f; pair.fit[2] = pair.fit[3] = -1.e30f;
            for (int c = 0; c < 8; ++c) {
                const float tx = aside[c]/along[c], ty = above[c]/along[c];
                pair.fit[0] = std::min(pair.fit[0],tx); pair.fit[1] = std::min(pair.fit[1],ty);
                pair.fit[2] = std::max(pair.fit[2],tx); pair.fit[3] = std::max(pair.fit[3],ty);
            }
            pair.wide = (pair.fit[2]-pair.fit[0])*(pair.fit[3]-pair.fit[1]);
            // About the box, the soft edge the lamp's size gives its shadow, and a few of the map's own texels.
            const float soft = light.source_radius*softness/nearest;
            float tangent = std::max(std::max(-pair.fit[0],pair.fit[2]),std::max(-pair.fit[1],pair.fit[3]))+soft;
            tangent *= 1+8/float(side);
            if (!(tangent <= widest)) continue;
            const float margin = soft+4*tangent/float(side);
            for (int k = 0; k < 2; ++k) {
                pair.fit[k] = std::max(pair.fit[k]-margin,-tangent);
                pair.fit[k+2] = std::min(pair.fit[k+2]+margin,tangent);
            }
            pair.tangent = tangent; pair.nearest = nearest; pair.farthest = farthest;
            // The cone about the way that holds all of the box.
            pair.cone = std::sqrt(std::max(pair.fit[0]*pair.fit[0],pair.fit[2]*pair.fit[2])+std::max(pair.fit[1]*pair.fit[1],pair.fit[3]*pair.fit[3]));
            // What the shadow takes out of the room goes with how much of the lamp's light the thing stands in the way of;
            // what the watcher makes of it, with how near it is.
            const float near_watcher = mover.watched/80.f;
            pair.score = gives*mover.radius*mover.radius/(1+near_watcher*near_watcher)*lamps[l].weight;
            found.push_back(pair);
        }
        // The lamps that give it most; and past those, the ones whose view it fills.
        std::sort(found.begin(),found.end(),[](const Pair& a,const Pair& b) { return a.given > b.given; });
        size_t kept = 0;
        for (size_t i = 0; i < found.size() && kept < size_t(per_wide_mover); ++i)
            // Of a door that is kept as shut, every lamp: what one of them is not asked about stays dark behind the open door.
            if (mover.rest >= 0 || (i < size_t(per_mover) && found[i].given >= share*found[0].given) || found[i].wide >= fills)
                found[kept++] = found[i];
        found.resize(kept);
        pairs.insert(pairs.end(),found.begin(),found.end());
    }
    const size_t wanted = pairs.size();
    std::stable_sort(pairs.begin(),pairs.end(),[](const Pair& a,const Pair& b) { return a.score > b.score; });
    if (pairs.size() > size_t(most)) pairs.resize(size_t(most));
    // Each one's place on the sheet; a door that is kept as shut takes a second, for how it stood.
    unsigned rested = 0;
    {
        int next = 0;
        size_t placed = 0;
        for (; placed < pairs.size(); ++placed) {
            const bool twice = movers[pairs[placed].mover].rest >= 0;
            if (next+(twice ? 2 : 1) > row*row) break;
            pairs[placed].tile = next++;
            if (twice) { pairs[placed].rest_tile = next++; ++rested; }
        }
        pairs.resize(placed);
    }
    if (pairs.empty()) {
        if (AutomatedCapturePending()) AutomatedCaptureLog("mover shadows: lamps with maps %u, things %u, none within a lamp's reach",
            unsigned(lamps.size()),unsigned(movers.size()));
        return;
    }

    // What of its frame each thing takes up. The frame is cut eight by eight, and a square is marked wherever the box about
    // one of the thing's parts shows in it, with the soft edge of its shadow to spare. A point asks a map only from behind a
    // marked square, and a cell names a shadow only where a marked square is carried through it: the box about a whole thing
    // is mostly air, and about a door that stands open it is the doorway.
    {
        struct Boxes { bool read = false; std::vector<d3scene::Bounds> parts; };
        static thread_local std::vector<Boxes> boxes;
        boxes.assign(movers.size(),{});
        const auto parts_of = [&](uint32_t m) -> const std::vector<d3scene::Bounds>& {
            auto& out = boxes[m];
            if (out.read) return out.parts;
            out.read = true;
            const size_t i = movers[m].instance;
            const auto& model = frame.resolvedModel(i,data.model_instances[i].lod_models[0]);
            for (size_t j = 0; j < model.parts.size(); ++j) {
                const auto& part = model.parts[j];
                if (!part.draw || !part.has_render_bounds) continue;
                if (movers[m].furnishing && still(part)) continue;
                out.parts.push_back(part.render_bounds);
            }
            if (movers[m].rest >= 0) {
                const auto& rest = scene_door_rests[size_t(movers[m].rest)];
                for (size_t j = 0; j < rest.cast.size(); ++j) if (rest.cast[j]) out.parts.push_back(rest.boxes[j]);
            }
            return out.parts;
        };
        for (auto& pair : pairs) {
            const auto& light = data.lights[lamps[pair.lamp].light];
            const float spare = (light.source_radius*softness/pair.nearest+4*pair.tangent/float(side))/(2*pair.tangent)*8;  // in squares
            uint64_t mask = 0;
            for (const auto& b : parts_of(pair.mover)) {
                float lo[2] = {1.e30f,1.e30f}, hi[2] = {-1.e30f,-1.e30f};
                bool about = false;  // the lamp stands inside the part's box, or beside it
                for (int c = 0; c < 8; ++c) {
                    const float cx = (c&1 ? b.maximum.x : b.minimum.x)-light.position.x, cy = (c&2 ? b.maximum.y : b.minimum.y)-light.position.y,
                        cz = (c&4 ? b.maximum.z : b.minimum.z)-light.position.z;
                    const float along = cx*pair.axis.x+cy*pair.axis.y+cz*pair.axis.z;
                    if (!(along > .01f)) { about = true; break; }
                    const float tx = (cx*pair.across.x+cy*pair.across.y+cz*pair.across.z)/(along*pair.tangent),
                        ty = (cx*pair.upward.x+cy*pair.upward.y+cz*pair.upward.z)/(along*pair.tangent);
                    lo[0] = std::min(lo[0],tx); hi[0] = std::max(hi[0],tx); lo[1] = std::min(lo[1],ty); hi[1] = std::max(hi[1],ty);
                }
                if (about) { mask = ~0ull; break; }
                const float x0 = (lo[0]*.5f+.5f)*8-spare, x1 = (hi[0]*.5f+.5f)*8+spare, y0 = (lo[1]*.5f+.5f)*8-spare, y1 = (hi[1]*.5f+.5f)*8+spare;
                if (x1 < 0 || x0 >= 8 || y1 < 0 || y0 >= 8) continue;
                const int from = std::max(0,int(std::floor(x0))), to = std::min(7,int(std::floor(x1)));
                const uint64_t run = uint64_t(((1u<<(to+1))-1u) & ~((1u<<from)-1u));
                for (int y = std::max(0,int(std::floor(y0))); y <= std::min(7,int(std::floor(y1))); ++y) mask |= run<<(8*y);
            }
            pair.mask = mask;
            if (!mask) continue;
            // And the box in the frame, drawn in about the marked squares.
            int x0 = 8, x1 = -1, y0 = 8, y1 = -1;
            for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) if (mask>>(8*y+x)&1) {
                x0 = std::min(x0,x); x1 = std::max(x1,x); y0 = std::min(y0,y); y1 = std::max(y1,y);
            }
            pair.fit[0] = (x0/4.f-1)*pair.tangent; pair.fit[2] = ((x1+1)/4.f-1)*pair.tangent;
            pair.fit[1] = (y0/4.f-1)*pair.tangent; pair.fit[3] = ((y1+1)/4.f-1)*pair.tangent;
        }
    }

    // The cells each shadow passes through. The space about the watcher is cut into cells; a shadow is the box about its
    // thing carried on from the lamp, from the thing's near side out to the lamp's reach, and is gone over a cell's length at a time.
    constexpr int GX = SceneMoverGridX, GY = SceneMoverGridY, GZ = SceneMoverGridZ;
    const float low[3] = {(std::floor(data.shadow_focus.x/cell)-GX/2)*cell,(std::floor(data.shadow_focus.y/cell)-GY/2)*cell,
        (std::floor(data.shadow_focus.z/cell)-GZ/2)*cell};
    static thread_local std::vector<uint8_t> held;     // how many shadows each cell names
    static thread_local std::vector<uint16_t> named;   // and which, so many to a cell
    static thread_local std::vector<uint16_t> looked;  // one more than the last shadow that looked at a cell
    static thread_local std::vector<uint32_t> filled;  // the cells that name any
    held.assign(size_t(GX)*GY*GZ,0); looked.assign(held.size(),0); named.resize(held.size()*per_cell); filled.clear();
    unsigned names = 0, left_out = 0;
    const float half = cell*.8661f;  // from a cell's middle to its corner
    // A lamp's shadows fall only in the rooms it lights: the box about those, found the first time one of its shadows is come to.
    struct Reach { bool found = false; float low[3], high[3]; };
    static thread_local std::vector<Reach> reaches;
    reaches.assign(lamps.size(),{});
    for (size_t p = 0; p < pairs.size(); ++p) {
        const auto& pair = pairs[p];
        if (!pair.mask) continue;
        const auto& light = data.lights[lamps[pair.lamp].light];
        const float origin[3] = {light.position.x,light.position.y,light.position.z}, axis[3] = {pair.axis.x,pair.axis.y,pair.axis.z};
        const float across[3] = {pair.across.x,pair.across.y,pair.across.z}, upward[3] = {pair.upward.x,pair.upward.y,pair.upward.z};
        // The four edges of the box carried on from the lamp, for each unit along the way.
        float edge[4][3];
        for (int c = 0; c < 4; ++c) for (int k = 0; k < 3; ++k)
            edge[c][k] = axis[k]+pair.fit[c&1 ? 2 : 0]*across[k]+pair.fit[c&2 ? 3 : 1]*upward[k];
        auto& reach = reaches[pair.lamp];
        if (!reach.found) {
            reach.found = true;
            for (int k = 0; k < 3; ++k) { reach.low[k] = 1.e30f; reach.high[k] = -1.e30f; }
            for (const uint32_t r : scene_shadow_reach_rooms[size_t(lamps[pair.lamp].slot)]) {
                const auto& room = data.rooms[r];
                if (!room.asset) continue;
                const auto& b = room.asset->bounds();
                const float lower[3] = {b.minimum.x,b.minimum.y,b.minimum.z}, upper[3] = {b.maximum.x,b.maximum.y,b.maximum.z};
                for (int k = 0; k < 3; ++k) { reach.low[k] = std::min(reach.low[k],lower[k]); reach.high[k] = std::max(reach.high[k],upper[k]); }
            }
        }
        for (float from = pair.nearest; from < light.radius; from += cell) {
            // Past where the lamp gives too little for a shadow of it to show, there is none to look for.
            if (from > pair.nearest && gives_at(light,from) < least) break;
            const float to = std::min(from+cell,light.radius);
            int first[3], last[3];
            bool outside = false;
            for (int k = 0; k < 3; ++k) {
                float least_k = 1.e30f, most_k = -1.e30f;
                for (int c = 0; c < 4; ++c) {
                    const float a = origin[k]+from*edge[c][k], b = origin[k]+to*edge[c][k];
                    least_k = std::min(least_k,std::min(a,b)); most_k = std::max(most_k,std::max(a,b));
                }
                first[k] = std::max(0,int(std::floor((std::max(least_k,reach.low[k])-low[k])/cell)));
                last[k] = std::min((k == 0 ? GX : k == 1 ? GY : GZ)-1,int(std::floor((std::min(most_k,reach.high[k])-low[k])/cell)));
                outside = outside || first[k] > last[k];
            }
            if (outside) continue;
            for (int z = first[2]; z <= last[2]; ++z) for (int y = first[1]; y <= last[1]; ++y) for (int x = first[0]; x <= last[0]; ++x) {
                const size_t at = (size_t(z)*GY+size_t(y))*GX+size_t(x);
                if (looked[at] == p+1) continue;
                looked[at] = uint16_t(p+1);
                // The cell's middle against the carried-on box, widened by the cell's own reach.
                const float px = low[0]+(x+.5f)*cell-origin[0], py = low[1]+(y+.5f)*cell-origin[1], pz = low[2]+(z+.5f)*cell-origin[2];
                const float along = px*axis[0]+py*axis[1]+pz*axis[2];
                if (along < pair.nearest-half || along > light.radius+half) continue;
                const float nearer = std::max(along-half,1.e-3f), farther = along+half;
                const float ax = px*across[0]+py*across[1]+pz*across[2], ay = px*upward[0]+py*upward[1]+pz*upward[2];
                // The squares of the frame the cell is seen in from the lamp, and whether any of them is marked.
                const float xl = ax-half, xh = ax+half, yl = ay-half, yh = ay+half, wide = 4/pair.tangent;
                const float x0 = (xl/(xl >= 0 ? farther : nearer))*wide+4, x1 = (xh/(xh >= 0 ? nearer : farther))*wide+4;
                const float y0 = (yl/(yl >= 0 ? farther : nearer))*wide+4, y1 = (yh/(yh >= 0 ? nearer : farther))*wide+4;
                if (x1 < 0 || x0 >= 8 || y1 < 0 || y0 >= 8) continue;
                {
                    const int from = std::max(0,int(std::floor(x0))), to = std::min(7,int(std::floor(x1)));
                    const uint64_t run = uint64_t(((1u<<(to+1))-1u) & ~((1u<<from)-1u));
                    uint64_t seen = 0;
                    for (int y = std::max(0,int(std::floor(y0))); y <= std::min(7,int(std::floor(y1))); ++y) seen |= run<<(8*y);
                    if (!(seen & pair.mask)) continue;
                }
                if (held[at] >= per_cell) { ++left_out; continue; }
                if (!held[at]) filled.push_back(uint32_t(at));
                named[at*per_cell+held[at]++] = uint16_t(p);
                ++names;
            }
        }
    }

    // The table: six records to a shadow. Three that carry a place in the world into the thing's frame as the lamp sees it: how far
    // across and up, each as a share of half the frame once divided by the third, which is how far along the way from the lamp to the
    // thing; the squares of the frame the thing shows in, two rows of eight to a number; the map's place on the sheet, the nearest and
    // farthest the thing comes to the lamp along that way, and the tangent of half its frame; the place of its map as it stood shut,
    // or less than nothing, the lamp's size, how far its own map has faded in, and how many maps the sheet holds to a row.
    // Then the cells: for each, where its list starts, and where each quarter of the lamps ends in it, eight bits apiece, for pixels
    // that share them out. And the lists: a name is where the shadow's records start and where its lamp's do among the frame's
    // emitters, each lamp's shadows together.
    static thread_local std::vector<float> table;
    static thread_local std::vector<uint32_t> cells;
    table.clear(); cells.assign(held.size()*2,0u);
    for (const auto& pair : pairs) {
        const auto& lamp = lamps[pair.lamp];
        const auto& light = data.lights[lamp.light];
        const auto row_of = [&](d3scene::Vec3 way,double scale) {
            const double from = -(double(way.x)*light.position.x+double(way.y)*light.position.y+double(way.z)*light.position.z);
            for (const double value : {way.x*scale,way.y*scale,way.z*scale,from*scale}) table.push_back(float(value));
        };
        row_of(pair.across,1/double(pair.tangent)); row_of(pair.upward,1/double(pair.tangent)); row_of(pair.axis,1);
        for (const float value : {float(pair.mask&0xffffu),float(pair.mask>>16&0xffffu),float(pair.mask>>32&0xffffu),float(pair.mask>>48&0xffffu),
            float(pair.tile),pair.nearest,pair.farthest,pair.tangent,float(pair.rest_tile),light.source_radius,lamp.weight,float(row)}) table.push_back(value);
    }
    for (const uint32_t at : filled) {
        uint16_t* const list = named.data()+size_t(at)*per_cell;
        const size_t count = held[at];
        const auto key = [&](uint16_t name) { const uint32_t light = lamps[pairs[name].lamp].light; return uint64_t(light&3u)<<32 | light; };
        for (size_t i = 1; i < count; ++i) {
            const uint16_t moved = list[i];
            const auto place = key(moved);
            size_t j = i;
            for (; j && key(list[j-1]) > place; --j) list[j] = list[j-1];
            list[j] = moved;
        }
        uint32_t ends[4] = {0,0,0,0};
        cells[size_t(at)*2] = uint32_t(cells.size()/2);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t light = lamps[pairs[list[i]].lamp].light;
            for (uint32_t quarter = light&3u; quarter < 4; ++quarter) ++ends[quarter];
            cells.push_back(uint32_t(list[i])*6u); cells.push_back(light*4u);
        }
        cells[size_t(at)*2+1] = ends[0] | ends[1]<<8 | ends[2]<<16 | ends[3]<<24;
    }
    const auto chosen = clock();

    // The maps: squares of one sheet, a pair to a square. One sheet is one place to draw to, however many maps are drawn.
    if (scene_mover_texture && (scene_mover_side != side || scene_mover_layers != row)) {
        glDeleteTextures(1,&scene_mover_texture); scene_mover_texture = 0;
        if (scene_mover_cover_texture) glDeleteTextures(1,&scene_mover_cover_texture);
        scene_mover_cover_texture = 0;
    }
    if (!scene_mover_cover_texture) {
        // Halved until a map is four texels wide: a patch is never asked wider than half of its map, and so nothing of one
        // map is ever blended into its neighbour's.
        glGenTextures(1,&scene_mover_cover_texture);
        glActiveTexture(GL_TEXTURE0+SceneMoverCoverUnit); glBindSampler(SceneMoverCoverUnit,0);
        glBindTexture(GL_TEXTURE_2D,scene_mover_cover_texture);
        int levels = 0;
        while ((side/2>>(levels+1)) >= 4) ++levels;
        for (int level = 0; level <= levels; ++level)
            glTexImage2D(GL_TEXTURE_2D,level,GL_RG16F,(side/2*row)>>level,(side/2*row)>>level,0,GL_RG,GL_HALF_FLOAT,nullptr);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,levels);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    }
    if (!scene_mover_texture) {
        scene_mover_side = side; scene_mover_layers = row;
        glGenTextures(1,&scene_mover_texture);
        glActiveTexture(GL_TEXTURE0+SceneMoverUnit); glBindSampler(SceneMoverUnit,0);
        glBindTexture(GL_TEXTURE_2D,scene_mover_texture);
        glTexImage2D(GL_TEXTURE_2D,0,GL_DEPTH_COMPONENT24,side*row,side*row,0,GL_DEPTH_COMPONENT,GL_UNSIGNED_INT,nullptr);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_COMPARE_MODE,GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_COMPARE_FUNC,GL_LEQUAL);
        glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    }
    if (!scene_mover_depth_sampler) {
        glGenSamplers(1,&scene_mover_depth_sampler);
        glSamplerParameteri(scene_mover_depth_sampler,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glSamplerParameteri(scene_mover_depth_sampler,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glSamplerParameteri(scene_mover_depth_sampler,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glSamplerParameteri(scene_mover_depth_sampler,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glSamplerParameteri(scene_mover_depth_sampler,GL_TEXTURE_COMPARE_MODE,GL_NONE);
    }
    PrepareSceneMoverProgram();

    GLint previous_framebuffer = 0, previous_viewport[4]{};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&previous_framebuffer);
    glGetIntegerv(GL_VIEWPORT,previous_viewport);
    const GLboolean clip = glIsEnabled(GL_CLIP_DISTANCE0), multisample = glIsEnabled(GL_MULTISAMPLE), blend = glIsEnabled(GL_BLEND);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    ShaderProgram* const previous_program = ShaderProgram::Current();
    if (!scene_mover_framebuffer) glGenFramebuffers(1,&scene_mover_framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_mover_framebuffer);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,scene_mover_texture,0);
    glDrawBuffer(GL_NONE);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Error("Moving shadow framebuffer incomplete");
    glViewport(0,0,side*row,side*row);
    glDisable(GL_CLIP_DISTANCE0); glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST); glDisable(GL_MULTISAMPLE);
    glEnable(GL_CULL_FACE); glCullFace(GL_BACK);
    // Set back like any caster, by the change of its depth across a receiver's filter.
    glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(SceneShadowSlopeBias,2);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glDepthMask(GL_TRUE);
    { const GLfloat lit = 1; glClearBufferfv(GL_DEPTH,0,&lit); }
    scene_mover_program.Use();

    // What each thing draws: the solid polygons of its parts, read out once however many lamps it is drawn for.
    struct Run { GLint first; GLsizei count; GLenum front; };
    struct Part { GLuint vao = 0; d3scene::Transform pose; std::vector<Run> runs; };
    struct Cast { bool read = false; std::vector<Part> parts; };
    static thread_local std::vector<Cast> cast;
    cast.assign(movers.size()*2,{});
    // as_shut: a door's parts where they stood when it stood shut, not where they are.
    const auto drawn = [&](uint32_t m,bool as_shut) -> const Cast& {
        auto& out = cast[size_t(m)*2+(as_shut ? 1 : 0)];
        if (out.read) return out;
        out.read = true;
        const size_t i = movers[m].instance;
        const auto& instance = data.model_instances[i];
        // One fixed level of detail, as in every other map: a shadow must not change shape because a camera moved.
        const auto& model = frame.resolvedModel(i,instance.lod_models[0]);
        if (!model.asset || model.modulation.alpha < .999f) return out;
        const auto id = model.asset->id();
        if (scene_models.size() <= id.slot) scene_models.resize(size_t(id.slot)+1);
        if (scene_models[id.slot].size() < model.parts.size()) scene_models[id.slot].resize(model.parts.size());
        for (size_t j = 0; j < model.parts.size(); ++j) {
            const auto& part = model.parts[j];
            const SceneDoorRest* const rest = as_shut ? &scene_door_rests[size_t(movers[m].rest)] : nullptr;
            if (rest ? j >= rest->cast.size() || !rest->cast[j] : !part.draw || !part.has_render_bounds) continue;
            if (movers[m].furnishing && still(part)) continue;
            const auto& asset = model.asset->geometry().parts[j];
            UploadSceneMesh(scene_models[id.slot][j],id,asset.geometry,&asset);
            const auto& gpu = scene_models[id.slot][j];
            Part made;
            made.vao = gpu.vao; made.pose = rest ? rest->poses[j] : d3scene::compose(instance.current,part.current);
            const bool reversed = d3scene::reversesWinding(made.pose);
            for (size_t polygon = 0; polygon < gpu.polygons.size(); ++polygon) {
                const auto range = gpu.polygons[polygon];
                if (!range.count) continue;
                const auto& surface = part.surface(asset,polygon);
                if (!SceneStopsLight(frame,surface)) continue;
                const GLenum front = surface.two_sided ? 0 : reversed ? GL_CW : GL_CCW;
                const GLint first = GLint(gpu.vertices.offset+range.offset);
                if (!made.runs.empty() && made.runs.back().front == front && made.runs.back().first+made.runs.back().count == first)
                    made.runs.back().count += GLsizei(range.count);
                else made.runs.push_back({first,GLsizei(range.count),front});
            }
            if (!made.runs.empty()) out.parts.push_back(std::move(made));
        }
        return out;
    };
    static thread_local std::vector<GLint> firsts;
    static thread_local std::vector<GLsizei> counts;
    unsigned calls = 0;
    for (size_t p = 0; p < pairs.size(); ++p) {
        const auto& pair = pairs[p];
        const auto& light = data.lights[lamps[pair.lamp].light];
        const auto& across = pair.across;
        const auto& upward = pair.upward;
        glUniform4f(scene_mover_uniforms.emitter,light.position.x,light.position.y,light.position.z,pair.farthest);
        glUniform4f(scene_mover_uniforms.across,across.x,across.y,across.z,pair.nearest);
        glUniform4f(scene_mover_uniforms.upward,upward.x,upward.y,upward.z,pair.tangent);
        glUniform3f(scene_mover_uniforms.toward,pair.axis.x,pair.axis.y,pair.axis.z);
        for (int pass = 0; pass < (pair.rest_tile >= 0 ? 2 : 1); ++pass) {
        const int tile = pass ? pair.rest_tile : pair.tile;
        glViewport(GLint(tile%row)*side,GLint(tile/row)*side,side,side);
        for (const auto& part : drawn(pair.mover,pass != 0).parts) {
            const auto& t = part.pose;
            const GLfloat matrix[16] = {t.right.x,t.right.y,t.right.z,0,t.up.x,t.up.y,t.up.z,0,
                t.forward.x,t.forward.y,t.forward.z,0,t.position.x,t.position.y,t.position.z,1};
            glUniform4fv(scene_mover_uniforms.model,4,matrix);
            glBindVertexArray(part.vao);
            for (const GLenum front : {GLenum(GL_CCW),GLenum(GL_CW),GLenum(0)}) {
                firsts.clear(); counts.clear();
                for (const auto& run : part.runs) if (run.front == front) { firsts.push_back(run.first); counts.push_back(run.count); }
                if (firsts.empty()) continue;
                if (front) { glEnable(GL_CULL_FACE); glFrontFace(front); } else glDisable(GL_CULL_FACE);
                glMultiDrawArrays(GL_TRIANGLES,firsts.data(),counts.data(),GLsizei(firsts.size()));
                ++calls;
            }
        }
        }
    }
    glDisable(GL_CULL_FACE); glFrontFace(GL_CCW);
    glDisable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(0,0);
    if (SceneMoverCoverRequested() && softness > 0) {
        // The smaller copies, of the rows of the sheet that hold maps.
        GLboolean mask[4]; glGetBooleanv(GL_COLOR_WRITEMASK,mask);
        glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE); glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE);
        if (!scene_mover_cover_framebuffer) {
            glGenFramebuffers(1,&scene_mover_cover_framebuffer);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_mover_cover_framebuffer);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_mover_cover_framebuffer);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,scene_mover_cover_texture,0);
        int tiles = 0;
        for (const auto& pair : pairs) tiles = std::max(tiles,std::max(pair.tile,pair.rest_tile)+1);
        glViewport(0,0,side/2*row,side/2*((tiles+row-1)/row));
        glActiveTexture(GL_TEXTURE0+SceneMoverUnit+1);
        glBindSampler(SceneMoverUnit+1,scene_mover_depth_sampler);
        glBindTexture(GL_TEXTURE_2D,scene_mover_texture);
        scene_mover_cover_program.Use();
        glBindVertexArray(GL_GetFramebufferVAO());
        glDrawArrays(GL_TRIANGLES,0,3);
        glActiveTexture(GL_TEXTURE0+SceneMoverCoverUnit); glBindSampler(SceneMoverCoverUnit,0);
        glBindTexture(GL_TEXTURE_2D,scene_mover_cover_texture);
        glGenerateMipmap(GL_TEXTURE_2D);
        glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
        glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
        glColorMask(mask[0],mask[1],mask[2],mask[3]);
    }
    glBindVertexArray(0);
    Enable(GL_BLEND,blend); Enable(GL_SCISSOR_TEST,scissor); Enable(GL_MULTISAMPLE,multisample); Enable(GL_CLIP_DISTANCE0,clip);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,GLuint(previous_framebuffer));
    glViewport(previous_viewport[0],previous_viewport[1],previous_viewport[2],previous_viewport[3]);
    if (previous_program) previous_program->Use(); else ShaderProgram::ClearBinding();

    if (!scene_mover_table_buffer) { glGenBuffers(1,&scene_mover_table_buffer); glGenTextures(1,&scene_mover_table_texture); }
    glActiveTexture(GL_TEXTURE0+SceneMoverUnit+2); glBindSampler(SceneMoverUnit+2,0);
    glBindTexture(GL_TEXTURE_BUFFER,scene_mover_table_texture);
    glBindBuffer(GL_TEXTURE_BUFFER,scene_mover_table_buffer);
    glBufferData(GL_TEXTURE_BUFFER,table.size()*sizeof(float),table.data(),GL_STREAM_DRAW);
    glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,scene_mover_table_buffer);
    if (!scene_mover_cell_buffer) { glGenBuffers(1,&scene_mover_cell_buffer); glGenTextures(1,&scene_mover_cell_texture); }
    glActiveTexture(GL_TEXTURE0+SceneMoverUnit+3); glBindSampler(SceneMoverUnit+3,0);
    glBindTexture(GL_TEXTURE_BUFFER,scene_mover_cell_texture);
    glBindBuffer(GL_TEXTURE_BUFFER,scene_mover_cell_buffer);
    glBufferData(GL_TEXTURE_BUFFER,cells.size()*sizeof(uint32_t),cells.data(),GL_STREAM_DRAW);
    glTexBuffer(GL_TEXTURE_BUFFER,GL_RG32UI,scene_mover_cell_buffer);
    glBindBuffer(GL_TEXTURE_BUFFER,0);
    scene_mover_grid[0] = low[0]; scene_mover_grid[1] = low[1]; scene_mover_grid[2] = low[2]; scene_mover_grid[3] = 1/cell;
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    scene_mover_ready = true;
    if (AutomatedCapturePending()) {
        std::string first;
        for (size_t p = 0; p < pairs.size() && p < 64; ++p) {
            char text[64];
            const auto& instance = data.model_instances[movers[pairs[p].mover].instance];
            const auto* owner = instance.has_owner ? frame.objectIndices().find(instance.owner) : nullptr;
            snprintf(text,sizeof(text),"%s%u>%u(%d):%.3f/%.1f/%.2f",p ? "," : "",unsigned(lamps[pairs[p].lamp].light),unsigned(movers[pairs[p].mover].instance),
                owner ? int(data.objects[owner->second].type) : -1,pairs[p].given,movers[pairs[p].mover].radius,pairs[p].tangent);
            first += text;
        }
        unsigned shut = 0;
        for (const auto& rest : scene_door_rests) shut += rest.shut;
        AutomatedCaptureLog("mover shadows: doors kept as shut %u (shut now %u, shadows of those that are not %u), "
            "lamps with maps %u, things %u, shadows wanted %u drawn %u, cells naming any %u (names %u, left out %u), "
            "table %u records, draws %u, chosen in %.3f ms, drawn in %.3f ms; lamp>thing:given/radius %s",
            unsigned(scene_door_rests.size()),shut,rested,
            unsigned(lamps.size()),unsigned(movers.size()),unsigned(wanted),unsigned(pairs.size()),unsigned(filled.size()),names,left_out,
            unsigned(table.size()/4),calls,std::chrono::duration<double,std::milli>(chosen-started).count(),
            std::chrono::duration<double,std::milli>(clock()-chosen).count(),first.c_str());
    }
}
