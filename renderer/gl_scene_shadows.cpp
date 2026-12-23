// Descent 3MASTERED - GPL-3.0-or-later
//
// Shadow maps for dynamic emitters.
//
// A shadowed emitter owns six layers of one depth array: a cube around the
// emitter, axis-aligned in world space. The maps are a property of the
// published frame, not of a view: they are drawn once, from the emitter, with
// casters found around the emitter. What any camera can see plays no part, so
// an off-screen robot still casts and a turning camera changes nothing.
//
// No emitter, caster or receiver is treated differently because of which
// camera is looking. A view only decides whether a map gets drawn at all: a
// map is drawn when the first view that will sample it arrives. A view whose
// eye sits at an emitter never samples that emitter's map, because everything
// such a view rasterizes is by construction visible from the emitter. That is
// evaluated per view in the receiving shader, from that view's own eye.
//
// A caster is a solid surface whose front faces the emitter. The mine and its
// bodies are closed, so from open space a front is always met first and the
// rule loses nothing. It is what lets an emitter that is not in open space
// behave as its light does without shadows: a blast lying in the plane of the
// wall it struck, or a glow at the heart of a body, is not sealed in by the
// back of that wall or body, and still lights it.
//
// Three things keep a lit surface from shadowing itself or its neighbour, and
// tools/shadow-lab holds the room and the ray-traced prediction that show each
// is needed. The receiver compares from a point stepped off its own plane, so
// its own depth slope cannot reach it. Each caster is drawn set back by its
// depth slope across the receiver's filter, so a tap that crosses a crease
// onto a grazing neighbour does not find that neighbour in front. And the
// receiver asks about a point its triangle covers, never the extrapolated
// centre of a partly covered multisampled pixel. A wall of the mine with the
// emitter behind its plane is simply unlit by it: next to the edge it shares
// with a lit wall, the map cannot tell the two apart.
//
// Receivers need no separate pass or list. Every lit surface already evaluates
// each emitter in sceneEmitterAttenuation; a shadowed emitter's record names
// its slot, and the same shader multiplies in that emitter's visibility. Walls,
// terrain and models therefore receive alike, diffuse and specular together,
// before the illumination clamp and before fog. Baked light is never touched.
#include "gl_local.h"
#include "SceneView.h"
#include "SceneLighting.h"
#include "SceneTerrain.h"
#include "gameloop.h"
#include "args.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

// Capture-only attribution of a frame's map drawing: the time spent gathering
// what each emitter's maps are to hold, comparing it with what they hold, and
// handing the card what is to be drawn anew; and how much was gathered.
static double shadow_gather_ms, shadow_compare_ms, shadow_submit_ms;
static double shadow_fixed_ms, shadow_cover_ms, shadow_push_ms;
static unsigned shadow_instances_seen, shadow_instances_near, shadow_parts_seen;
static unsigned shadow_runs_read, shadow_runs_kept, shadow_batches_spared;
static unsigned shadow_batches_fixed, shadow_batches_models, shadow_groups_fixed, shadow_groups_models;

extern int Last_texel_unit_set;

namespace {
int ShadowSetting(const char* name,int fallback,int low,int high) {
    const int at = FindArg(const_cast<char*>(name));
    if (!at || at+1 >= MAX_ARGS) return fallback;
    return std::max(low,std::min(high,std::atoi(GameArgs[at+1])));
}
bool SameLight(const d3scene::LightId& a,const d3scene::LightId& b) {
    return a.source == b.source && a.owner == b.owner && a.channel == b.channel;
}
float Distance(d3scene::Vec3 a,d3scene::Vec3 b) {
    const float x = a.x-b.x, y = a.y-b.y, z = a.z-b.z;
    return std::sqrt(x*x+y*y+z*z);
}
// A running digest of what is drawn into a face of a shadow map.
uint64_t Blend(uint64_t digest,uint64_t value) {
    digest ^= value+0x9e3779b97f4a7c15ull+(digest<<6)+(digest>>2);
    digest *= 0xff51afd7ed558ccdull;
    return digest^(digest>>33);
}
uint64_t Blend(uint64_t digest,float value) {
    uint32_t bits; std::memcpy(&bits,&value,sizeof(bits));
    return Blend(digest,uint64_t(bits));
}
uint64_t Holds(d3scene::AssetId id) { return Blend(Blend(Blend(1,id.lifetime),id.revision),uint64_t(id.slot)); }
// Seconds for shadowing to arrive at, or leave, an emitter that existed before
// the budget reached it. A newly created emitter is shadowed from its first frame.
constexpr float ShadowFadeIn = .12f, ShadowFadeOut = .2f;
}

bool GL4Renderer::SceneShadowsRequested() const {
    return OpenGL_preferred_state.dynamic_shadows;
}

// How an emitter's light falls off as a surface turns from it: zero when it
// does not, the game's own rule; otherwise the power p in 1-(1-cosine)^p.
// It belongs with shadows: without them nothing tells which way a face is
// turned, and light falls on both sides of it alike.
float GL4Renderer::SceneLightFacing() const {
    static const float power = [] {
        const int at = FindArg(const_cast<char*>("-light-facing"));
        return at && at+1 < MAX_ARGS ? std::max(.25f,std::min(float(std::atof(GameArgs[at+1])),16.f)) : 1.f;
    }();
    return OpenGL_preferred_state.light_angle_falloff && SceneShadowsRequested() ? power : 0.f;
}

// Scales every emitter's size. Zero gives the hard-edged shadows of a point,
// and so does the setting when it is off: the scale goes to the receiving
// shader with each view, so the choice takes hold at once.
float GL4Renderer::SceneShadowSoftness() const {
    static const float softness = [] {
        const int at = FindArg(const_cast<char*>("-shadow-softness"));
        return at && at+1 < MAX_ARGS ? std::max(0.f,std::min(float(std::atof(GameArgs[at+1])),8.f)) : 1.f;
    }();
    return OpenGL_preferred_state.soft_shadows ? softness : 0.f;
}

float GL4Renderer::SceneImageOpen(const d3scene::ImageAsset& image) {
    // At its full size: a small copy of it may have lost its holes. What is as clear as this is not drawn at all.
    const auto& bytes = image.pixels(0);
    const size_t count = size_t(image.extent(0).width)*image.extent(0).height;
    size_t open = 0;
    if (image.format() == d3scene::ImageFormat::RGBA8) {
        for (size_t i = 0; i < count && i*4+3 < bytes.size(); ++i) open += bytes[i*4+3] < 3;
    } else {
        const uint16_t mask = image.format() == d3scene::ImageFormat::ARGB4444 ? 0xf000 : 0x8000;
        for (size_t i = 0; i < count && i*2+1 < bytes.size(); ++i) {
            uint16_t texel; std::memcpy(&texel,bytes.data()+i*2,2);
            open += !(texel&mask);
        }
    }
    return count ? float(double(open)/double(count)) : 0;
}

bool GL4Renderer::SceneStopsLight(const d3scene::Presentation& frame,const d3scene::SurfaceBinding& surface) {
    const auto& policy = surface.material;
    if (!surface.draw_surface || !policy.writesSolidDepth()) return false;
    if (policy.texture_alpha == d3scene::TextureAlpha::Ignore) return true;
    static const bool by_mark = FindArg("-scene-shadow-holes-by-mark") != 0;  // as it was, for comparison
    // One that shows another view's picture has no picture of its own to look at.
    if (by_mark || !surface.color_image || surface.view_image_slot) return false;
    const auto& image = frame.image(surface.color_image);
    auto& known = scene_image_holes[surface.color_image];
    // A map holds a surface whole or not at all, so one with a few pinholes is held.
    if (!(known.image == image.id())) known = {image.id(),SceneImageOpen(image) > .1f};
    return !known.holes;
}

// Prototype, off unless asked for: light from a shadowed emitter reaches
// places it cannot see by way of the surfaces it can.
bool GL4Renderer::SceneBounceRequested() const {
    // Where the lamps light and their light is kept, the walls' own links carry it instead.
    return OpenGL_preferred_state.dynamic_bounce && SceneShadowsRequested() && !SceneLampBounceRequested();
}

// What the shared text is told of the volumes that light an emitter's surroundings give back is held in.
std::string GL4Renderer::SceneBounceDefinitions(float offset) const {
    return "#define SCENE_BOUNCE_CELLS "+std::to_string(SceneBounceCells())+".0\n#define SCENE_BOUNCE_SLOTS "+
        std::to_string(SceneBounceLightCapacity)+".0\n#define SCENE_BOUNCE_ALBEDO "+std::to_string(SceneBounceAlbedo())+
        "\n#define SCENE_BOUNCE_OFFSET "+std::to_string(offset)+"\n#define SCENE_BOUNCE_GAIN 1.0\n#define SCENE_BOUNCE_DEBUG "+
        (FindArg("-capture-frame") && FindArg("-scene-bounce-debug") ? "1" : "0")+"\n";
}
// The share of light a surface gives back. The maps hold no colour, so every
// surface is taken to be the same middling grey.
float GL4Renderer::SceneBounceAlbedo() const {
    static const float albedo = [] {
        const int at = FindArg(const_cast<char*>("-bounce-albedo"));
        return at && at+1 < MAX_ARGS ? std::max(0.f,std::min(float(std::atof(GameArgs[at+1])),1.f)) : .5f;
    }();
    return albedo;
}

int GL4Renderer::SceneBouncePoints() const {
    static const int side = ShadowSetting("-bounce-points",8,2,32);
    return side;
}

int GL4Renderer::SceneBounceCells() const {
    static const int side = ShadowSetting("-bounce-cells",12,4,64);
    return side;
}

void GL4Renderer::DestroySceneShadows() {
    scene_bounce_point_program.Destroy(); scene_bounce_join_program.Destroy(); scene_bounce_volume_program.Destroy();
    if (scene_bounce_volume[0]) glDeleteTextures(2,scene_bounce_volume);
    if (scene_bounce_points[0]) glDeleteTextures(2,scene_bounce_points);
    if (scene_bounce_looks[0]) glDeleteTextures(2,scene_bounce_looks);
    if (scene_bounce_framebuffers[0]) glDeleteFramebuffers(4,scene_bounce_framebuffers);
    if (scene_bounce_extents) glDeleteTextures(1,&scene_bounce_extents);
    scene_bounce_volume[0] = scene_bounce_volume[1] = scene_bounce_points[0] = scene_bounce_points[1] = scene_bounce_extents = 0;
    scene_bounce_looks[0] = scene_bounce_looks[1] = 0;
    for (GLuint& framebuffer : scene_bounce_framebuffers) framebuffer = 0;
    scene_shadow_program.Destroy();
    if (scene_shadow_texture) glDeleteTextures(1,&scene_shadow_texture);
    if (scene_shadow_framebuffer) glDeleteFramebuffers(1,&scene_shadow_framebuffer);
    if (scene_shadow_depth_sampler) glDeleteSamplers(1,&scene_shadow_depth_sampler);
    scene_shadow_texture = scene_shadow_framebuffer = scene_shadow_depth_sampler = 0;
    scene_shadow_side = scene_shadow_budget = 0;
    scene_shadow_sequence = UINT64_MAX; scene_shadow_lifetime = scene_shadow_state_lifetime = 0;
    scene_shadow_slots = {};
    scene_shadow_known_lights.clear(); scene_shadow_codes.clear();
    DestroySceneLampCache();
    DestroySceneMoverShadows();
    DestroySceneCockpit();
}

void GL4Renderer::BindSceneShadows() {
    if (!scene_shadow_texture) return;
    glActiveTexture(GL_TEXTURE15);
    glBindSampler(15,0);
    glBindTexture(GL_TEXTURE_2D_ARRAY,scene_shadow_texture);
    glActiveTexture(GL_TEXTURE0+SceneShadowDepthUnit);
    glBindSampler(SceneShadowDepthUnit,scene_shadow_depth_sampler);
    glBindTexture(GL_TEXTURE_2D_ARRAY,scene_shadow_texture);
    if (scene_bounce_volume[0]) {
        glActiveTexture(GL_TEXTURE0+SceneBounceUnit);
        glBindSampler(SceneBounceUnit,0);
        glBindTexture(GL_TEXTURE_2D,scene_bounce_volume[0]);
        glActiveTexture(GL_TEXTURE0+SceneBounceUnit+1);
        glBindSampler(SceneBounceUnit+1,0);
        glBindTexture(GL_TEXTURE_2D_ARRAY,scene_bounce_extents);
        glActiveTexture(GL_TEXTURE0+SceneBounceUnit+2);
        glBindSampler(SceneBounceUnit+2,0);
        glBindTexture(GL_TEXTURE_2D,scene_bounce_volume[1]);
    }
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
}

// The maps themselves, as many and as large as the lighting asks for.
void GL4Renderer::MakeSceneShadowMaps() {
    // Lit by its lamps, a room has many emitters at once, and they stay where
    // they are: more maps, each of them smaller. A size or a count asked for
    // by name holds whatever lights the rooms. The maps are made again when
    // the choice changes, and every emitter then draws its own anew.
    static const int stated_side = ShadowSetting("-shadow-resolution",0,64,4096);
    static const int stated_budget = ShadowSetting("-shadow-lights",0,1,SceneShadowLightCapacity);
    const bool lamps = OpenGL_preferred_state.lamp_lighting;
    const int side = stated_side ? stated_side : lamps ? 512 : 1024, count = stated_budget ? stated_budget : lamps ? 64 : 8;
    if (scene_shadow_texture && (side != scene_shadow_side || count != scene_shadow_budget)) {
        glDeleteTextures(1,&scene_shadow_texture); glDeleteFramebuffers(1,&scene_shadow_framebuffer);
        glDeleteSamplers(1,&scene_shadow_depth_sampler);
        scene_shadow_texture = scene_shadow_framebuffer = scene_shadow_depth_sampler = 0;
        scene_shadow_slots = {}; scene_shadow_known_lights.clear();
    }
    if (!scene_shadow_texture) {
        scene_shadow_side = side; scene_shadow_budget = count;
        glGenTextures(1,&scene_shadow_texture);
        glActiveTexture(GL_TEXTURE15); glBindSampler(15,0);
        glBindTexture(GL_TEXTURE_2D_ARRAY,scene_shadow_texture);
        glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_DEPTH_COMPONENT24,scene_shadow_side,scene_shadow_side,
            6*scene_shadow_budget,0,GL_DEPTH_COMPONENT,GL_UNSIGNED_INT,nullptr);
        // Hardware comparison with linear filtering: each tap is already a
        // bilinear blend of four depth tests.
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_COMPARE_MODE,GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_COMPARE_FUNC,GL_LEQUAL);
        glGenSamplers(1,&scene_shadow_depth_sampler);
        glSamplerParameteri(scene_shadow_depth_sampler,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glSamplerParameteri(scene_shadow_depth_sampler,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glSamplerParameteri(scene_shadow_depth_sampler,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glSamplerParameteri(scene_shadow_depth_sampler,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glSamplerParameteri(scene_shadow_depth_sampler,GL_TEXTURE_COMPARE_MODE,GL_NONE);
        glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
        GLint previous = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&previous);
        glGenFramebuffers(1,&scene_shadow_framebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_shadow_framebuffer);
        glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,scene_shadow_texture,0,0);
        glDrawBuffer(GL_NONE);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            Error("Dynamic shadow framebuffer incomplete");
        // Until an emitter draws into a layer, everything in it is lit.
        const GLfloat lit = 1;
        for (int layer = 0; layer < 6*scene_shadow_budget; ++layer) {
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,scene_shadow_texture,0,layer);
            glDepthMask(GL_TRUE); glDisable(GL_SCISSOR_TEST);
            glClearBufferfv(GL_DEPTH,0,&lit);
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,GLuint(previous));
    }
}

void GL4Renderer::PrepareSceneShadows(const d3scene::Presentation& frame) {
    const auto& data = frame.data();
    if (scene_shadow_lifetime == data.scene_lifetime && scene_shadow_sequence == data.sequence) return;
    scene_shadow_lifetime = data.scene_lifetime; scene_shadow_sequence = data.sequence;
    scene_shadow_codes.assign(data.lights.size(),0.f);
    scene_shadow_faces_drawn = scene_shadow_faces_kept = scene_shadow_draws = 0;
    scene_shadow_faces_partial = 0; scene_shadow_vertices = scene_shadow_texels = 0;
    shadow_gather_ms = shadow_compare_ms = shadow_submit_ms = 0;
    shadow_fixed_ms = shadow_cover_ms = shadow_push_ms = 0;
    shadow_instances_seen = shadow_instances_near = shadow_parts_seen = 0;
    shadow_runs_read = shadow_runs_kept = shadow_batches_spared = 0;
    shadow_batches_fixed = shadow_batches_models = shadow_groups_fixed = shadow_groups_models = 0;
    // Only a published game world names a focus. Menus, previews and readiness
    // scenes pass through without disturbing the world's slots.
    if (!SceneShadowsRequested() || !data.has_shadow_focus ||
        data.lighting_quality != d3scene::LightingQuality::Pixel) return;
    PERF_MARKER_SCOPE("Scene.Shadows");

    MakeSceneShadowMaps();

    const double elapsed = data.simulation_time-scene_shadow_time;
    const bool continuous = scene_shadow_state_lifetime == data.scene_lifetime && elapsed >= 0 && elapsed < .5;
    if (!continuous) { scene_shadow_slots = {}; scene_shadow_known_lights.clear(); }
    scene_shadow_state_lifetime = data.scene_lifetime; scene_shadow_time = data.simulation_time;
    const float step = continuous ? float(elapsed) : 0.f;
    // Bounced light settles over a twentieth of a second. What is gathered is
    // a sum over a few thousand looks through the maps, and as an emitter
    // moves, a look slipping past an edge changes the sum by a step; spread
    // over a few frames the steps are not seen, and neither is the delay.
    scene_bounce_share = continuous && step > 0 ? 1.f-std::exp(-step/.05f) : 1.f;
    auto& slots = scene_shadow_slots;
    const auto budget = size_t(scene_shadow_budget);

    const bool lamps = OpenGL_preferred_state.lamp_lighting;
    // Rank emitters by how much their shadows can matter around the watcher.
    // Nothing here depends on a camera's direction or on what it can see.
    struct Candidate { float score; uint32_t light; };
    static thread_local std::vector<Candidate> candidates;
    candidates.clear();
    // Capture-only attribution controls: the receiving programs stay the same
    // while no emitter, or only the ship's beam, is given a map.
    const bool capture_controls = AutomatedCaptureFrameIndex() >= 0;
    const bool no_shadows = capture_controls && FindArg("-capture-shadow-none");
    const bool beam_only = capture_controls && FindArg("-capture-shadow-beam-only");
    for (uint32_t i = 0; i < data.lights.size() && !no_shadows; ++i) {
        const auto& light = data.lights[i];
        if (beam_only && !light.headlight) continue;
        // Named while a choice of lighting waits, and not lit yet: it takes no map from what is.
        if (!lamps && light.area > 0) continue;
        const float peak = std::max({std::fabs(light.color.x),std::fabs(light.color.y),std::fabs(light.color.z)});
        if (!(light.radius > 4*SceneShadowNear) || !(peak > .02f)) continue;
        const float distance = Distance(light.position,data.shadow_focus);
        const float limit = light.radius+200.f;
        if (distance >= limit) continue;
        // Nearness to the watcher counts for an emitter and never against it:
        // the ship's own beam, which starts where the watcher is, is ranked
        // like any other emitter of its strength and reach.
        float score = peak*std::min(light.radius,100.f)/(25.f+distance)*(1.f-distance/limit);
        // Residency is sticky: a slightly better newcomer does not evict.
        for (size_t s = 0; s < budget; ++s)
            if (slots[s].used && SameLight(slots[s].id,light.id)) { score *= 1.5f; break; }
        candidates.push_back({score,i});
    }
    std::stable_sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b) { return a.score > b.score; });
    if (AutomatedCapturePending()) {
        // How many emitters there were to choose among, and how steeply what they offer falls away.
        std::string scores;
        for (size_t i = 0; i < candidates.size() && i < 32; ++i) {
            char text[48];
            snprintf(text,sizeof(text),"%s%.3f/%.0f",i ? "," : "",candidates[i].score,data.lights[candidates[i].light].radius);
            scores += text;
        }
        AutomatedCaptureLog("shadow candidates lights=%u wanted=%u budget=%u score/radius=%s",unsigned(data.lights.size()),
            unsigned(candidates.size()),unsigned(budget),scores.c_str());
    }
    if (candidates.size() > budget) candidates.resize(budget);

    // Residents keep their slot while wanted. One that drops out of the budget
    // fades before its slot is reused; one whose emitter is gone leaves at once.
    for (size_t s = 0; s < budget; ++s) {
        auto& slot = slots[s];
        if (!slot.used) continue;
        const auto wanted = std::find_if(candidates.begin(),candidates.end(),[&](const Candidate& c) {
            return SameLight(data.lights[c.light].id,slot.id);
        });
        if (wanted != candidates.end()) {
            slot.light = int(wanted->light);
            slot.weight = std::min(1.f,slot.weight+step/ShadowFadeIn);
            candidates.erase(wanted);
            continue;
        }
        const auto alive = std::find_if(data.lights.begin(),data.lights.end(),[&](const d3scene::Light& light) {
            return SameLight(light.id,slot.id);
        });
        slot.weight -= step/ShadowFadeOut;
        if (alive == data.lights.end() || slot.weight <= 0) slot = {};
        else slot.light = int(alive-data.lights.begin());
    }
    for (const auto& candidate : candidates) {
        const auto free = std::find_if(slots.begin(),slots.begin()+budget,[](const SceneShadowSlot& slot) { return !slot.used; });
        if (free == slots.begin()+budget) break;
        const auto& id = data.lights[candidate.light].id;
        const bool known = std::any_of(scene_shadow_known_lights.begin(),scene_shadow_known_lights.end(),
            [&](const d3scene::LightId& other) { return SameLight(other,id); });
        free->used = true; free->id = id; free->light = int(candidate.light);
        free->weight = known && continuous ? std::min(1.f,step/ShadowFadeIn) : 1.f;
    }
    scene_shadow_known_lights.clear();
    for (const auto& light : data.lights) scene_shadow_known_lights.push_back(light.id);
    for (size_t s = 0; s < budget; ++s) {
        auto& slot = slots[s];
        slot.drawn = false;
        if (slot.used && slot.weight > 0)
            scene_shadow_codes[size_t(slot.light)] = float(s+1)+.5f*std::min(1.f,slot.weight);
    }
}

// Draw this frame's maps when the first view to sample them asks: one for
// every emitter holding a slot, wherever it stands, a view's own eye included.
void GL4Renderer::DrawSceneShadows(const d3scene::Presentation& frame) {
    const auto& data = frame.data();
    if (scene_shadow_lifetime != data.scene_lifetime || scene_shadow_sequence != data.sequence || !scene_shadow_texture) return;
    bool restore = false;
    GLint previous_framebuffer = 0, previous_viewport[4]{};
    GLboolean clip = GL_FALSE;
    ShaderProgram* previous_program = nullptr;
    for (size_t s = 0; s < size_t(scene_shadow_budget); ++s) {
        auto& slot = scene_shadow_slots[s];
        if (!slot.used || !(slot.weight > 0) || slot.drawn || slot.light < 0 || size_t(slot.light) >= data.lights.size()) continue;
        if (!restore) {
            PERF_MARKER_SCOPE("Scene.Shadows.State");
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&previous_framebuffer);
            glGetIntegerv(GL_VIEWPORT,previous_viewport);
            clip = glIsEnabled(GL_CLIP_DISTANCE0);
            previous_program = ShaderProgram::Current();
            restore = true;
        }
        PERF_MARKER_SCOPE("Scene.Shadows.Draw");
        RasterSceneShadow(frame,int(s));
        // A volume left from before the setting was last off is not carried on.
        if (SceneBounceRequested() && int(s) < SceneBounceLightCapacity) { GatherSceneBounce(frame,int(s)); slot.bounced = true; }
        else slot.bounced = false;
        slot.drawn = true;
    }
    if (AutomatedCapturePending() && restore)
        AutomatedCaptureLog("shadow maps faces drawn=%u kept=%u draws=%u partial=%u vertices=%llu texels=%llu of %llu",scene_shadow_faces_drawn,
            scene_shadow_faces_kept,scene_shadow_draws,scene_shadow_faces_partial,static_cast<unsigned long long>(scene_shadow_vertices),
            static_cast<unsigned long long>(scene_shadow_texels),
            static_cast<unsigned long long>(scene_shadow_faces_drawn)*uint64_t(scene_shadow_side)*uint64_t(scene_shadow_side));
    if (AutomatedCapturePending() && restore)
        AutomatedCaptureLog("shadow maps cpu gather=%.3f compare=%.3f submit=%.3f ms batches fixed=%u models=%u draws fixed=%u models=%u",
            shadow_gather_ms,shadow_compare_ms,shadow_submit_ms,shadow_batches_fixed,shadow_batches_models,shadow_groups_fixed,shadow_groups_models);
    if (AutomatedCapturePending() && restore)
        AutomatedCaptureLog("shadow maps gather fixed=%.3f cover=%.3f push=%.3f ms instances seen=%u near=%u parts=%u run lists read=%u kept=%u spared=%u",
            shadow_fixed_ms,shadow_cover_ms,shadow_push_ms,shadow_instances_seen,shadow_instances_near,shadow_parts_seen,
            shadow_runs_read,shadow_runs_kept,shadow_batches_spared);
    if (!restore) return;
    glBindVertexArray(0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,GLuint(previous_framebuffer));
    glViewport(previous_viewport[0],previous_viewport[1],previous_viewport[2],previous_viewport[3]);
    if (clip) glEnable(GL_CLIP_DISTANCE0);
    if (previous_program) previous_program->Use(); else ShaderProgram::ClearBinding();
}

// The program a map is drawn with: a caster's place as one face of the cube about an emitter sees it.
void GL4Renderer::PrepareSceneShadowProgram() {
    if (scene_shadow_program.Settled()) return;
    if (!scene_shadow_program.AttachSource(R"GLSL(#version 330 core
layout(location=0) in vec3 position;
uniform vec4 model[4];  // right, up, forward, origin
uniform vec4 emitter;   // world position, far distance
uniform vec2 lens;      // near distance, tangent of half the field of view
uniform int face;
void main() {
    vec3 world = model[3].xyz+model[0].xyz*position.x+model[1].xyz*position.y+model[2].xyz*position.z;
    vec3 p = world-emitter.xyz;
    // The same face frames the receiving shader selects from a direction.
    vec3 v = face == 0 ? vec3(-p.z,-p.y,p.x) : face == 1 ? vec3(p.z,-p.y,-p.x) :
             face == 2 ? vec3(p.x,p.z,p.y) : face == 3 ? vec3(p.x,-p.z,-p.y) :
             face == 4 ? vec3(p.x,-p.y,p.z) : vec3(-p.x,-p.y,-p.z);
    float n = lens.x, f = emitter.w;
    gl_Position = vec4(v.xy/lens.y,((f+n)*v.z-2.0*f*n)/(f-n),v.z);
})GLSL",R"GLSL(#version 330 core
void main() {}
)GLSL")) return;
    scene_shadow_model = scene_shadow_program.FindUniform("model[0]");
    scene_shadow_light = scene_shadow_program.FindUniform("emitter");
    scene_shadow_face = scene_shadow_program.FindUniform("face");
    scene_shadow_program.Use();
    glUniform2f(scene_shadow_program.FindUniform("lens"),SceneShadowNear,SceneShadowSpread);
}

void GL4Renderer::RasterSceneShadow(const d3scene::Presentation& frame,int slot_index) {
    const auto clock = [] { return std::chrono::steady_clock::now(); };
    const auto since = [](std::chrono::steady_clock::time_point from,std::chrono::steady_clock::time_point to) {
        return std::chrono::duration<double,std::milli>(to-from).count();
    };
    const auto started = clock();
    const auto& data = frame.data();
    const auto& slot = scene_shadow_slots[size_t(slot_index)];
    const auto& light = data.lights[size_t(slot.light)];
    const auto origin = light.position;
    // Capture-only reference: every caster into every face, nothing culled.
    // The image must not change, or the culling below dropped a real caster.
    const bool everything = FindArg("-capture-frame") && FindArg("-scene-shadow-all-casters-reference");
    const auto near_bounds = [&](const d3scene::Bounds& b) {
        if (everything) return true;
        // Two at a time: given a list, max is a call and a loop, and this is
        // asked of every model for every emitter with a map.
        const float x = std::max(std::max(b.minimum.x-origin.x,origin.x-b.maximum.x),0.f);
        const float y = std::max(std::max(b.minimum.y-origin.y,origin.y-b.maximum.y),0.f);
        const float z = std::max(std::max(b.minimum.z-origin.z,origin.z-b.maximum.z),0.f);
        return x*x+y*y+z*z <= light.radius*light.radius;
    };

    // A spot only lights the cube faces its cone overlaps. A square face fits
    // inside a cone of half-angle acos(1/sqrt 3) about its axis; a face is
    // needed unless the two cones are disjoint. The margin covers the filter.
    unsigned lit_faces = 63;
    if (light.directional && light.cone > -1.f && !everything) {
        const float cone = std::max(-1.f,std::min(light.cone,1.f));
        const float limit = cone*.57735027f-std::sqrt(1-cone*cone)*.81649658f-.05f;
        const auto d = light.direction;
        const float axis[6] = {d.x,-d.x,d.y,-d.y,d.z,-d.z};
        lit_faces = 0;
        for (int face = 0; face < 6; ++face) if (axis[face] >= limit) lit_faces |= 1u<<face;
    }

    auto& batches = scene_shadow_batches;
    batches.clear();
    // Everything the emitter can light lies in the rooms and terrain it
    // reaches. Their bounds, joined, are what its bounce volume is fitted to.
    auto& fitted = scene_shadow_slots[size_t(slot_index)];
    fitted.bounded = false;
    const auto reaches = [&](const d3scene::Bounds& b) {
        if (!fitted.bounded) { fitted.low = b.minimum; fitted.high = b.maximum; fitted.bounded = true; return; }
        fitted.low.x = std::min(fitted.low.x,b.minimum.x); fitted.high.x = std::max(fitted.high.x,b.maximum.x);
        fitted.low.y = std::min(fitted.low.y,b.minimum.y); fitted.high.y = std::max(fitted.high.y,b.maximum.y);
        fitted.low.z = std::min(fitted.low.z,b.minimum.z); fitted.high.z = std::max(fitted.high.z,b.maximum.z);
    };
    // Conservative overlap of a caster's bounds with each face's pyramid, once
    // per room or model part rather than per polygon.
    const auto faces_for = [&](const d3scene::Bounds& bounds) {
        if (everything) return 63u;
        const float lo[3] = {bounds.minimum.x-origin.x,bounds.minimum.y-origin.y,bounds.minimum.z-origin.z};
        const float hi[3] = {bounds.maximum.x-origin.x,bounds.maximum.y-origin.y,bounds.maximum.z-origin.z};
        unsigned faces = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const int a = (axis+1)%3, b = (axis+2)%3;
            // Nearest the bounds come to this axis, in the pyramid's own slope.
            const float aside = std::max(std::max(std::max(lo[a],-hi[a]),std::max(lo[b],-hi[b])),0.f)/SceneShadowSpread;
            if (hi[axis] >= aside && hi[axis] >= SceneShadowNear) faces |= 1u<<(axis*2);
            if (-lo[axis] >= aside && -lo[axis] >= SceneShadowNear) faces |= 2u<<(axis*2);
        }
        return faces&lit_faces;
    };
    const auto solid = [&](const d3scene::SurfaceBinding& surface) { return SceneStopsLight(frame,surface); };
    // Only a front that faces the emitter casts. In a closed mine or a closed
    // body the first thing any ray from open space meets is such a front, so
    // nothing is lost; and an emitter that lies a hair behind a wall it struck,
    // or inside a body, is not sealed in by the back of that wall or body.
    // Mine and model polygons are authored clockwise, terrain batches
    // counter-clockwise; every shadow face mirrors the world once, which
    // turns both around.
    const bool both_sides = FindArg("-capture-frame") && FindArg("-scene-shadow-two-sided-reference");
    const auto front = [&](const d3scene::SurfaceBinding& surface,bool terrain,const d3scene::Transform& pose) -> GLenum {
        if (surface.two_sided || both_sides) return 0;
        return terrain != d3scene::reversesWinding(pose) ? GL_CW : GL_CCW;
    };
    // What a room or a part of a model draws is the same for every emitter
    // that reaches it, so it is gathered once a frame: with a room's lamps
    // lighting it, dozens of emitters reach the same few rooms, and walking
    // every polygon of each for every one of them was most of a frame's work
    // here. A run's digest is of the asset its vertices are of, of the draw,
    // and of where it stands.
    //
    // Nor does it often change from one frame to the next. Which polygons
    // are solid, and which way round they are drawn, is settled by the asset
    // and by the table of its surfaces, and a table that has been published
    // is never altered: while a room or a part is still of the same asset,
    // held in the same place on the card, with the same published table, its
    // runs are as they were and no polygon of it is walked again. Only a
    // part's place moves, and with it its runs' digests.
    const auto fresh = [&](SceneShadowRuns& held) {
        if (held.lifetime == data.scene_lifetime && held.sequence == data.sequence) return false;
        const bool carried = held.lifetime == data.scene_lifetime;
        held.lifetime = data.scene_lifetime; held.sequence = data.sequence;
        if (!carried) held.built = false;
        return true;
    };
    static const bool reread = FindArg("-scene-shadow-reread-runs") != 0;
    const auto unchanged = [&](const SceneShadowRuns& held,const d3scene::AssetId& id,const SceneMeshGpu& gpu,
            const d3scene::RoomSurfaces& surfaces,uint32_t part,bool reversed,bool palette) {
        return !reread && held.built && held.asset == id && held.vao == gpu.vao && held.offset == uint64_t(gpu.vertices.offset) &&
            held.part == part && held.reversed == reversed && held.palette == palette && held.surfaces.sharesPublication(surfaces);
    };
    const auto keep = [&](SceneShadowRuns& held,const d3scene::AssetId& id,const SceneMeshGpu& gpu,
            const d3scene::RoomSurfaces& surfaces,uint32_t part,bool reversed,bool palette) {
        held.built = true; held.asset = id; held.vao = gpu.vao; held.offset = uint64_t(gpu.vertices.offset);
        held.part = part; held.reversed = reversed; held.palette = palette;
        // Only a published table is held on to: any other is the scene's own to change.
        if (surfaces.published()) held.surfaces = surfaces; else { held.surfaces.clear(); held.built = false; }
    };
    const auto join = [](std::vector<SceneShadowRun>& runs,GLuint vao,GLint first,GLsizei count,GLenum winding) {
        if (!runs.empty() && runs.back().vao == vao && runs.back().front == winding && runs.back().first+runs.back().count == first)
            runs.back().count += count;
        else runs.push_back({vao,first,count,winding,0});
    };
    const auto sealed = [](uint64_t content,GLuint vao,GLint first,GLsizei count,GLenum winding,const d3scene::Transform& t) {
        uint64_t draw = Blend(Blend(Blend(Blend(content,uint64_t(vao)),uint64_t(uint32_t(first))),uint64_t(uint32_t(count))),uint64_t(winding));
        for (const float part : {t.right.x,t.right.y,t.right.z,t.up.x,t.up.y,t.up.z,t.forward.x,t.forward.y,t.forward.z,
            t.position.x,t.position.y,t.position.z}) draw = Blend(draw,part);
        return draw;
    };
    const bool capture = AutomatedCaptureFrameIndex() >= 0;
    const d3scene::Transform identity{};

    // Which rooms and patches name which emitter is read out of their lists
    // once a frame. Asking every list about every emitter in turn was, with a
    // room's lamps lighting it, a few million comparisons a frame.
    if (scene_shadow_reach_lifetime != data.scene_lifetime || scene_shadow_reach_sequence != data.sequence) {
        scene_shadow_reach_lifetime = data.scene_lifetime; scene_shadow_reach_sequence = data.sequence;
        for (auto& list : scene_shadow_reach_rooms) list.clear();
        for (auto& list : scene_shadow_reach_patches) list.clear();
        static thread_local std::vector<int> slot_of;
        slot_of.assign(data.lights.size(),-1);
        for (int s = 0; s < scene_shadow_budget; ++s) {
            const auto& other = scene_shadow_slots[size_t(s)];
            if (other.used && other.light >= 0 && size_t(other.light) < slot_of.size()) slot_of[size_t(other.light)] = s;
        }
        const auto name = [&](std::vector<uint32_t>& list,uint32_t index) { if (list.empty() || list.back() != index) list.push_back(index); };
        for (size_t r = 0; r < data.rooms.size(); ++r) {
            const auto& room = data.rooms[r];
            if (!room.asset || room.number < 0) continue;
            // A room with no list is reached by whatever stands near enough.
            if (!room.light_influences_prepared) {
                for (int s = 0; s < scene_shadow_budget; ++s) if (scene_shadow_slots[size_t(s)].used) name(scene_shadow_reach_rooms[size_t(s)],uint32_t(r));
                continue;
            }
            for (const uint32_t named : data.lightCandidates(room.light_candidates))
                if (named < slot_of.size() && slot_of[named] >= 0) name(scene_shadow_reach_rooms[size_t(slot_of[named])],uint32_t(r));
        }
        if (data.terrain.asset && data.terrain.light_influences_prepared) {
            const size_t patches = std::min(data.terrain.asset->patches().size(),data.terrain.patches.size());
            for (size_t patch = 0; patch < patches; ++patch)
                for (const uint32_t named : data.lightCandidates(data.terrain.patches[patch].light_candidates))
                    if (named < slot_of.size() && slot_of[named] >= 0) name(scene_shadow_reach_patches[size_t(slot_of[named])],uint32_t(patch));
        }
    }
    static thread_local std::vector<uint32_t> all_rooms, all_patches;
    if (everything) {
        all_rooms.resize(data.rooms.size());
        for (size_t r = 0; r < all_rooms.size(); ++r) all_rooms[r] = uint32_t(r);
    }
    const auto& reached_rooms = everything ? all_rooms : scene_shadow_reach_rooms[size_t(slot_index)];

    // The mine itself. Rooms the emitter reaches are exactly the rooms it can
    // light, and their walls are what stands between it and their surfaces.
    if (!(capture && FindArg("-capture-shadow-models-only")))
        for (const uint32_t r : reached_rooms) {
            const auto& room = data.rooms[r];
            if (!room.asset || room.number < 0 || !near_bounds(room.asset->bounds())) continue;
            reaches(room.asset->bounds());
            const unsigned faces = faces_for(room.asset->bounds());
            if (!faces) continue;
            if (scene_shadow_room_runs.size() <= size_t(room.number)) scene_shadow_room_runs.resize(size_t(room.number)+1);
            auto& held = scene_shadow_room_runs[size_t(room.number)];
            if (fresh(held)) {
                if (scene_rooms.size() <= size_t(room.number)) scene_rooms.resize(size_t(room.number)+1);
                auto& gpu = scene_rooms[size_t(room.number)];
                UploadSceneMesh(gpu,room.asset->id(),room.asset->geometry());
                if (unchanged(held,room.asset->id(),gpu,room.surfaces,UINT32_MAX,false,false)) ++shadow_runs_kept;
                else {
                    ++shadow_runs_read;
                    held.runs.clear();
                    for (size_t polygon = 0; polygon < gpu.polygons.size() && polygon < room.surfaces.size(); ++polygon) {
                        const auto range = gpu.polygons[polygon];
                        if (range.count && solid(room.surfaces[polygon]))
                            join(held.runs,gpu.vao,GLint(gpu.vertices.offset+range.offset),GLsizei(range.count),
                                front(room.surfaces[polygon],false,identity));
                    }
                    const uint64_t content = Holds(room.asset->id());
                    for (auto& run : held.runs) run.digest = sealed(content,run.vao,run.first,run.count,run.front,identity);
                    keep(held,room.asset->id(),gpu,room.surfaces,UINT32_MAX,false,false);
                }
            }
            for (const auto& run : held.runs) batches.push_back({run.vao,run.first,run.count,identity,faces,run.front,run.digest});
        }

    // Terrain patches the emitter lights.
    if (data.terrain.asset && data.terrain.light_influences_prepared && !(capture && FindArg("-capture-shadow-models-only"))) {
        const auto& patches = data.terrain.asset->patches();
        if (everything) {
            all_patches.resize(std::min(patches.size(),data.terrain.patches.size()));
            for (size_t patch = 0; patch < all_patches.size(); ++patch) all_patches[patch] = uint32_t(patch);
        }
        for (const uint32_t patch : everything ? all_patches : scene_shadow_reach_patches[size_t(slot_index)]) {
            reaches(patches[patch].bounds);
            const unsigned faces = faces_for(patches[patch].bounds);
            if (!faces) continue;
            if (scene_terrain.size() <= patch) scene_terrain.resize(patch+1);
            auto& gpu_batches = scene_terrain[patch];
            if (gpu_batches.size() < patches[patch].batches.size()) gpu_batches.resize(patches[patch].batches.size());
            for (size_t batch = 0; batch < patches[patch].batches.size(); ++batch) {
                const auto& surface = data.terrain.surface(patch,batch);
                if (!solid(surface)) continue;
                auto& gpu = gpu_batches[batch];
                UploadTerrainBatch(gpu,data.terrain.asset->id(),patches[patch].batches[batch]);
                if (gpu.vertices.count) {
                    const GLenum winding = front(surface,true,identity);
                    batches.push_back({gpu.vao,GLint(gpu.vertices.offset),GLsizei(gpu.vertices.count),identity,faces,winding,
                        sealed(Blend(Holds(data.terrain.asset->id()),uint64_t(patch*4096+batch)),gpu.vao,GLint(gpu.vertices.offset),
                            GLsizei(gpu.vertices.count),winding,identity)});
                }
            }
        }
    }

    // What has been gathered so far is the fixed part; the models are the rest.
    const size_t fixed_count = batches.size();
    shadow_fixed_ms += since(started,clock());
    static const bool fine = FindArg("-scene-shadow-fine-timers") != 0;
    // The part of each face a model's part lies within: left, bottom, right,
    // top, in texels, and nothing where it lies in none of the face. Bounds
    // that come nearer the emitter than a face's near plane could fall
    // anywhere in it, and are given the whole face.
    auto& covers = scene_shadow_covers;
    covers.clear();
    static thread_local std::vector<SceneShadowSlot::Seen> seen_now[6];
    for (auto& list : seen_now) list.clear();
    // The same face frames the map's own program draws with: which of a
    // direction's parts runs across a face, up it and out through it, and
    // which way round each is taken.
    static const int frame_part[6][3] = {{2,1,0},{2,1,0},{0,2,1},{0,2,1},{0,1,2},{0,1,2}};
    static const float frame_sign[6][3] = {{-1,-1,1},{1,-1,-1},{1,1,1},{1,-1,-1},{1,-1,1},{-1,-1,-1}};
    const auto cover = [&](const d3scene::Bounds& b,unsigned faces,uint64_t sum) {
        covers.emplace_back();
        auto& covered = covers.back();
        float corners[8][3];
        for (int corner = 0; corner < 8; ++corner) {
            corners[corner][0] = (corner&1 ? b.maximum.x : b.minimum.x)-origin.x;
            corners[corner][1] = (corner&2 ? b.maximum.y : b.minimum.y)-origin.y;
            corners[corner][2] = (corner&4 ? b.maximum.z : b.minimum.z)-origin.z;
        }
        for (int face = 0; face < 6; ++face) {
            covered.rect[face][0] = covered.rect[face][1] = covered.rect[face][2] = covered.rect[face][3] = 0;
            if (!(faces&(1u<<face))) continue;
            float low[2] = {1.e30f,1.e30f}, high[2] = {-1.e30f,-1.e30f};
            bool whole = false;
            const int* const part_of = frame_part[face];
            const float* const sign = frame_sign[face];
            for (int corner = 0; corner < 8; ++corner) {
                const float out = sign[2]*corners[corner][part_of[2]];
                if (!(out > SceneShadowNear)) { whole = true; break; }
                const float scale = 1.f/(SceneShadowSpread*out);
                for (int axis = 0; axis < 2; ++axis) {
                    const float at = sign[axis]*corners[corner][part_of[axis]]*scale;
                    low[axis] = std::min(low[axis],at); high[axis] = std::max(high[axis],at);
                }
            }
            int part[4] = {0,0,scene_shadow_side,scene_shadow_side};
            if (!whole) for (int axis = 0; axis < 2; ++axis) {
                // Two texels to spare on each side.
                const float side = float(scene_shadow_side);
                part[axis] = int(std::floor(std::max(0.f,std::min((low[axis]*.5f+.5f)*side-2.f,side))));
                part[axis+2] = int(std::ceil(std::max(0.f,std::min((high[axis]*.5f+.5f)*side+2.f,side))));
            }
            if (part[2] <= part[0] || part[3] <= part[1]) continue;
            for (int edge = 0; edge < 4; ++edge) covered.rect[face][edge] = part[edge];
            seen_now[face].push_back({sum,{part[0],part[1],part[2],part[3]}});
        }
        return uint32_t(covers.size()-1);
    };

    // Every model near the emitter, whether or not any camera sees it.
    auto& casters = scene_shadow_casters;
    auto& caster_parts = scene_shadow_caster_parts;
    if (scene_shadow_casters_lifetime != data.scene_lifetime || scene_shadow_casters_sequence != data.sequence) {
        scene_shadow_casters_lifetime = data.scene_lifetime; scene_shadow_casters_sequence = data.sequence;
        casters.clear(); caster_parts.clear();
        for (size_t i = 0; i < data.model_instances.size(); ++i) {
            const auto& instance = data.model_instances[i];
            if (!instance.visible || instance.collection || !instance.model_count || !instance.has_render_bounds) continue;
            const auto* owner = instance.has_owner ? frame.objectIndices().find(instance.owner) : nullptr;
            casters.push_back({instance.render_bounds,uint32_t(i),instance.owner,-1,0,instance.has_owner,false,
                owner && data.objects[owner->second].scenery,owner && data.objects[owner->second].shut});
        }
    }
    const size_t models = capture && FindArg("-capture-shadow-rooms-only") ? 0 : casters.size();
    shadow_instances_seen += unsigned(models);
    // Where the level's lamps' light is kept, a lamp's map holds only what
    // stays where it is, as its kept light does: the level's fixed
    // furnishing, less the parts of it that turn, and every door for as
    // long as it stands shut. What moves throws its
    // shadow of a lamp by a map of its own (gl_scene_mover_shadows.cpp), and
    // a lamp's map, once drawn, is seldom drawn again.
    const bool apart = light.id.source == d3scene::LightSource::Fixture && SceneMoverShadowsRequested();
    for (size_t c = 0; c < models; ++c) {
        if (!near_bounds(casters[c].bounds)) continue;
        if (apart && !casters[c].furnishing && !casters[c].shut) continue;
        ++shadow_instances_near;
        // An emitter does not shadow the body it shines from, and one buried in
        // the middle of some other model is that model's glow.
        if (casters[c].has_owner && light.id.source == d3scene::LightSource::Object && casters[c].owner == light.id.owner) continue;
        {
            const auto& b = casters[c].bounds;
            const float inner[3] = {(b.maximum.x-b.minimum.x)*.25f,(b.maximum.y-b.minimum.y)*.25f,(b.maximum.z-b.minimum.z)*.25f};
            if (std::fabs(origin.x-(b.minimum.x+b.maximum.x)*.5f) < inner[0] &&
                std::fabs(origin.y-(b.minimum.y+b.maximum.y)*.5f) < inner[1] &&
                std::fabs(origin.z-(b.minimum.z+b.maximum.z)*.5f) < inner[2]) continue;
        }
        const size_t i = casters[c].instance;
        if (casters[c].first < 0) {
            // The first emitter to come near it this frame: whether it casts
            // at all, and the parts of it that could.
            // One fixed level of detail: a shadow must not change shape because a
            // camera moved, or because a mirror happened to be drawn first.
            casters[c].first = int32_t(caster_parts.size());
            const auto& model = frame.resolvedModel(i,data.model_instances[i].lod_models[0]);
            if (!model.asset || model.modulation.alpha < .999f) casters[c].refused = true;
            else {
                const auto id = model.asset->id();
                if (scene_models.size() <= id.slot) scene_models.resize(size_t(id.slot)+1);
                if (scene_models[id.slot].size() < model.parts.size()) scene_models[id.slot].resize(model.parts.size());
                if (scene_shadow_model_runs.size() <= i) scene_shadow_model_runs.resize(i+1);
                if (scene_shadow_model_runs[i].size() < model.parts.size()) scene_shadow_model_runs[i].resize(model.parts.size());
                for (size_t j = 0; j < model.parts.size(); ++j)
                    if (model.parts[j].draw && model.parts[j].has_render_bounds) caster_parts.push_back({model.parts[j].render_bounds,uint32_t(j),
                        !(model.parts[j].has_previous && std::memcmp(&model.parts[j].current,&model.parts[j].previous,sizeof(model.parts[j].current)))});
                casters[c].count = uint32_t(caster_parts.size()-size_t(casters[c].first));
            }
        }
        if (casters[c].refused) continue;
        auto& held_parts = scene_shadow_model_runs[i];
        for (uint32_t k = 0; k < casters[c].count; ++k) {
            const auto& candidate = caster_parts[size_t(casters[c].first)+k];
            if (!near_bounds(candidate.bounds)) continue;
            if (apart && !candidate.still && !casters[c].shut) continue;
            const unsigned faces = faces_for(candidate.bounds);
            if (!faces) continue;
            ++shadow_parts_seen;
            const size_t j = candidate.part;
            auto& held = held_parts[j];
            if (fresh(held)) {
                // The scene's own records are wanted only here, once a frame for each part.
                const auto& instance = data.model_instances[i];
                const auto& model = frame.resolvedModel(i,instance.lod_models[0]);
                const auto& part = model.parts[j];
                const auto id = model.asset->id();
                auto& meshes = scene_models[id.slot];
                const auto& asset = model.asset->geometry().parts[j];
                UploadSceneMesh(meshes[j],id,asset.geometry,&asset);
                const auto& gpu = meshes[j];
                held.pose = d3scene::compose(instance.current,part.current);
                const bool reversed = d3scene::reversesWinding(held.pose);
                if (unchanged(held,id,gpu,part.surfaces,uint32_t(j),reversed,part.material_palette)) ++shadow_runs_kept;
                else {
                    ++shadow_runs_read;
                    held.runs.clear();
                    for (size_t polygon = 0; polygon < gpu.polygons.size(); ++polygon) {
                        const auto range = gpu.polygons[polygon];
                        if (!range.count) continue;
                        const auto& surface = part.surface(asset,polygon);
                        if (solid(surface))
                            join(held.runs,gpu.vao,GLint(gpu.vertices.offset+range.offset),GLsizei(range.count),front(surface,false,held.pose));
                    }
                    keep(held,id,gpu,part.surfaces,uint32_t(j),reversed,part.material_palette);
                }
                const uint64_t content = Blend(Holds(id),uint64_t(j));
                held.sum = 3;
                for (auto& run : held.runs) {
                    run.digest = sealed(content,run.vao,run.first,run.count,run.front,held.pose);
                    held.sum = Blend(held.sum,run.digest);
                }
            }
            if (held.runs.empty()) continue;
            if (fine) {
                const auto a = clock();
                const uint32_t caster = cover(candidate.bounds,faces,held.sum);
                const auto b = clock();
                for (const auto& run : held.runs) batches.push_back({run.vao,run.first,run.count,held.pose,faces,run.front,run.digest,caster});
                shadow_cover_ms += since(a,b); shadow_push_ms += since(b,clock());
                continue;
            }
            const uint32_t caster = cover(candidate.bounds,faces,held.sum);
            for (const auto& run : held.runs) batches.push_back({run.vao,run.first,run.count,held.pose,faces,run.front,run.digest,caster});
        }
    }

    const auto gathered = clock();
    shadow_gather_ms += since(started,gathered);
    shadow_batches_fixed += unsigned(fixed_count); shadow_batches_models += unsigned(batches.size()-fixed_count);
    PrepareSceneShadowProgram();

    // What a face's layer comes to hold is settled by where the emitter
    // stands, how far it reaches, and the draws made into the face, in order.
    // Most emitters stay where they are from one frame to the next, and so
    // does most of what stands around them: a face whose draws would be the
    // same again is left as it is, and only what something moved across is
    // drawn anew. A capture can ask for every face every frame, to show the
    // image is the same.
    //
    // A face that must be drawn anew is seldom new in every part. Around an
    // emitter that stays where it is, the mine and terrain it draws stay as
    // they are, and it is a model turning or passing that changes the face:
    // a powerup spinning in a hall makes every lamp that sees it draw the
    // hall again, every frame, and most of that work is filling texels with
    // the hall's walls over and over. So where a face's layer holds the
    // fixed part as it now is, the face is cleared and drawn only inside the
    // part of it that models lie within, now or when it was last drawn:
    // everywhere else it already holds what drawing it whole would give.
    // (Keeping the fixed part in a second layer and copying it back was
    // tried first: on the card this was made on, the copy cost more than
    // drawing the rooms.)
    uint64_t digest[6], fixed_digest[6];
    {
        const uint64_t placed = Blend(Blend(Blend(Blend(Blend(2,uint64_t(scene_shadow_side)),origin.x),origin.y),origin.z),light.radius);
        for (auto& face : fixed_digest) face = placed;
        for (size_t i = 0; i < fixed_count; ++i)
            for (int face = 0; face < 6; ++face) if (batches[i].faces&(1u<<face)) fixed_digest[face] = Blend(fixed_digest[face],batches[i].digest);
        for (int face = 0; face < 6; ++face) digest[face] = fixed_digest[face];
        for (size_t i = fixed_count; i < batches.size(); ++i)
            for (int face = 0; face < 6; ++face) if (batches[i].faces&(1u<<face)) digest[face] = Blend(digest[face],batches[i].digest);
        for (auto& face : digest) if (!face) face = 1;
        for (auto& face : fixed_digest) if (!face) face = 1;
    }
    const bool every_face = FindArg("-capture-frame") && FindArg("-scene-shadow-redraw-reference");
    static const bool whole_faces = FindArg("-scene-shadow-whole-faces") != 0;
    unsigned wanted = 0;
    for (int face = 0; face < 6; ++face)
        if ((lit_faces&(1u<<face)) && (every_face || fitted.held[size_t(face)] != digest[face])) wanted |= 1u<<face;
    for (int face = 0; face < 6; ++face) if (lit_faces&~wanted&(1u<<face)) ++scene_shadow_faces_kept;
    unsigned drawn = 0;
    const auto compared = clock();
    shadow_compare_ms += since(gathered,compared);
    if (wanted) {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_shadow_framebuffer);
    glDrawBuffer(GL_NONE);
    glViewport(0,0,scene_shadow_side,scene_shadow_side);
    glDisable(GL_CLIP_DISTANCE0); glDisable(GL_CULL_FACE); glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST);
    glCullFace(GL_BACK);
    GLenum winding = 0;
    glDisable(GL_MULTISAMPLE);
    // Every caster is set back by the change of its own depth across the
    // receiver's filter. Without it a tap that lands past a crease, on the
    // neighbouring wall where light grazes it, finds that wall nearer than the
    // receiver and draws a dark line along every seam of a room.
    glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(SceneShadowSlopeBias,2);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glDepthMask(GL_TRUE);
    scene_shadow_program.Use();
    glUniform4f(scene_shadow_light,origin.x,origin.y,origin.z,light.radius);
    const GLfloat lit = 1;
    GLuint bound = 0;
    // A room's runs differ only in which of its vertices they are: those
    // that follow one another with the same vertices, place and facing
    // are handed over together. A big room lit by its lamps is otherwise
    // some thousands of calls a frame.
    static thread_local std::vector<GLint> firsts;
    static thread_local std::vector<GLsizei> counts;
    const auto draw = [&](int face,const int* within) {
        const size_t from = 0, to = batches.size();
        const SceneShadowBatch* group = nullptr;
        const auto flush = [&] {
            if (firsts.empty()) return;
            if (firsts.size() == 1) glDrawArrays(GL_TRIANGLES,firsts[0],counts[0]);
            else glMultiDrawArrays(GL_TRIANGLES,firsts.data(),counts.data(),GLsizei(firsts.size()));
            for (const GLsizei count : counts) scene_shadow_vertices += uint64_t(count);
            firsts.clear(); counts.clear(); ++drawn;
        };
        for (size_t i = from; i < to; ++i) {
            const auto& batch = batches[i];
            if (!(batch.faces&(1u<<face))) continue;
            if (within && batch.caster != UINT32_MAX) {
                // A model's part that lies clear of what is being drawn anew is in the layer already.
                const int* const lies = covers[batch.caster].rect[face];
                if (lies[2] <= within[0] || lies[0] >= within[2] || lies[3] <= within[1] || lies[1] >= within[3]) { ++shadow_batches_spared; continue; }
            }
            if (!group || group->vao != batch.vao || group->front != batch.front || std::memcmp(&group->pose,&batch.pose,sizeof(batch.pose))) {
                flush();
                group = &batch;
                if (i < fixed_count) ++shadow_groups_fixed; else ++shadow_groups_models;
                const auto& t = batch.pose;
                const GLfloat matrix[16] = {t.right.x,t.right.y,t.right.z,0,t.up.x,t.up.y,t.up.z,0,
                    t.forward.x,t.forward.y,t.forward.z,0,t.position.x,t.position.y,t.position.z,1};
                glUniform4fv(scene_shadow_model,4,matrix);
                if (batch.vao != bound) { glBindVertexArray(batch.vao); bound = batch.vao; }
                if (batch.front != winding) {
                    if (!batch.front) glDisable(GL_CULL_FACE);
                    else { if (!winding) glEnable(GL_CULL_FACE); glFrontFace(batch.front); }
                    winding = batch.front;
                }
            }
            firsts.push_back(batch.first); counts.push_back(batch.count);
        }
        flush();
    };
    for (int face = 0; face < 6; ++face) {
        // Faces outside a spot's cone are never sampled; leave them alone.
        // So are those that already hold what would be drawn.
        if (!(wanted&(1u<<face))) continue;
        const size_t f = size_t(face);
        const GLint layer = slot_index*6+face;
        fitted.held[f] = digest[face]; ++scene_shadow_faces_drawn;
        glUniform1i(scene_shadow_face,face);
        int part[4] = {0,0,scene_shadow_side,scene_shadow_side};
        const bool partial = !every_face && !whole_faces && fitted.held_fixed[f] == fixed_digest[face];
        auto& before = fitted.seen[f];
        const auto& after = seen_now[face];
        if (partial) {
            // What has to be drawn anew is where a model's part has come,
            // gone or moved since the layer was drawn: where it was, and
            // where it is. The two lists are in the order the parts were
            // gathered, which seldom changes; one that stands in the same
            // place in both with the same digest is the same part where it
            // was, and anything else is taken to have changed. A part that
            // joins or leaves the list so sets every part after it down as
            // changed, once: more is drawn than need be, never less.
            part[0] = part[1] = scene_shadow_side; part[2] = part[3] = 0;
            const auto grow = [&](const int* rect) {
                part[0] = std::min(part[0],rect[0]); part[1] = std::min(part[1],rect[1]);
                part[2] = std::max(part[2],rect[2]); part[3] = std::max(part[3],rect[3]);
            };
            const size_t most = std::max(before.size(),after.size());
            for (size_t k = 0; k < most; ++k) {
                if (k < before.size() && k < after.size() && before[k].digest == after[k].digest) continue;
                if (k < before.size()) grow(before[k].rect);
                if (k < after.size()) grow(after[k].rect);
            }
        }
        fitted.held_fixed[f] = fixed_digest[face];
        before.assign(after.begin(),after.end());
        if (part[2] <= part[0] || part[3] <= part[1]) continue;
        glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,scene_shadow_texture,0,layer);
        if (partial) { glEnable(GL_SCISSOR_TEST); glScissor(part[0],part[1],part[2]-part[0],part[3]-part[1]); ++scene_shadow_faces_partial; }
        glClearBufferfv(GL_DEPTH,0,&lit);
        draw(face,partial ? part : nullptr);
        if (partial) glDisable(GL_SCISSOR_TEST);
        scene_shadow_texels += uint64_t(part[2]-part[0])*uint64_t(part[3]-part[1]);
    }
    glDisable(GL_CULL_FACE); glFrontFace(GL_CCW);
    glDisable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(0,0);
    scene_shadow_draws += drawn;
    shadow_submit_ms += since(compared,clock());
    }
    if (AutomatedCapturePending())
        AutomatedCaptureLog("shadow slot=%d emitter=%d source=%d owner=%llu channel=%u radius=%.2f weight=%.3f faces=%02x kept=%02x batches=%u draws=%u focus_distance=%.2f headlight=%d "
            "position=%.4f,%.4f,%.4f focus=%.2f,%.2f,%.2f color=%.4f,%.4f,%.4f falloff=%.3f size=%.4f ball=%.4f facing=%.3f toward=%.4f,%.4f,%.4f cone=%.4f",
            slot_index,slot.light,int(light.id.source),static_cast<unsigned long long>(light.id.owner),unsigned(light.id.channel),light.radius,slot.weight,
            lit_faces,lit_faces&~wanted,unsigned(batches.size()),drawn,Distance(origin,data.shadow_focus),int(light.headlight),
            origin.x,origin.y,origin.z,data.shadow_focus.x,data.shadow_focus.y,data.shadow_focus.z,light.color.x,light.color.y,light.color.z,light.falloff,
            light.source_radius*SceneShadowSoftness(),light.source_radius,SceneLightFacing(),
            light.direction.x,light.direction.y,light.direction.z,light.directional ? light.cone : -2.f);
}

// One bounce. Three small passes follow an emitter's maps.
//
// The first looks out through a grid of directions over the six faces and
// writes, for each, the surface the map shows there: where it is, which way
// it faces, how much of the emitter's light falls on it, and how much
// surface that one direction stands for. A direction's share of the sphere,
// carried out to the surface and laid over its tilt, is that area.
//
// The second joins the looks, a square block of them at a time, into one
// sender each: a few hundred for the whole sphere. Many looks to a sender,
// not one, because as the emitter moves an edge then crosses a sender's
// patch a part at a time, and what the sender gives changes by degrees.
//
// The third fills a volume of cells about the emitter. Each cell adds up
// what every sender sends its way six times over: as it would fall on a
// face there turned along each axis, and against each. A face only takes
// what arrives from its own side, so a wall reading the cell in front of it
// is given nothing of what the wall itself sends out. Holding instead the
// sum and its mean direction, each wall's own light, the nearest and so the
// most unevenly sampled, showed on it as blotches the size of a cell.
//
// The volume spans the rooms and terrain the emitter reaches, no farther
// than its light does: in a corridor it is as narrow as the corridor, and its
// cells as fine. Spanning the emitter's whole reach instead, most cells lie
// in solid rock and the few inside the room are too coarse to hold what the
// room's own walls send each other; measured against a ray-traced bounce,
// a quarter of the light went missing that way.
//
// Every pass is one draw in which each fragment has little to do. The same
// sums as long loops in a few hundred fragments, and the volume as a draw
// for each of its slices, took three times as long for the same picture:
// the work was there, but in single file. For that the volume is kept as a
// flat sheet, its slices side by side, and the receiving shader blends the
// two slices it lies between.
//
// Nothing stands in the way of bounced light here: it is not shadowed.
void GL4Renderer::GatherSceneBounce(const d3scene::Presentation& frame,int slot_index) {
    PERF_MARKER_SCOPE("Scene.Shadows.Bounce");
    const auto& slot = scene_shadow_slots[size_t(slot_index)];
    const auto& light = frame.data().lights[size_t(slot.light)];
    static const int parts = ShadowSetting("-bounce-parts",8,1,16);  // looks along the side of one sender's patch
    const int n = SceneBouncePoints(), g = SceneBounceCells();
    glActiveTexture(GL_TEXTURE0+SceneBounceUnit); glBindSampler(SceneBounceUnit,0);
    if (!scene_bounce_volume[0]) {
        const auto sheet = [](GLuint texture,GLenum format,int width,int height,GLint filter) {
            glBindTexture(GL_TEXTURE_2D,texture);
            glTexImage2D(GL_TEXTURE_2D,0,format,width,height,0,GL_RGBA,GL_FLOAT,nullptr);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,filter);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,filter);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        };
        // The looks are one emitter's at a time and joined at once; senders
        // and cells are kept for every slot, a band of rows each.
        glGenTextures(2,scene_bounce_looks);
        for (GLuint texture : scene_bounce_looks) sheet(texture,GL_RGBA32F,6*n*parts,n*parts,GL_NEAREST);
        glGenTextures(2,scene_bounce_points);
        for (GLuint texture : scene_bounce_points) sheet(texture,GL_RGBA32F,6*n,n*SceneBounceLightCapacity,GL_NEAREST);
        glGenTextures(2,scene_bounce_volume);
        for (GLuint texture : scene_bounce_volume) sheet(texture,GL_RGBA16F,g*g,g*SceneBounceLightCapacity,GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D,0);
        glGenTextures(1,&scene_bounce_extents);
        glBindTexture(GL_TEXTURE_2D_ARRAY,scene_bounce_extents);
        glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA32F,1,1,2*SceneBounceLightCapacity,0,GL_RGBA,GL_FLOAT,nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D_ARRAY,0);
        glGenFramebuffers(4,scene_bounce_framebuffers);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_bounce_framebuffers[3]);
        glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,scene_bounce_extents,0,0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Error("Bounce extent framebuffer incomplete");
        const GLenum both[2] = {GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};
        const GLuint* const pairs[3] = {scene_bounce_looks,scene_bounce_points,scene_bounce_volume};
        for (int pass = 0; pass < 3; ++pass) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_bounce_framebuffers[pass]);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,pairs[pass][0],0);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT1,GL_TEXTURE_2D,pairs[pass][1],0);
            glDrawBuffers(2,both);
            if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Error("Bounce framebuffer incomplete");
        }

        const char* corner = R"GLSL(#version 330 core
void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0,gl_VertexID == 2 ? 3.0 : -1.0,0.0,1.0); }
)GLSL";
        scene_bounce_point_program.AttachSource(corner,R"GLSL(#version 330 core
uniform sampler2DArray depths;
uniform vec4 emitter;  // reach, falloff, first layer, looks along a face's side
uniform vec4 beam;     // a spot's direction and cone; a cone under -1 is no spot
uniform vec3 lens;     // near distance, tangent of half a face's field, map side
uniform vec2 facing;   // the power light falls off by as a surface turns from the emitter, or zero; the emitter's size
layout(location=0) out vec4 placed;  // place about the emitter times the light there; that light: what falls, times area
layout(location=1) out vec4 turned;  // normal times that light; the area, where any light falls
// The receiving shader's face frames, turned around: a place on a face to a direction.
vec3 toward(int face,vec2 st) {
    return face == 0 ? vec3(1.0,-st.y,-st.x) : face == 1 ? vec3(-1.0,-st.y,st.x) :
           face == 2 ? vec3(st.x,1.0,st.y) : face == 3 ? vec3(st.x,-1.0,-st.y) :
           face == 4 ? vec3(st.x,-st.y,1.0) : vec3(-st.x,-st.y,-1.0);
}
vec3 place(int face,vec2 st) {
    float stored = texture(depths,vec3(st/lens.y*.5+.5,emitter.z+float(face))).r;
    float along = 2.0*emitter.x*lens.x/((emitter.x+lens.x)-(2.0*stored-1.0)*(emitter.x-lens.x));
    return toward(face,st)*along;
}
void main() {
    // Whole numbers for which face and which look: a quotient taken in
    // floating point can fall one short at a face's first column.
    int looks = int(emitter.w);
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    int face = pixel.x/looks;
    float n = emitter.w;
    // Each look is set at random within its own square of the face, the same
    // every frame, so that a straight edge lying along the faces' own axes,
    // as most of a mine's do, does not cross a whole row of them in the same
    // instant.
    vec2 within = fract(sin(vec2(dot(vec2(pixel),vec2(12.9898,78.233)),dot(vec2(pixel),vec2(39.3468,11.1352))))*43758.5453);
    vec2 st = (vec2(pixel.x-face*looks,pixel.y)+within)/n*2.0-1.0;
    float step = 2.0*lens.y/lens.z;
    vec3 p = place(face,st);
    float range = length(p);
    vec3 out_ = p/range;
    // The surface's tilt, from its neighbours one texel to each side: of the
    // two along each axis, the one nearer in depth lies on the same surface.
    vec3 x0 = place(face,st-vec2(step,0.0)), x1 = place(face,st+vec2(step,0.0));
    vec3 y0 = place(face,st-vec2(0.0,step)), y1 = place(face,st+vec2(0.0,step));
    vec3 dx = abs(length(x1)-range) < abs(length(x0)-range) ? x1-p : p-x0;
    vec3 dy = abs(length(y1)-range) < abs(length(y0)-range) ? y1-p : p-y0;
    vec3 normal = cross(dx,dy);
    float size = length(normal);
    normal = size > 0.0 ? normal/size : -out_;
    if (dot(normal,out_) > 0.0) normal = -normal;
    // Seen edge on, one direction would stand for a boundless strip.
    float tilt = max(-dot(normal,out_),.1);
    vec3 d = toward(face,st);
    float side = 2.0/n;
    float area = side*side/pow(dot(d,d),1.5)*range*range/tilt;
    float light = range < emitter.x ? pow(1.0-range/emitter.x,emitter.y) : 0.0;
    if (beam.w >= -1.0) light *= max(0.0,(dot(out_,beam.xyz)-beam.w)/max(.000001,1.0-beam.w));
    if (facing.x > 0.0) {
        // As the receiving shader takes it: by the true angle, not the one
        // kept off zero above, and from no nearer than the emitter's size.
        float height = -dot(normal,out_)*range;
        float lifted = max(height,facing.y);
        float cosine = lifted*inversesqrt(max(max(range*range-height*height,0.0)+lifted*lifted,1.e-12));
        light *= 1.0-pow(1.0-clamp(cosine,0.0,1.0),facing.x);
    }
    placed = vec4(p,1.0)*(light*area);
    turned = vec4(normal*(light*area),light > 0.0 ? area : 0.0);
})GLSL");
        scene_bounce_point_program.Use();
        glUniform1i(scene_bounce_point_program.FindUniform("depths"),SceneShadowDepthUnit);
        scene_bounce_join_program.AttachSource(corner,R"GLSL(#version 330 core
uniform sampler2D placed,turned;
uniform ivec2 block;  // looks along the side of one sender's patch; first row of this emitter's senders
layout(location=0) out vec4 point;   // place about the emitter; light times area
layout(location=1) out vec4 facing;  // unit normal; area
void main() {
    ivec2 corner = (ivec2(gl_FragCoord.xy)-ivec2(0,block.y))*block.x;
    vec4 light_place = vec4(0.0), light_facing = vec4(0.0);
    for (int j = 0; j < block.x; ++j) for (int i = 0; i < block.x; ++i) {
        light_place += texelFetch(placed,corner+ivec2(i,j),0);
        light_facing += texelFetch(turned,corner+ivec2(i,j),0);
    }
    // The looks become one sender, set where their light lies on the whole.
    float sent = max(light_place.w,1.e-20);
    point = vec4(light_place.xyz/sent,light_place.w);
    // Looks turned different ways send out, between them, as much as one
    // surface turned their mean way: the mean is kept at full length, or a
    // patch lying across a corner would send less for being bent.
    float turn = length(light_facing.xyz);
    facing = vec4(turn > 0.0 ? light_facing.xyz/turn : vec3(0.0),light_facing.w);
})GLSL");
        scene_bounce_join_program.Use();
        glUniform1i(scene_bounce_join_program.FindUniform("placed"),SceneBounceUnit);
        glUniform1i(scene_bounce_join_program.FindUniform("turned"),SceneBounceUnit+1);
        scene_bounce_volume_program.AttachSource(corner,R"GLSL(#version 330 core
uniform sampler2D points,facings;
uniform ivec2 cell;  // cells along a side; first row of this emitter's cells
uniform vec3 low,span;  // the volume's low corner about the emitter, and its size
uniform ivec2 rows;  // first row of this emitter's senders, rows
uniform float two_sided;
layout(location=0) out vec4 ahead;   // what falls on faces turned to +x, +y, +z
layout(location=1) out vec4 behind;  // and on faces turned to -x, -y, -z
void main() {
    // Slices lie side by side along the sheet. Which slice is a quotient of
    // whole numbers: taken in floating point it can fall one short at a
    // slice's first column, and that column is then gathered for a place a
    // whole volume's width away.
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    int slice = pixel.x/cell.x;
    vec3 here = low+(vec3(pixel.x-slice*cell.x,pixel.y-cell.y,slice)+.5)/float(cell.x)*span;
    vec3 plus = vec3(0.0), minus = vec3(0.0);
    for (int y = 0; y < rows.y; ++y) for (int x = 0; x < 6*rows.y; ++x) {
        vec4 point = texelFetch(points,ivec2(x,rows.x+y),0);
        if (!(point.w > 0.0)) continue;
        vec4 facing = texelFetch(facings,ivec2(x,rows.x+y),0);
        vec3 to = point.xyz-here;
        float square = dot(to,to);
        vec3 from = to*inversesqrt(max(square,1.e-12));
        float turned = -dot(facing.xyz,from);
        if (two_sided != 0.0) turned = abs(turned);
        if (turned <= 0.0) continue;
        // A patch seen from close by is a disc, not a point: its share levels off.
        float share = point.w*turned/(3.14159265*square+facing.w);
        plus += share*max(from,vec3(0.0)); minus += share*max(-from,vec3(0.0));
    }
    ahead = vec4(plus,1.0); behind = vec4(minus,1.0);
})GLSL");
        scene_bounce_volume_program.Use();
        glUniform1i(scene_bounce_volume_program.FindUniform("points"),SceneBounceUnit);
        glUniform1i(scene_bounce_volume_program.FindUniform("facings"),SceneBounceUnit+1);
    }

    GLboolean mask[4]; glGetBooleanv(GL_COLOR_WRITEMASK,mask);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glDisable(GL_DEPTH_TEST);

    // The volume's corners about the emitter, for this pass and for the
    // receiving shader, which finds them in two one-texel layers.
    GLfloat low[4] = {-light.radius,-light.radius,-light.radius,0}, high[4] = {light.radius,light.radius,light.radius,0};
    if (slot.bounded && !FindArg("-bounce-unfitted")) {
        const float from[3] = {slot.low.x-light.position.x,slot.low.y-light.position.y,slot.low.z-light.position.z};
        const float to[3] = {slot.high.x-light.position.x,slot.high.y-light.position.y,slot.high.z-light.position.z};
        for (int axis = 0; axis < 3; ++axis) {
            low[axis] = std::max(low[axis],std::min(from[axis],light.radius));
            high[axis] = std::min(high[axis],std::max(to[axis],-light.radius));
            if (high[axis]-low[axis] < 1) { const float middle = .5f*(low[axis]+high[axis]); low[axis] = middle-.5f; high[axis] = middle+.5f; }
        }
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_bounce_framebuffers[3]);
    glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,scene_bounce_extents,0,slot_index*2);
    glClearBufferfv(GL_COLOR,0,low);
    glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,scene_bounce_extents,0,slot_index*2+1);
    glClearBufferfv(GL_COLOR,0,high);
    glBindVertexArray(GL_GetFramebufferVAO());

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_bounce_framebuffers[0]);
    glViewport(0,0,6*n*parts,n*parts);
    glActiveTexture(GL_TEXTURE0+SceneShadowDepthUnit);
    glBindSampler(SceneShadowDepthUnit,scene_shadow_depth_sampler);
    glBindTexture(GL_TEXTURE_2D_ARRAY,scene_shadow_texture);
    scene_bounce_point_program.Use();
    glUniform4f(scene_bounce_point_program.FindUniform("emitter"),light.radius,light.area > 0 ? 2.f : light.falloff,float(slot_index*6),float(n*parts));
    glUniform4f(scene_bounce_point_program.FindUniform("beam"),light.direction.x,light.direction.y,light.direction.z,
        light.directional ? std::max(-1.f,std::min(light.cone,1.f)) : -2.f);
    glUniform3f(scene_bounce_point_program.FindUniform("lens"),SceneShadowNear,SceneShadowSpread,float(scene_shadow_side));
    glUniform2f(scene_bounce_point_program.FindUniform("facing"),SceneLightFacing(),light.source_radius);
    glDrawArrays(GL_TRIANGLES,0,3);

    const auto read = [&](const GLuint* pair) {
        glActiveTexture(GL_TEXTURE0+SceneBounceUnit); glBindSampler(SceneBounceUnit,0);
        glBindTexture(GL_TEXTURE_2D,pair[0]);
        glActiveTexture(GL_TEXTURE0+SceneBounceUnit+1); glBindSampler(SceneBounceUnit+1,0);
        glBindTexture(GL_TEXTURE_2D,pair[1]);
    };
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_bounce_framebuffers[1]);
    glViewport(0,slot_index*n,6*n,n);
    read(scene_bounce_looks);
    scene_bounce_join_program.Use();
    glUniform2i(scene_bounce_join_program.FindUniform("block"),parts,slot_index*n);
    glDrawArrays(GL_TRIANGLES,0,3);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_bounce_framebuffers[2]);
    glViewport(0,slot_index*g,g*g,g);
    read(scene_bounce_points);
    scene_bounce_volume_program.Use();
    glUniform2i(scene_bounce_volume_program.FindUniform("cell"),g,slot_index*g);
    glUniform2i(scene_bounce_volume_program.FindUniform("rows"),slot_index*n,n);
    glUniform1f(scene_bounce_volume_program.FindUniform("two_sided"),FindArg("-bounce-two-sided") ? 1.f : 0.f);
    glUniform3f(scene_bounce_volume_program.FindUniform("low"),low[0],low[1],low[2]);
    glUniform3f(scene_bounce_volume_program.FindUniform("span"),high[0]-low[0],high[1]-low[1],high[2]-low[2]);
    const bool settle = slot.bounced && scene_bounce_share < 1 && !FindArg("-bounce-unsettled");
    // The two draw buffers' blending is borrowed, and handed back as found.
    GLint blend[2][4]{}; GLboolean blending[2]{}; GLfloat constant[4]{};
    if (settle) {
        glGetFloatv(GL_BLEND_COLOR,constant);
        for (GLuint buffer = 0; buffer < 2; ++buffer) {
            blending[buffer] = glIsEnabledi(GL_BLEND,buffer);
            glGetIntegeri_v(GL_BLEND_SRC_RGB,buffer,&blend[buffer][0]); glGetIntegeri_v(GL_BLEND_DST_RGB,buffer,&blend[buffer][1]);
            glGetIntegeri_v(GL_BLEND_SRC_ALPHA,buffer,&blend[buffer][2]); glGetIntegeri_v(GL_BLEND_DST_ALPHA,buffer,&blend[buffer][3]);
            glEnablei(GL_BLEND,buffer);
            glBlendFunci(buffer,GL_CONSTANT_ALPHA,GL_ONE_MINUS_CONSTANT_ALPHA);
        }
        glBlendColor(0,0,0,scene_bounce_share);
    }
    glDrawArrays(GL_TRIANGLES,0,3);
    if (settle) {
        for (GLuint buffer = 0; buffer < 2; ++buffer) {
            if (!blending[buffer]) glDisablei(GL_BLEND,buffer);
            glBlendFuncSeparatei(buffer,GLenum(blend[buffer][0]),GLenum(blend[buffer][1]),GLenum(blend[buffer][2]),GLenum(blend[buffer][3]));
        }
        glBlendColor(constant[0],constant[1],constant[2],constant[3]);
    }
    // The receiving shader's units are put back as it reads them.
    glActiveTexture(GL_TEXTURE0+SceneBounceUnit+1); glBindTexture(GL_TEXTURE_2D,0);
    glActiveTexture(GL_TEXTURE0+SceneBounceUnit); glBindTexture(GL_TEXTURE_2D,scene_bounce_volume[0]);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    glEnable(GL_DEPTH_TEST);
    glColorMask(mask[0],mask[1],mask[2],mask[3]);
    if (AutomatedCapturePending())
        AutomatedCaptureLog("scene bounce slot=%d points=%d looks=%d cells=%d albedo=%.3f%s",slot_index,6*n*n,parts*parts,g,SceneBounceAlbedo(),
            FindArg("-scene-bounce-debug") ? " scene bounce debug gain=1.0" : "");
}
