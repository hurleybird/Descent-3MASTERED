// A display that shows more than white: what the screen can do, and the last pass, which turns the finished picture into it.
//
// The finished picture is the same thing on every display: what a screen is told to show, with white at one, and the cockpit, the
// words and the menus laid over the world as ever. For a display that goes further, light past white is let stand above one in it
// (ShowScenePicture closes in on the brightest the display has, and no more on white), and here every value becomes so many nits:
// white the brightness that was chosen for it, all below it as it would look beside that white, all above it brighter.
#include "gl_local.h"
#include "gl_shown.h"
#include "args.h"
#include "../Descent3/gameloop.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#if defined(D3_VULKAN)
#include "vk_device.h"
#include <dxgi1_6.h>
#endif

// What a screen makes of the values it is sent, as it is made and as the game's art was painted on.
static const float ScreenGamma = 2.2f;

static std::atomic<int> told_state(HDR_DISPLAY_NEEDS_VULKAN);
static std::atomic<float> told_peak(0.f),told_white(0.f);
void rend_GetHdrDisplay(renderer_hdr_display* display) { display->state = told_state; display->peak = told_peak; display->white = told_white; }

#if defined(D3_VULKAN)
struct HdrScreen { bool on = false; float peak = 0,white = 0; unsigned asked = 0; };   // asked: how often it was

// The brightness Windows gives to white on that screen, for everything that is not made for more.
static float WhiteOfDesktop(const wchar_t* device) {
    UINT32 paths = 0,modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&paths,&modes) != ERROR_SUCCESS) return 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> path(paths); std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&paths,path.data(),&modes,mode.data(),nullptr) != ERROR_SUCCESS) return 0;
    for (UINT32 i = 0; i < paths; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name = {}; name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; name.header.size = sizeof(name);
        name.header.adapterId = path[i].sourceInfo.adapterId; name.header.id = path[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS || wcscmp(name.viewGdiDeviceName,device)) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL level = {}; level.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL; level.header.size = sizeof(level);
        level.header.adapterId = path[i].targetInfo.adapterId; level.header.id = path[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&level.header) == ERROR_SUCCESS) return float(level.SDRWhiteLevel)*80.f/1000.f;
    }
    return 0;
}

// The screen most of the window is on. It is asked anew only when the window has gone to another, or Windows says something changed.
static HdrScreen ScreenOf(HWND window) {
    static IDXGIFactory1* factory = nullptr; static HMONITOR known = nullptr; static HdrScreen screen;
    const HMONITOR monitor = MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST);
    if (factory && monitor == known && factory->IsCurrent()) return screen;
    if (factory && !factory->IsCurrent()) { factory->Release(); factory = nullptr; }
    typedef HRESULT (WINAPI *Make)(REFIID,void**);
    static const HMODULE library = LoadLibraryA("dxgi.dll");
    static const Make make = library ? reinterpret_cast<Make>(GetProcAddress(library,"CreateDXGIFactory1")) : nullptr;
    const auto began = std::chrono::steady_clock::now(); const unsigned asked = screen.asked+1;
    screen = HdrScreen(); screen.asked = asked; known = monitor;
    if (!factory && (!make || FAILED(make(__uuidof(IDXGIFactory1),reinterpret_cast<void**>(&factory))))) { factory = nullptr; return screen; }
    IDXGIAdapter1* adapter = nullptr;
    for (UINT a = 0; SUCCEEDED(factory->EnumAdapters1(a,&adapter)); ++a) {
        IDXGIOutput* output = nullptr;
        for (UINT o = 0; SUCCEEDED(adapter->EnumOutputs(o,&output)); ++o) {
            IDXGIOutput6* more = nullptr; DXGI_OUTPUT_DESC1 what = {};
            if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6),reinterpret_cast<void**>(&more)))) {
                if (SUCCEEDED(more->GetDesc1(&what)) && what.Monitor == monitor) {
                    screen.on = what.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                    screen.peak = what.MaxLuminance; screen.white = WhiteOfDesktop(what.DeviceName);
                }
                more->Release();
            }
            output->Release();
        }
        adapter->Release();
    }
    AutomatedCaptureLog("hdr screen on=%d peak=%.0f white=%.0f, asked in %.1f ms",screen.on ? 1 : 0,screen.peak,screen.white,std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count());
    return screen;
}
#endif

// Between two frames: whether the next is made for such a display, and how bright its white and its brightest are.
void GL4Renderer::UpdateHdr() {
#if defined(D3_VULKAN)
    static const bool pretend = FindArg("-hdr-test") != 0;   // everything but the window itself, on any screen
    const bool was = hdr.on; const float white = hdr.white,peak = hdr.peak;
    if (!VK_Active()) { hdr = HdrOutput(); told_state = HDR_DISPLAY_NEEDS_VULKAN; return; }
    HdrScreen screen = ScreenOf(hOpenGLWnd);
    if (pretend) { screen.on = true; if (screen.white <= 80.f) screen.white = 200.f; if (screen.peak < 400.f) screen.peak = 1000.f; }
    const auto named = [](const char* name,float otherwise) { const int at = FindArg(const_cast<char*>(name)); return at && at+1 < MAX_ARGS ? float(std::atof(GameArgs[at+1])) : otherwise; };
    static const float named_white = named("-hdr-white",0),named_peak = named("-hdr-peak",0);
    const float usual_white = std::min(std::max(screen.white > 0 ? screen.white : 200.f,80.f),500.f);
    const float usual_peak = screen.peak >= 200.f && screen.peak <= 10000.f ? screen.peak : 1000.f;
    told_white = usual_white; told_peak = usual_peak; told_state = screen.on ? HDR_DISPLAY_READY : HDR_DISPLAY_OFF;
    hdr.white = named_white > 0 ? named_white : OpenGL_preferred_state.hdr_white > 0 ? OpenGL_preferred_state.hdr_white : usual_white;
    hdr.peak = std::max(hdr.white,named_peak > 0 ? named_peak : OpenGL_preferred_state.hdr_peak > 0 ? OpenGL_preferred_state.hdr_peak : usual_peak);
    static unsigned refused = 0;   // the window was, for the screen as it was then; it is not asked for again until that changes
    if (refused && refused == screen.asked) told_state = HDR_DISPLAY_REFUSED;
    hdr.on = OpenGL_preferred_state.hdr_output && screen.on && ScenePictureDeep() && refused != screen.asked;
    if (hdr.on != VK_HdrIsOn() || (hdr.on && (hdr.white != white || hdr.peak != peak))) {
        if (!VK_SetHdr(hdr.on,hdr.white,hdr.peak,pretend) && hdr.on) { hdr.on = false; refused = screen.asked; told_state = HDR_DISPLAY_REFUSED; }
    }
    if (hdr.on != was) AutomatedCaptureLog("hdr output=%d white=%.0f peak=%.0f",hdr.on ? 1 : 0,hdr.white,hdr.peak);
#endif
}

// How far past white a finished picture goes, in the values it holds before the player's own gamma.
float GL4Renderer::ShownMost() const {
    const float gamma = OpenGL_preferred_state.gamma > 0 ? OpenGL_preferred_state.gamma : 1.f;
    return hdr.on ? std::max(1.f,std::pow(hdr.peak/hdr.white,gamma/ScreenGamma)) : 1.f;
}

// Where the finished picture and what lies over it are put: the window, or what is turned into it below.
GLuint GL4Renderer::PresentTarget() {
    if (!hdr.on) return 0;
    hdr_window.Update(std::max(1,OpenGL_state.view_width),std::max(1,OpenGL_state.view_height),GL_RGBA16F,GL_RGBA,GL_FLOAT);
    return hdr_window.Handle();
}
void GL4Renderer::ClearPresentTarget() {
    if (!hdr.on) return;
    GLint draw; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw); const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,PresentTarget()); glDrawBuffer(GL_COLOR_ATTACHMENT0); glDisable(GL_SCISSOR_TEST);
    const float black[4] = {0,0,0,1}; glClearBufferfv(GL_COLOR,0,black);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
}

extern const char* blitVertexSrc;
// Everything it sets is put back but the vertices, which are RestoreLegacy's.
static void DrawWhole(ShaderProgram& program,GLuint target,GLuint picture,int width,int height) {
    const GLboolean blend = glIsEnabled(GL_BLEND),depth = glIsEnabled(GL_DEPTH_TEST),cull = glIsEnabled(GL_CULL_FACE),scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
    GLboolean mask[4]; glGetBooleanv(GL_COLOR_WRITEMASK,mask); GLint draw,view[4]; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw); glGetIntegerv(GL_VIEWPORT,view);
    rend_ClearBoundTextures(); GL_BindFramebufferTexture(picture,0,GL_NEAREST);
    glBindVertexArray(GL_GetFramebufferVAO());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,target); glDrawBuffer(target ? GL_COLOR_ATTACHMENT0 : GL_BACK);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE); glViewport(0,0,width,height);
    glDrawArrays(GL_TRIANGLES,0,3); rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
    if (blend) glEnable(GL_BLEND); if (depth) glEnable(GL_DEPTH_TEST); if (cull) glEnable(GL_CULL_FACE); if (scissor) glEnable(GL_SCISSOR_TEST);
    glColorMask(mask[0],mask[1],mask[2],mask[3]); glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw); glViewport(view[0],view[1],view[2],view[3]);
    rend_ClearBoundTextures(); ShaderProgram::ClearBinding();
}

// The window's picture as such a display is sent it: BT.2020 colours, each on the scale of nits that the eye finds even (ST 2084).
void GL4Renderer::EncodeHdr() {
    if (!hdr.on || !hdr_window.Handle()) return;
    if (!hdr_encode.Handle()) {
        hdr_encode.AttachSource(blitVertexSrc,R"GLSL(#version 450 core
uniform sampler2D picture;
uniform vec4 screen;   // white and the brightest, in nits; what a screen raises its values to; one step of ten bits
out vec4 color;
void main() {
    vec3 nits = min(pow(max(texelFetch(picture,ivec2(gl_FragCoord.xy),0).rgb,vec3(0.0)),vec3(screen.z))*screen.x,vec3(screen.y));
    nits = mat3(0.6274040,0.0690970,0.0163916, 0.3292820,0.9195400,0.0880132, 0.0433136,0.0113612,0.8955950)*nits;
    vec3 part = pow(nits/10000.0,vec3(0.1593017578125));
    vec3 even = pow((0.8359375+18.8515625*part)/(1.0+18.6875*part),vec3(78.84375));
    vec3 at = fract(vec3(52.9829189)*fract(vec3(dot(gl_FragCoord.xy,vec2(0.06711056,0.00583715)))+vec3(0.0,0.3183,0.6796)));
    color = vec4(clamp(even+(at-0.5)*screen.w,vec3(0.0),vec3(1.0)),1.0);
}
)GLSL");
        hdr_encode.Use(); glUniform1i(hdr_encode.FindUniform("picture"),0); hdr_encode_screen = hdr_encode.FindUniform("screen");
    }
    hdr_encode.Use(); glUniform4f(hdr_encode_screen,hdr.white,hdr.peak,ScreenGamma,1.f/1023.f);
    DrawWhole(hdr_encode,0,hdr_window.ColorTextureForRead(),int(hdr_window.Width()),int(hdr_window.Height()));
    RestoreLegacy();

    // What the window was given, for a test to look at: its size, white and brightest, then every value of it. With the options
    // opened by a test, it is the last picture with them on it.
    const int at = FindArg("-capture-hdr-output");
    const bool options = FindArg("-capture-options-output") != 0;
    if (at && at+1 < MAX_ARGS && (options ? display_image.hasOverlay() : AutomatedCaptureFrameIndex() == atoi(GameArgs[std::max(1,FindArg("-capture-frame"))+1]))) {
        const int width = int(hdr_window.Width()),height = int(hdr_window.Height()); std::vector<float> values(size_t(width)*height*4);
        GLint read; glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
        glBindFramebuffer(GL_READ_FRAMEBUFFER,0); glReadBuffer(GL_BACK); glReadPixels(0,0,width,height,GL_RGBA,GL_FLOAT,values.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER,read);
        if (FILE* file = std::fopen(GameArgs[at+1],"wb")) {
            const float head[4] = {float(width),float(height),hdr.white,hdr.peak};
            std::fwrite(head,sizeof(head),1,file); std::fwrite(values.data(),sizeof(float),values.size(),file); std::fclose(file);
        }
    }
}

// The finished picture as an ordinary display would have it, for whoever wants it as a file: light past white closes in on white again.
ColorFramebuffer* GL4Renderer::HdrPictureForReading() {
    if (display_format != GL_RGBA16F || !post_present_framebuffer.Handle()) return nullptr;
    if (!hdr_ordinary.Handle()) {
        hdr_ordinary.AttachSource(blitVertexSrc,"#version 450 core\n" SHOWN_AS_ORDINARY R"GLSL(
uniform sampler2D picture;
uniform vec3 range;   // where the closing in begins, the brightest, and the player's own gamma
out vec4 color;
void main() {
    vec4 drawn = texelFetch(picture,ivec2(gl_FragCoord.xy),0);
    vec3 shown = Ordinary(pow(max(drawn.rgb,vec3(0.0)),vec3(range.z)),range.xy);
    color = vec4(pow(shown,vec3(1.0/range.z)),drawn.a);
}
)GLSL");
        hdr_ordinary.Use(); glUniform1i(hdr_ordinary.FindUniform("picture"),0); hdr_ordinary_range = hdr_ordinary.FindUniform("range");
    }
    GLint draw; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
    hdr_picture.Update(int(post_present_framebuffer.Width()),int(post_present_framebuffer.Height()),GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);   // making it bound it
    hdr_ordinary.Use(); glUniform3f(hdr_ordinary_range,SceneShownKnee(),ShownMost(),OpenGL_preferred_state.gamma > 0 ? OpenGL_preferred_state.gamma : 1.f);
    DrawWhole(hdr_ordinary,hdr_picture.Handle(),post_present_framebuffer.ColorTextureRaw(),int(hdr_picture.Width()),int(hdr_picture.Height()));
    RestoreLegacy();
    return &hdr_picture;
}

void GL4Renderer::CloseHdr() {
    hdr = HdrOutput(); display_format = GL_RGBA8;
    hdr_window.Destroy(); hdr_picture.Destroy(); hdr_encode.Destroy(); hdr_ordinary.Destroy();
}
