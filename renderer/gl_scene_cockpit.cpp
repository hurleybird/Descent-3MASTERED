// The light on the ship's own cockpit.
//
// The cockpit is drawn in the camera's own space, over the world and apart
// from it, so no emitter's list of surfaces ever holds it. What reaches it is
// worked out here instead, once a frame, at a small grid of points about the
// pilot: every emitter in reach, asked of its shadow map as for any surface,
// and what those emitters' light gives back from the walls. Each point keeps
// what arrives as a mean and the way it leans, to a colour, and the cockpit's
// own program reads that by the place and the direction of its surfaces.
#include "gl_local.h"
#include "gameloop.h"
#include "args.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace {
// Points along the grid's three sides, and the volumes laid one after another
// along the third: three colours of the lamps' light, then of the emitters'.
constexpr int PointsX = 8, PointsY = 4, PointsZ = 4, Volumes = 6;
constexpr int MostLights = 96;
float Dot(d3scene::Vec3 a,d3scene::Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
d3scene::Vec3 Minus(d3scene::Vec3 a,d3scene::Vec3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
void Enable(GLenum state,GLboolean on) { if (on) glEnable(state); else glDisable(state); }

const char* const Gather = R"GLSL(
uniform int cockpit_lights[COCKPIT_LIGHTS];  // records; less than nothing for one the ship itself carries on its outside, whose light comes back but does not shine in
uniform int cockpit_count, cockpit_lamps_from, cockpit_body;
uniform vec4 cockpit_eye;       // and past it how far out the ship's own hull reaches
uniform vec3 cockpit_right, cockpit_up, cockpit_forward, cockpit_low, cockpit_span;
uniform float cockpit_slice, cockpit_responds, cockpit_lamp_share;
layout(location=0) out vec4 cockpit_light[6];
vec3 gathered_mean[2];
mat3 gathered_lean[2];  // a column to a colour
// Light that arrives from one way, as a mean over all ways and the way it leans.
void arrives(int part,vec3 light,vec3 way) {
    gathered_mean[part] += .25*light;
    gathered_lean[part] += outerProduct(way,.25*light);
}
// What moving things let through of a lamp's light to the point set: as
// sceneMoverShadows, for one lamp.
float cockpitMovers(int light) {
    if (scene_mover_lamps <= 0.0) return 1.0;
    ivec3 cell = ivec3(floor((scene_shadow_position-scene_mover_grid.xyz)*scene_mover_grid.w));
    if (any(lessThan(cell,ivec3(0))) || any(greaterThanEqual(cell,ivec3(SCENE_MOVER_GRID_X,SCENE_MOVER_GRID_Y,SCENE_MOVER_GRID_Z)))) return 1.0;
    uint head = texelFetch(scene_mover_cells,(cell.z*SCENE_MOVER_GRID_Y+cell.y)*SCENE_MOVER_GRID_X+cell.x).r;
    int count = int(head&31u), from = int(head>>5);
    vec4 four = vec4(0.0);
    float lets = 1.0;
    for (int i = 0; i < count; ++i) {
        if ((i&3) == 0) four = texelFetch(scene_mover_table,from+(i>>2));
        int shadow = int(four[i&3])*5;
        vec4 lamp = texelFetch(scene_mover_table,shadow);
        if (int(lamp.w) != light) continue;
        vec4 cone = texelFetch(scene_mover_table,shadow+1);
        vec3 p = scene_shadow_position-lamp.xyz;
        float along = dot(p,cone.xyz);
        if (!(along > 0.0)) continue;
        vec3 across = normalize(cross(cone.xyz,abs(cone.y) < .9 ? vec3(0.0,1.0,0.0) : vec3(1.0,0.0,0.0)));
        vec3 upward = cross(across,cone.xyz);
        if (any(greaterThanEqual(abs(vec2(dot(p,across),dot(p,upward))),vec2(along*cone.w)))) continue;
        vec4 map = texelFetch(scene_mover_table,shadow+2), more = texelFetch(scene_mover_table,shadow+3);
        lets *= mix(1.0,sceneMoverVisibility(p,cone.xyz,across,upward,map,more.y*scene_shadow_softness,2.0,1.0,more.w),more.z);
    }
    return lets;
}
void main() {
    vec3 at = cockpit_low+cockpit_span*vec3((gl_FragCoord.xy-.5)/vec2(COCKPIT_X-1,COCKPIT_Y-1),cockpit_slice/float(COCKPIT_Z-1));
    vec3 aside = cockpit_right*at.x+cockpit_up*at.y+cockpit_forward*at.z, here = cockpit_eye.xyz+aside;
    float hull = cockpit_eye.w;
    gathered_mean[0] = gathered_mean[1] = vec3(0.0);
    gathered_lean[0] = gathered_lean[1] = mat3(0.0);
    scene_shadow_side = float(textureSize(scene_shadow_maps,0).x);
    for (int i = 0; i < cockpit_count; ++i) {
        bool carried = cockpit_lights[i] < 0;
        int light = carried ? -cockpit_lights[i]-1 : cockpit_lights[i];
        bool lamp = light >= cockpit_lamps_from;
        vec3 incident;
        vec4 position_radius, color_falloff, traits;
        float given = sceneEmitterAttenuation(light,here,incident,position_radius,color_falloff,traits);
        if (given != 0.0 && !carried) {
            // The ship's own hull is in the emitters' maps and stands all
            // round these points; the canopy it has there is glass. So each
            // map is asked at the place the light comes in through the hull,
            // which nothing but the ship is ever inside of. An emitter that
            // is within the hull's reach itself has nothing before it.
            vec3 beyond = position_radius.xyz-cockpit_eye.xyz;
            float visible = 1.0;
            if (dot(beyond,beyond) > hull*hull) {
                float b = -dot(aside,incident), c = dot(aside,aside)-hull*hull;
                scene_shadow_position = here-incident*(c < 0.0 ? sqrt(b*b-c)-b : 0.0);
                scene_shadow_normal = -incident;
                visible = sceneEmitterVisibility(position_radius,traits,1.0);
                if (lamp) {
                    // A lamp with no map lights nothing: it would shine
                    // through its room's walls. One whose map is only now
                    // coming in comes in with it.
                    visible = traits.w < 1.0 ? 0.0 : max(visible-1.0+min(1.0,fract(traits.w)*2.0),0.0);
                    if (visible > 0.0) visible *= cockpitMovers(light);
                }
            }
            vec3 lit = color_falloff.rgb*(given*visible);
            if (lamp) arrives(0,lit*cockpit_lamp_share,-incident);
            else arrives(1,cockpit_responds != 0.0 ? lit*abs(lit) : lit,-incident);
        }
#if SCENE_BOUNCE
        if (!lamp && traits.w >= 1.0) {
            // What it gives back from the walls is held for faces turned six ways.
            scene_shadow_position = here;
            for (int side = 0; side < 6; ++side) {
                scene_shadow_normal = vec3(0.0);
                scene_shadow_normal[side>>1] = (side&1) == 0 ? 1.0 : -1.0;
                vec3 back = color_falloff.rgb*sceneEmitterBounce(position_radius,traits);
                if (cockpit_responds != 0.0) back *= abs(back);
                gathered_mean[1] += back*(1.0/6.0);
                gathered_lean[1] += outerProduct(scene_shadow_normal,back*.25);
            }
        }
#endif
    }
    // And the lamps' light, from the walls: as for any moving thing, of which the ship is one.
    if (cockpit_body >= 0) for (int c = 0; c < 3; ++c) {
        vec4 held = texelFetch(scene_lamp_faces,cockpit_body+c)*cockpit_lamp_share;
        gathered_mean[0][c] += held.w;
        gathered_lean[0][c] += .5*held.xyz;
    }
    for (int i = 0; i < 6; ++i) cockpit_light[i] = vec4(gathered_lean[i/3][i%3],gathered_mean[i/3][i%3]);
}
)GLSL";
}

// Said before the shared text wherever the cockpit's surfaces are drawn: how the points are laid out.
std::string GL4Renderer::SceneCockpitDefinitions() {
    return "#define COCKPIT_X "+std::to_string(PointsX)+"\n#define COCKPIT_Y "+std::to_string(PointsY)+"\n#define COCKPIT_Z "+
        std::to_string(PointsZ)+"\n#define COCKPIT_LIGHTS "+std::to_string(MostLights)+"\n";
}

void GL4Renderer::DestroySceneCockpit() {
    for (auto& program : scene_cockpit_programs) program.shader.Destroy();
    if (scene_cockpit_texture) glDeleteTextures(1,&scene_cockpit_texture);
    if (scene_cockpit_framebuffer) glDeleteFramebuffers(1,&scene_cockpit_framebuffer);
    if (scene_cockpit_draw_buffer) glDeleteBuffers(1,&scene_cockpit_draw_buffer);
    if (scene_cockpit_array) glDeleteVertexArrays(1,&scene_cockpit_array);
    scene_cockpit_texture = scene_cockpit_framebuffer = scene_cockpit_draw_buffer = scene_cockpit_array = 0;
    scene_cockpit_sequence = UINT64_MAX; scene_cockpit_lifetime = 0; scene_cockpit_ready = false;
}

void GL4Renderer::BindSceneCockpit() {
    glActiveTexture(GL_TEXTURE0+SceneCockpitUnit);
    glBindSampler(SceneCockpitUnit,0);
    glBindTexture(GL_TEXTURE_3D,scene_cockpit_texture);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
}

GL4Renderer::SceneCockpitProgram& GL4Renderer::PrepareSceneCockpitProgram(bool bounce) {
    auto& target = scene_cockpit_programs[bounce ? 1 : 0];
    if (target.shader.Handle()) return target;
    std::string fragment = SceneLightingSource();
    fragment.insert(fragment.find('\n')+1,SceneLightGatherDefinitions(12,24)+SceneCockpitDefinitions()+
        // The light the walls give back is asked for as by a face, though the maps are asked as by a thing with none.
        "#define SCENE_BOUNCE "+(bounce ? "1" : "0")+"\n#define SCENE_BOUNCE_RECEIVER 1.0\n"+SceneBounceDefinitions(0));
    fragment += Gather;
    target.shader.AttachSource(R"GLSL(#version 330 core
void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0,gl_VertexID == 2 ? 3.0 : -1.0,0.0,1.0); }
)GLSL",fragment.c_str());
    const GLuint handle = target.shader.Handle();
    const GLuint draw = glGetUniformBlockIndex(handle,"SceneDrawBlock"), view = glGetUniformBlockIndex(handle,"SceneViewBlock");
    if (draw != GL_INVALID_INDEX) glUniformBlockBinding(handle,draw,SceneLampDrawBinding);
    if (view != GL_INVALID_INDEX) glUniformBlockBinding(handle,view,8);
    const auto find = [&](const char* name) { return target.shader.FindUniform(name); };
    target.lights = find("cockpit_lights"); target.count = find("cockpit_count"); target.lamps_from = find("cockpit_lamps_from");
    target.body = find("cockpit_body"); target.eye = find("cockpit_eye"); target.right = find("cockpit_right");
    target.up = find("cockpit_up"); target.forward = find("cockpit_forward"); target.low = find("cockpit_low");
    target.span = find("cockpit_span"); target.slice = find("cockpit_slice"); target.responds = find("cockpit_responds");
    target.lamp_share = find("cockpit_lamp_share"); target.softness = find("scene_shadow_softness");
    target.movers = find("scene_mover_lamps"); target.grid = find("scene_mover_grid");
    target.shader.Use();
    glUniform1i(find("scene_lights"),2);
    glUniform1i(find("scene_influences"),3);
    glUniform1i(find("scene_shadow_maps"),15);
    glUniform1i(find("scene_shadow_depths"),SceneShadowDepthUnit);
    glUniform1i(find("scene_lamp_cache"),SceneLampCacheUnit);
    glUniform1i(find("scene_lamp_faces"),SceneLampCacheUnit+1);
    glUniform1i(find("scene_lamp_bounce"),SceneLampBounceUnit);
    glUniform1i(find("scene_mover_maps"),SceneMoverUnit);
    glUniform1i(find("scene_mover_depths"),SceneMoverUnit+1);
    glUniform1i(find("scene_mover_table"),SceneMoverUnit+2);
    glUniform1i(find("scene_mover_cells"),SceneMoverUnit+3);
    if (bounce) {
        glUniform1i(find("scene_bounce"),SceneBounceUnit);
        glUniform1i(find("scene_bounce_extents"),SceneBounceUnit+1);
        glUniform1i(find("scene_bounce_back"),SceneBounceUnit+2);
    }
    glUniform1f(find("scene_lamps_off"),0);
    glUniform1f(find("scene_lamps_kept"),0);
    return target;
}

// Once a frame, before the first of the cockpit's views: what light reaches
// the pilot's seat. The frame's emitters have their maps by then.
void GL4Renderer::UpdateSceneCockpit(const d3scene::Presentation& frame) {
    const auto& data = frame.data();
    if (scene_cockpit_sequence == data.sequence && scene_cockpit_lifetime == data.scene_lifetime) return;
    const bool continuous = scene_cockpit_lifetime == data.scene_lifetime && scene_cockpit_ready &&
        data.simulation_time >= scene_cockpit_time && data.simulation_time-scene_cockpit_time < .5;
    const float step = continuous ? float(data.simulation_time-scene_cockpit_time) : 0.f;
    scene_cockpit_sequence = data.sequence; scene_cockpit_lifetime = data.scene_lifetime; scene_cockpit_time = data.simulation_time;
    scene_cockpit_ready = false;
    const auto& ship = data.cockpit;
    if (!ship.present) return;
    PERF_MARKER_SCOPE("Scene.Cockpit");
    // Indoors the lamps light it, as they light the rooms, and outdoors the
    // light that was baked does. The ship crosses from one to the other at a
    // doorway in no time at all: the cockpit takes a third of a second.
    const bool lamps = OpenGL_preferred_state.lamp_lighting;
    const float toward = lamps && !ship.outdoors ? 1.f : 0.f;
    scene_cockpit_indoors = !continuous ? toward : scene_cockpit_indoors < toward ?
        std::min(toward,scene_cockpit_indoors+step/.3f) : std::max(toward,scene_cockpit_indoors-step/.3f);
    const bool responds = lamps && OpenGL_preferred_state.lamp_response;

    // What reaches the seat, the strongest first where there is more than there is room for.
    const d3scene::Vec3 eye = ship.view.position;
    const float around = std::sqrt(std::max(Dot(ship.bounds.minimum,ship.bounds.minimum),Dot(ship.bounds.maximum,ship.bounds.maximum)));
    struct Reaching { float gives; int record; bool carried; };
    static thread_local std::vector<Reaching> reaching;
    reaching.clear();
    const uint32_t lamps_from = uint32_t(scene_lamps_from/4);
    for (uint32_t i = 0; i < data.lights.size(); ++i) {
        const auto& light = data.lights[i];
        const bool lamp = i >= lamps_from;
        if (lamp && (!(scene_cockpit_indoors > 0) || i >= scene_shadow_codes.size() || scene_shadow_codes[i] < 1)) continue;
        const auto from = Minus(light.position,eye);
        const float distance = std::sqrt(Dot(from,from)), nearest = std::max(0.f,distance-around);
        if (nearest >= light.radius) continue;
        float gives;
        if (light.area > 0) {
            float part = nearest/light.radius;
            part *= part; part = 1-part*part;
            gives = light.area/(3.14159265f*nearest*nearest+light.area)*part*part;
        } else gives = std::pow(1-nearest/light.radius,light.falloff);
        gives *= std::max({std::fabs(light.color.x),std::fabs(light.color.y),std::fabs(light.color.z)});
        if (!(gives > (lamp ? .00005f : .002f))) continue;
        // What the ship carries within its own reach, as its beam and its
        // glow are, is on the outside of its hull.
        const bool carried = light.id.source == d3scene::LightSource::Object && light.id.owner == ship.owner && distance < ship.hull;
        reaching.push_back({gives,int(i)*4,carried});
    }
    if (reaching.size() > size_t(MostLights)) {
        std::nth_element(reaching.begin(),reaching.begin()+MostLights,reaching.end(),
            [](const Reaching& a,const Reaching& b) { return a.gives > b.gives; });
        reaching.resize(MostLights);
    }
    GLint records[MostLights]{};
    for (size_t i = 0; i < reaching.size(); ++i) records[i] = reaching[i].carried ? -reaching[i].record-1 : reaching[i].record;
    int body = -1;
    if (lamps && scene_lamp_bounce.ready) for (size_t i = 0; i < data.model_instances.size(); ++i)
        if (data.model_instances[i].identity == ship.ship && !data.model_instances[i].collection) {
            const float held = SceneLampBounceBody(i);
            if (held < 0) body = int(-held)-2;
            break;
        }

    const bool bounce = SceneBounceRequested() && scene_bounce_volume[0];
    ShaderProgram* const previous_program = ShaderProgram::Current();
    auto& program = PrepareSceneCockpitProgram(bounce);
    if (!scene_cockpit_texture) {
        glGenTextures(1,&scene_cockpit_texture);
        glActiveTexture(GL_TEXTURE0+SceneCockpitUnit); glBindSampler(SceneCockpitUnit,0);
        glBindTexture(GL_TEXTURE_3D,scene_cockpit_texture);
        glTexImage3D(GL_TEXTURE_3D,0,GL_RGBA16F,PointsX,PointsY,PointsZ*Volumes,0,GL_RGBA,GL_FLOAT,nullptr);
        for (GLenum way : {GL_TEXTURE_WRAP_S,GL_TEXTURE_WRAP_T,GL_TEXTURE_WRAP_R}) glTexParameteri(GL_TEXTURE_3D,way,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glGenFramebuffers(1,&scene_cockpit_framebuffer);
        glGenVertexArrays(1,&scene_cockpit_array);
        // To the maps the points are things with no facing: they step toward the emitter, not off a surface.
        std::vector<float> block(100,0.f);
        block[87] = 2;
        glGenBuffers(1,&scene_cockpit_draw_buffer);
        glBindBuffer(GL_UNIFORM_BUFFER,scene_cockpit_draw_buffer);
        glBufferData(GL_UNIFORM_BUFFER,block.size()*sizeof(float),block.data(),GL_STATIC_DRAW);
        glBindBuffer(GL_UNIFORM_BUFFER,0);
    }
    BindSceneShadows();
    if (body >= 0) BindSceneLampCache();
    const bool movers = lamps && scene_mover_ready;
    if (movers) BindSceneMoverShadows();

    GLint previous_framebuffer = 0, previous_viewport[4]{};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&previous_framebuffer);
    glGetIntegerv(GL_VIEWPORT,previous_viewport);
    const GLboolean clip = glIsEnabled(GL_CLIP_DISTANCE0), multisample = glIsEnabled(GL_MULTISAMPLE), blend = glIsEnabled(GL_BLEND);
    const GLboolean depth_test = glIsEnabled(GL_DEPTH_TEST), scissor = glIsEnabled(GL_SCISSOR_TEST), cull = glIsEnabled(GL_CULL_FACE);
    GLboolean mask[4]{GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE};
    glGetBooleanv(GL_COLOR_WRITEMASK,mask);
    glDisable(GL_CLIP_DISTANCE0); glDisable(GL_MULTISAMPLE); glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);

    program.shader.Use();
    glBindBufferBase(GL_UNIFORM_BUFFER,SceneLampDrawBinding,scene_cockpit_draw_buffer);
    const d3scene::Vec3 span = Minus(ship.bounds.maximum,ship.bounds.minimum);
    glUniform1iv(program.lights,MostLights,records);
    glUniform1i(program.count,GLint(reaching.size()));
    glUniform1i(program.lamps_from,scene_lamps_from);
    glUniform1i(program.body,body);
    glUniform4f(program.eye,eye.x,eye.y,eye.z,ship.hull);
    glUniform3f(program.right,ship.view.right.x,ship.view.right.y,ship.view.right.z);
    glUniform3f(program.up,ship.view.up.x,ship.view.up.y,ship.view.up.z);
    glUniform3f(program.forward,ship.view.forward.x,ship.view.forward.y,ship.view.forward.z);
    glUniform3f(program.low,ship.bounds.minimum.x,ship.bounds.minimum.y,ship.bounds.minimum.z);
    glUniform3f(program.span,span.x,span.y,span.z);
    glUniform1f(program.responds,responds ? 1.f : 0.f);
    glUniform1f(program.lamp_share,scene_cockpit_indoors);
    glUniform1f(program.softness,SceneShadowSoftness());
    glUniform1f(program.movers,movers ? 1.f : 0.f);
    glUniform4fv(program.grid,1,scene_mover_grid);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,scene_cockpit_framebuffer);
    glViewport(0,0,PointsX,PointsY);
    GLenum targets[Volumes];
    for (int i = 0; i < Volumes; ++i) targets[i] = GL_COLOR_ATTACHMENT0+GLenum(i);
    GLint previous_array = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&previous_array);
    glBindVertexArray(scene_cockpit_array);
    GLuint timers[2]{};
    if (AutomatedCapturePending()) { glGenQueries(2,timers); glQueryCounter(timers[0],GL_TIMESTAMP); }
    for (int z = 0; z < PointsZ; ++z) {
        for (int i = 0; i < Volumes; ++i) glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,targets[i],scene_cockpit_texture,0,i*PointsZ+z);
        glDrawBuffers(Volumes,targets);
        glUniform1f(program.slice,float(z));
        glDrawArrays(GL_TRIANGLES,0,3);
    }
    if (timers[0]) {
        glQueryCounter(timers[1],GL_TIMESTAMP);
        GLuint64 from = 0, to = 0;
        glGetQueryObjectui64v(timers[0],GL_QUERY_RESULT,&from); glGetQueryObjectui64v(timers[1],GL_QUERY_RESULT,&to);
        glDeleteQueries(2,timers);
        const GLuint64 took = to-from;
        unsigned lit = 0; for (const auto& each : reaching) lit += each.record >= scene_lamps_from;
        AutomatedCaptureLog("cockpit light emitters=%u lamps=%u carried=%u body=%d indoors=%.2f movers=%d bounce=%d GPU ms=%.4f",
            unsigned(reaching.size())-lit,lit,unsigned(std::count_if(reaching.begin(),reaching.end(),[](const Reaching& r) { return r.carried; })),
            body,scene_cockpit_indoors,int(movers),int(bounce),double(took)*1.e-6);
        if (FindArg("-capture-cockpit-light")) {
            // What is held at each point, for a check against what it should be: the point, then the
            // three colours of the lamps' and of the other emitters', each its lean and its mean.
            std::vector<float> held(size_t(PointsX)*PointsY*PointsZ*Volumes*4);
            glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
            glActiveTexture(GL_TEXTURE0+SceneCockpitUnit); glBindTexture(GL_TEXTURE_3D,scene_cockpit_texture);
            glGetTexImage(GL_TEXTURE_3D,0,GL_RGBA,GL_FLOAT,held.data());
            AutomatedCaptureLog("cockpit eye=%.4f,%.4f,%.4f right=%.5f,%.5f,%.5f up=%.5f,%.5f,%.5f forward=%.5f,%.5f,%.5f",eye.x,eye.y,eye.z,
                ship.view.right.x,ship.view.right.y,ship.view.right.z,ship.view.up.x,ship.view.up.y,ship.view.up.z,
                ship.view.forward.x,ship.view.forward.y,ship.view.forward.z);
            for (int z = 0; z < PointsZ; ++z) for (int y = 0; y < PointsY; ++y) for (int x = 0; x < PointsX; ++x) {
                std::string line;
                for (int v = 0; v < Volumes; ++v) {
                    const float* at = held.data()+(((size_t(v)*PointsZ+z)*PointsY+y)*PointsX+x)*4;
                    char text[96];
                    snprintf(text,sizeof(text)," %.5g,%.5g,%.5g,%.5g",at[0],at[1],at[2],at[3]);
                    line += text;
                }
                AutomatedCaptureLog("cockpit point %.4f,%.4f,%.4f%s",ship.bounds.minimum.x+span.x*x/(PointsX-1),
                    ship.bounds.minimum.y+span.y*y/(PointsY-1),ship.bounds.minimum.z+span.z*z/(PointsZ-1),line.c_str());
            }
        }
    }
    glBindVertexArray(GLuint(previous_array));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,GLuint(previous_framebuffer));
    glViewport(previous_viewport[0],previous_viewport[1],previous_viewport[2],previous_viewport[3]);
    Enable(GL_CLIP_DISTANCE0,clip); Enable(GL_MULTISAMPLE,multisample); Enable(GL_BLEND,blend); Enable(GL_DEPTH_TEST,depth_test);
    Enable(GL_SCISSOR_TEST,scissor); Enable(GL_CULL_FACE,cull);
    glColorMask(mask[0],mask[1],mask[2],mask[3]);
    if (previous_program) previous_program->Use(); else ShaderProgram::ClearBinding();
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    scene_cockpit_ready = true;
}

// What the program that draws the cockpit is told of it.
void GL4Renderer::SendSceneCockpit(const SceneUniformLocations& to,const d3scene::Presentation& frame) const {
    const auto& ship = frame.data().cockpit;
    const auto& low = ship.bounds.minimum;
    const d3scene::Vec3 span = Minus(ship.bounds.maximum,low);
    const auto& right = ship.view.right; const auto& up = ship.view.up; const auto& forward = ship.view.forward;
    const float turn[9] = {right.x,right.y,right.z,up.x,up.y,up.z,forward.x,forward.y,forward.z};
    // The instruments' own glow, and what little finds its way in anywhere: never quite black.
    const float glow = .08f, baked = OpenGL_preferred_state.baked_lighting ? 1-scene_cockpit_indoors : 0.f;
    glUniform4f(to.scene_cockpit_low,low.x,low.y,low.z,OpenGL_preferred_state.lamp_lighting && OpenGL_preferred_state.lamp_response ? 1.f : 0.f);
    glUniform3f(to.scene_cockpit_scale,1/std::max(span.x,1.e-3f),1/std::max(span.y,1.e-3f),1/std::max(span.z,1.e-3f));
    glUniformMatrix3fv(to.scene_cockpit_turn,1,GL_FALSE,turn);
    glUniform3f(to.scene_cockpit_ambient,std::max(glow,ship.ambient.x*baked),std::max(glow,ship.ambient.y*baked),std::max(glow,ship.ambient.z*baked));
}
