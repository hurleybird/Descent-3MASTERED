// The world's picture, once it is whole: every sample of it brought into the range a display shows, then joined.
//
// The cockpit is drawn into the same storage after it, and is only cut off at white, its coverage kept beside it.
//
// Light is left as it fell while the world is drawn, so that what is seen through fog, glass or smoke, and what glows over
// something else, adds up before anything is cut off. The samples are brought into range one by one and joined after, or an
// edge against something far past white would be as good as all white, and so as jagged as if it had no samples.
#include "gl_local.h"
#include "args.h"
#include <algorithm>
#include <string>

bool GL4Renderer::ScenePictureDeep() { static const bool deep = !FindArg("-scene-eight-bit"); return deep; }

// The knee is the one the light's own response was made to. LEAST is what a thing made white falls short of white by.
std::string GL4Renderer::SceneShownDefinitions() {
    const int at = FindArg(const_cast<char*>("-lamp-knee"));
    const float knee = at && at+1 < MAX_ARGS ? std::min(std::max(0.f,float(std::atof(GameArgs[at+1]))),.99f) : .75f;
    return "#define SCENE_SHOWN_KNEE "+std::to_string(knee)+"\n#define SCENE_SHOWN_LEAST .01\n#define SCENE_SHOWN_PAST 4.0\n";
}

void GL4Renderer::ShowScenePicture() {
    if (!ScenePictureDeep()) return;
    auto& picture = framebuffers[framebuffer_current_draw];
    if (!picture.Handle()) return;
    const int samples = picture.Samples() >= 2 ? int(picture.Samples()) : 1;
    auto& program = scene_shown_programs[scene_picture_open ? 1 : 0][samples == 8 ? 3 : samples == 4 ? 2 : samples == 2 ? 1 : 0];
    if (!program.Handle()) {
        extern const char* blitVertexSrc;
        const std::string source = "#version 450 core\n"+SceneShownDefinitions()+"#define SAMPLES "+std::to_string(samples)+"\n#define OPEN "+(scene_picture_open ? "1" : "0")+R"GLSL(
#if SAMPLES > 1
uniform sampler2DMS scene;
#else
uniform sampler2D scene;
#endif
out vec4 color;
float closing(float light) { return light <= SCENE_SHOWN_KNEE ? light : 1.0-(1.0-SCENE_SHOWN_KNEE)*exp((SCENE_SHOWN_KNEE-light)/(1.0-SCENE_SHOWN_KNEE)); }
const float white = SCENE_SHOWN_KNEE-(1.0-SCENE_SHOWN_KNEE)*log(SCENE_SHOWN_LEAST/(1.0-SCENE_SHOWN_KNEE));   // where a thing made white stands
// Each colour closes in by itself, as what several things made their colours add up to turns white past full. The alpha tells
// how far past a thing made white it was, for the bloom.
vec4 shown(vec4 drawn) {
#if OPEN
    vec3 light = max(drawn.rgb,vec3(0.0));   // what is no number at all ends here, before the bloom could spread it
    float most = max(light.r,max(light.g,light.b));
    if (most <= SCENE_SHOWN_KNEE) return vec4(light,0.0);
    return vec4(closing(light.r),closing(light.g),closing(light.b),clamp((most-white)/(white*SCENE_SHOWN_PAST),0.0,1.0));
#else
    return clamp(drawn,vec4(0.0),vec4(1.0));
#endif
}
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 sum = vec4(0.0);
    for (int i = 0; i < SAMPLES; ++i) sum += shown(texelFetch(scene,pixel,i));
    color = sum/float(SAMPLES);
}
)GLSL";
        program.AttachSource(blitVertexSrc,source.c_str());
        program.Use(); glUniform1i(program.FindUniform("scene"),0); ShaderProgram::ClearBinding();
    }
    SceneGpuTimer timed(*this,"picture into range");
    picture.ShowColor(program);
    bloom.past_white = scene_picture_open ? 4.f : 0.f;
    scene_picture_open = false;   // it holds for one picture
}
