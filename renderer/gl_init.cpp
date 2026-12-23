/*
* Descent 3MASTERED
* Copyright (C) 2024 Parallax Software
* Copyright (C) 2024 SaladBadger
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/
#include "gl_local.h"
#include "gameloop.h"
#include "SceneImages.h"
#include "args.h"
#include "enginebrand.h"
#include <stdio.h>
#include <string.h>
#include <string>

#ifdef SDL3
#include <SDL3/SDL_video.h>
#elif WIN32
#define NOMINMAX
#include <Windows.h>
#endif

#if defined(SDL3)
//hmm..
#elif defined(WIN32)
PFNWGLSWAPINTERVALEXTPROC dwglSwapIntervalEXT;
PFNWGLGETSWAPINTERVALEXTPROC dwglGetSwapIntervalEXT;
PFNWGLCREATECONTEXTATTRIBSARBPROC dwglCreateContextAttribsARB;
static PFNWGLCHOOSEPIXELFORMATARBPROC dwglChoosePixelFormatARB;

//	Moved from DDGR library
HWND hOpenGLWnd = NULL;
HDC hOpenGLDC = NULL;
HGLRC ResourceContext;
#endif

bool Already_loaded = false;

constexpr int GL_CORE_MAJOR_VERSION = 4;
constexpr int GL_CORE_MINOR_VERSION = 5;

// Sets default states for our renderer
void GL4Renderer::SetDefaults()
{
	mprintf((0, "Setting states\n"));

	OpenGL_state.cur_color = 0x00FFFFFF;
	OpenGL_state.cur_bilinear_state = -1;
	OpenGL_state.cur_zbuffer_state = -1;
	OpenGL_state.cur_texture_quality = -1;
	OpenGL_state.cur_light_state = LS_GOURAUD;
	OpenGL_state.cur_color_model = CM_MONO;
	OpenGL_state.cur_mip_state = -1;
	OpenGL_state.cur_alpha_type = AT_TEXTURE;

	// Enable some states
	//glAlphaFunc(GL_GREATER, 0);
	//glEnable(GL_ALPHA_TEST);
	glEnable(GL_BLEND);
	//glEnable(GL_DITHER);
	OpenGL_blending_on = true;

#ifndef RELEASE
	if (Fast_test_render)
	{
		//glDisable(GL_DITHER);
	}
#endif

	SetAlphaType(AT_ALWAYS);
	SetAlphaValue(255);
	SetFiltering(1);
	SetLighting(LS_NONE);
	SetTextureType(TT_FLAT);
	SetColorModel(CM_RGB);
	SetZBufferState(1);
	SetZValues(0, 3000);
	OpenGL_last_bound[0] = 9999999;
	OpenGL_last_bound[1] = 9999999;
	OpenGL_last_bound[2] = 9999999;
	OpenGL_last_bound[3] = 9999999;
	Last_texel_unit_set = -1;
	OpenGL_multitexture_state = false;

	SetDrawDefaults();

	//glHint(GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST);
	//glHint(GL_FOG_HINT, GL_NICEST);
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, OpenGL_state.screen_width, OpenGL_state.screen_height);
	glDisable(GL_SCISSOR_TEST);
	//glDepthRange(0.0f, 1.0f);

	if (UseMultitexture)
	{
		glActiveTexture(GL_TEXTURE0 + 1);
		//glClientActiveTextureARB(GL_TEXTURE0 + 1);
		//glHint(GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST);
		//glHint(GL_FOG_HINT, GL_NICEST);

		//glClientActiveTextureARB(GL_TEXTURE0 + 0);

		//glDisable(GL_TEXTURE_2D);
		//glAlphaFunc(GL_GREATER, 0);
		//glEnable(GL_ALPHA_TEST);
		glEnable(GL_BLEND);
		//glEnable(GL_DITHER);
		glBlendFunc(GL_DST_COLOR, GL_ZERO);
		glActiveTexture(GL_TEXTURE0 + 0);
	}
}

#if defined(SDL3)
static GLADapiproc opengl_GLADLoad(const char* name)
{
	void* ptr = SDL_GL_GetProcAddress(name);
	return (GLADapiproc)ptr;
}

int GL4Renderer::Setup(SDL_Window* window)
{
	//Ideally this will set attribute flags here, but SDL wants those to be set before window creation.
	//It might make more sense to delay window creation to when the graphics library initializes when in game mode.
	//But for now, I'll accept a compatibility context.
	GLWindow = window;

	//These are supposed to be before creating a window, but atm they're here. This seems to work on Windows at least.
	//Need more time to figure out how compatibile this is.. or just make the decision before the first window is initialized.
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, GL_CORE_MAJOR_VERSION);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, GL_CORE_MINOR_VERSION);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
	SDL_GLContext context = SDL_GL_CreateContext(window);
	if (context == nullptr)
	{
		Error("GL4Renderer::Setup: SDL_GL_CreateContext failed!\n%s", SDL_GetError());
		return 0;
	}
	if (!SDL_GL_MakeCurrent(window, context))
	{
		Error("GL4Renderer::Setup: SDL_GL_MakeCurrent failed!\n%s", SDL_GetError());
		SDL_GL_DestroyContext(context);
		return 0;
	}
	GLContext = context;

	if (!Already_loaded)
	{
		if (!gladLoadGL(opengl_GLADLoad))
		{
			rend_SetErrorMessage("Failed to load opengl dll!\n");
			Int3();
			return 0;
		}
	}
	if (!GLAD_GL_VERSION_4_5)
	{
		rend_SetErrorMessage("OpenGL implementation does not expose OpenGL 4.5.\n");
		return 0;
	}

	return 1;
}
#elif defined(WIN32)
static HMODULE glDllhandle = nullptr;
static GLADapiproc opengl_GLADLoad(const char* name)
{
	if (!glDllhandle)
	{
		glDllhandle = LoadLibrary("opengl32.dll");
		if (!glDllhandle)
			Error("opengl_GLADLoad: failed to load opengl32.dll!");
	}
	void* ptr = wglGetProcAddress(name);
	//I love OpenGL btw
	if (!ptr || ptr == (void*)1 || ptr == (void*)2 || ptr == (void*)3 || ptr == (void*)-1)
	{
		ptr = GetProcAddress(glDllhandle, name);
	}
	return (GLADapiproc)ptr;
}

//Hack to allow loading wgl extensions.
//Credit to GZDoom for this bit of code
HWND InitDummy()
{
	HMODULE g_hInst = GetModuleHandle(NULL);
	HWND dummy;
	//Create a rect structure for the size/position of the window
	RECT windowRect;
	windowRect.left = 0;
	windowRect.right = 64;
	windowRect.top = 0;
	windowRect.bottom = 64;

	//Window class structure
	WNDCLASS wc;

	//Fill in window class struct
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
	wc.lpfnWndProc = (WNDPROC)DefWindowProc;
	wc.cbClsExtra = 0;
	wc.cbWndExtra = 0;
	wc.hInstance = g_hInst;
	wc.hIcon = LoadIcon(NULL, IDI_WINLOGO);
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.hbrBackground = NULL;
	wc.lpszMenuName = NULL;
	wc.lpszClassName = TEXT("Descent3MasteredOpenGLDummyWindow");

	//Register window class
	if (!RegisterClass(&wc))
	{
		return 0;
	}

	//Set window style & extended style
	DWORD style, exStyle;
	exStyle = WS_EX_CLIENTEDGE;
	style = WS_SYSMENU | WS_BORDER | WS_CAPTION;// | WS_VISIBLE;

	//Adjust the window size so that client area is the size requested
	AdjustWindowRectEx(&windowRect, style, false, exStyle);

	//Create Window
	if (!(dummy = CreateWindowEx(exStyle,
		TEXT("Descent3MasteredOpenGLDummyWindow"),
		TEXT(ENGINE_NAME),
		WS_CLIPSIBLINGS | WS_CLIPCHILDREN | style,
		0, 0,
		windowRect.right - windowRect.left,
		windowRect.bottom - windowRect.top,
		NULL, NULL,
		g_hInst,
		NULL)))
	{
		UnregisterClassW(L"Descent3MasteredOpenGLDummyWindow", g_hInst);
		return 0;
	}
	ShowWindow(dummy, SW_HIDE);

	return dummy;
}

void ShutdownDummy(HWND dummy)
{
	DestroyWindow(dummy);
	UnregisterClass(TEXT("Descent3MasteredOpenGLDummyWindow"), GetModuleHandle(NULL));
}

bool GL_GetWGLExtensionProcs()
{
	HWND DummyHWND = InitDummy();
	HDC DummyDC = GetDC(DummyHWND);

	// Finds an acceptable pixel format to render to
	PIXELFORMATDESCRIPTOR pfd, pfd_copy;
	int pf;
	bool ret = false;

	memset(&pfd, 0, sizeof(pfd));
	pfd.nSize = sizeof(pfd);
	pfd.nVersion = 1;
	pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER | PFD_GENERIC_ACCELERATED;
	pfd.iPixelType = PFD_TYPE_RGBA;

	// Find the user's "best match" PFD
	pf = ChoosePixelFormat(DummyDC, &pfd);
	if (pf == 0)
	{
		Int3();
		//FreeLibrary(opengl_dll_handle);
		goto die;
	}

	mprintf((0, "Choose pixel format successful!\n"));

	// Try and set the new PFD
	if (SetPixelFormat(DummyDC, pf, &pfd) == FALSE)
	{
		DWORD ret = GetLastError();
		Int3();
		//FreeLibrary(opengl_dll_handle);
		goto die;
	}

	mprintf((0, "SetPixelFormat successful!\n"));

	// Get a copy of the newly set PFD
	if (DescribePixelFormat(DummyDC, pf, sizeof(PIXELFORMATDESCRIPTOR), &pfd_copy) == 0)
	{
		Int3();
		//FreeLibrary(opengl_dll_handle);
		goto die;
	}

	// Check the returned PFD to see if it is hardware accelerated
	if ((pfd_copy.dwFlags & PFD_GENERIC_ACCELERATED) == 0 && (pfd_copy.dwFlags & PFD_GENERIC_FORMAT) != 0)
	{
		Int3();
		//FreeLibrary(opengl_dll_handle);
		goto die;
	}

	// Create an OpenGL context, and make it the current context
	HGLRC DummyResourceContext = wglCreateContext(DummyDC);
	if (DummyResourceContext == nullptr)
	{
		DWORD ret = GetLastError();
		//FreeLibrary(opengl_dll_handle);
		Int3();
		goto die;
	}

	ASSERT(DummyResourceContext != nullptr);
	mprintf((0, "Making context current\n"));
	if (!wglMakeCurrent(DummyDC, DummyResourceContext))
	{
		Int3();
		goto die;
	}

	dwglCreateContextAttribsARB = (PFNWGLCREATECONTEXTATTRIBSARBPROC)opengl_GLADLoad("wglCreateContextAttribsARB");
	if (!dwglCreateContextAttribsARB)
	{
		Int3();
		goto die;
	}
	dwglChoosePixelFormatARB =
		(PFNWGLCHOOSEPIXELFORMATARBPROC)opengl_GLADLoad("wglChoosePixelFormatARB");
	if (!dwglChoosePixelFormatARB)
	{
		Int3();
		goto die;
	}

	ret = true;

die:
	if (DummyResourceContext)
	{
		//OpenGL on Windows is lovely.
		//Delete this context so I can make a new one with wglCreateContextAttribsARB
		wglMakeCurrent(nullptr, nullptr);
		wglDeleteContext(DummyResourceContext);
		ReleaseDC(DummyHWND, DummyDC);
	}

	if (DummyHWND)
		ShutdownDummy(DummyHWND);

	return ret;
}

extern bool Renderer_recreating;  // renderer.cpp

// Check for OpenGL support, and start er up
int GL4Renderer::Setup(HDC glhdc)
{
#if defined(D3_VULKAN)
	// The calls GLAD holds lead to one device or the other: they are looked up
	// again when the renderer is started on the one it did not run on before.
	static bool loaded_for_vulkan = false;
	// The title says which it is, and why it is not the one that was asked for.
	const auto entitle = [this](const std::string& device) {
		static std::string title;
		if (title.empty()) { char now[256] = ""; GetWindowTextA(hOpenGLWnd, now, sizeof(now)); title = now; }
		SetWindowTextA(hOpenGLWnd, (title + " - " + device).c_str());
	};
	if (FindArg("-vulkan"))
	{
		char why[256] = "";
		if (VK_Start(hOpenGLWnd, why, sizeof(why)))
		{
			if (gladLoadGL(VK_Load) && GLAD_GL_VERSION_4_5)
			{
				dwglSwapIntervalEXT = VK_SetSwapInterval;
				dwglGetSwapIntervalEXT = VK_SwapInterval;
				Already_loaded = loaded_for_vulkan = true;
				entitle("Vulkan");
				return 1;
			}
			VK_Stop(false);
			loaded_for_vulkan = true;
			snprintf(why, sizeof(why), "its calls could not be loaded");
		}
		mprintf((0, "Vulkan is not used (%s); OpenGL is.\n", why));
		AutomatedCaptureLog("vulkan: not used (%s); OpenGL is", why);
		entitle(std::string("OpenGL (no Vulkan: ") + why + ")");
	}
	if (loaded_for_vulkan)
		Already_loaded = loaded_for_vulkan = false;
#endif
	if (!GL_GetWGLExtensionProcs())
	{
		mprintf((0, "Dummy GL context failed!\n"));
		return 0;
	}

	// Select the real window's format through WGL_ARB_pixel_format. This is the
	// conventional modern WGL path used by SDL, GLFW, and GZDoom; the legacy
	// ChoosePixelFormat call above exists only to bootstrap the dummy context.
	const int pixel_attributes[] =
	{
		WGL_DRAW_TO_WINDOW_ARB, TRUE,
		WGL_SUPPORT_OPENGL_ARB, TRUE,
		WGL_DOUBLE_BUFFER_ARB, TRUE,
		WGL_PIXEL_TYPE_ARB, WGL_TYPE_RGBA_ARB,
		WGL_ACCELERATION_ARB, WGL_FULL_ACCELERATION_ARB,
		WGL_RED_BITS_ARB, 8,
		WGL_GREEN_BITS_ARB, 8,
		WGL_BLUE_BITS_ARB, 8,
		WGL_ALPHA_BITS_ARB, 8,
		WGL_DEPTH_BITS_ARB, 24,
		WGL_STENCIL_BITS_ARB, 8,
		0
	};
	int pf = 0;
	UINT format_count = 0;
	if (!dwglChoosePixelFormatARB(glhdc, pixel_attributes, nullptr, 1,
			&pf, &format_count) || format_count == 0)
	{
		Int3();
		return NULL;
	}

	PIXELFORMATDESCRIPTOR pfd = {};
	if (DescribePixelFormat(glhdc, pf, sizeof(pfd), &pfd) == 0)
	{
		Int3();
		return NULL;
	}

	if (SetPixelFormat(glhdc, pf, &pfd) == FALSE)
	{
		Int3();
		return NULL;
	}

	mprintf((0, "WGL_ARB_pixel_format selected format %d (%d-bit color, %d-bit depth, %d-bit stencil).\n",
		pf, pfd.cColorBits, pfd.cDepthBits, pfd.cStencilBits));

	// Reject Microsoft's software implementation. Full acceleration was already
	// required in the ARB query, but retaining this check makes the failure mode
	// explicit if a driver reports an inconsistent format.
	if ((pfd.dwFlags & PFD_GENERIC_ACCELERATED) == 0 &&
		(pfd.dwFlags & PFD_GENERIC_FORMAT) != 0)
	{
		Int3();
		return NULL;
	}

	GLint attribs[] =
	{
		WGL_CONTEXT_MAJOR_VERSION_ARB, GL_CORE_MAJOR_VERSION,
		WGL_CONTEXT_MINOR_VERSION_ARB, GL_CORE_MINOR_VERSION,
		WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
#if defined(GL_DEBUG) && !defined(NDEBUG)
		WGL_CONTEXT_FLAGS_ARB, WGL_CONTEXT_DEBUG_BIT_ARB,
		#endif
		0
	};

	// Create an OpenGL context, and make it the current context
	//ResourceContext = wglCreateContext((HDC)glhdc);
	ResourceContext = dwglCreateContextAttribsARB((HDC)glhdc, nullptr, attribs);
	if (ResourceContext == NULL)
	{
		DWORD ret = GetLastError();
		//FreeLibrary(opengl_dll_handle);
		Int3();
		return NULL;
	}

	ASSERT(ResourceContext != NULL);
	mprintf((0, "Making context current\n"));
	if (!wglMakeCurrent((HDC)glhdc, ResourceContext))
		Int3();
	ShaderProgram::AheadFor(glhdc);

	dwglCreateContextAttribsARB = (PFNWGLCREATECONTEXTATTRIBSARBPROC)opengl_GLADLoad("wglCreateContextAttribsARB");
	if (!dwglCreateContextAttribsARB)
	{
		Error("Cannot load wglCreateContextAttribsARB!");
		return 0;
	}

	if (!Already_loaded)
	{
		if (!gladLoadGL(opengl_GLADLoad))
		{
			rend_SetErrorMessage("Failed to load opengl dll!\n");
			Int3();
			return 0;
		}
	}
	if (!GLAD_GL_VERSION_4_5)
	{
		rend_SetErrorMessage("OpenGL implementation does not expose OpenGL 4.5.\n");
		return 0;
	}

	dwglSwapIntervalEXT = (PFNWGLSWAPINTERVALEXTPROC)opengl_GLADLoad("wglSwapIntervalEXT");
	dwglGetSwapIntervalEXT = (PFNWGLGETSWAPINTERVALEXTPROC)opengl_GLADLoad("wglGetSwapIntervalEXT");

	Already_loaded = true;

	return 1;

}
#endif

void GL4Renderer::ApplySwapInterval()
{
	// OpenGL's swap stands still until the screen has taken the picture, which cost three to four milliseconds a frame,
	// so the option is Vulkan's; the switch asks for it all the same.
	int interval = OpenGL_preferred_state.vsync && (VK_Active() || FindArg("-vsync") || FindArg("-sync-rounds")) ? 1 : 0;
	const int swap_interval_arg = FindArg("-swapinterval");
	const char* swap_interval_value = swap_interval_arg ? GetArg(swap_interval_arg + 1) : nullptr;
	if (swap_interval_value)
	{
		char* end = nullptr;
		const long requested = strtol(swap_interval_value, &end, 10);
		if (end != swap_interval_value && *end == '\0' && requested >= -1 && requested <= 1)
			interval = static_cast<int>(requested);
		else
			mprintf((0, "Ignoring invalid -swapinterval value; expected -1, 0, or 1.\n"));
	}

#if defined(SDL3)
	if (!SDL_GL_SetSwapInterval(interval))
	{
		mprintf((0, "SDL_GL_SetSwapInterval(%d) failed: %s\n", interval, SDL_GetError()));
		return;
	}
	mprintf((0, "OpenGL swap interval requested %d, actual %d.\n", interval, SDL_GL_GetSwapInterval()));
#elif defined(WIN32)
	if (!dwglSwapIntervalEXT)
	{
		mprintf((0, "WGL_EXT_swap_control not available; swap interval request %d ignored.\n", interval));
		return;
	}

	if (!dwglSwapIntervalEXT(interval))
	{
		mprintf((0, "wglSwapIntervalEXT(%d) failed with %lu.\n", interval, (unsigned long)GetLastError()));
		return;
	}

	if (dwglGetSwapIntervalEXT)
		mprintf((0, "OpenGL swap interval requested %d, actual %d.\n", interval, dwglGetSwapIntervalEXT()));
	else
		mprintf((0, "OpenGL swap interval set to %d.\n", interval));
#endif
}

// Gets some specific information about this particular flavor of opengl
void GL4Renderer::GetInformation()
{
	const char* version = (const char*)glGetString(GL_VERSION);
	glGetIntegerv(GL_MAJOR_VERSION, &RendererOpenGLMajorVersion);
	glGetIntegerv(GL_MINOR_VERSION, &RendererOpenGLMinorVersion);
	if (version != nullptr)
		snprintf(RendererOpenGLVersionString, sizeof(RendererOpenGLVersionString), "%s", version);
	else
		RendererOpenGLVersionString[0] = '\0';

	mprintf((0, "OpenGL Vendor: %s\n", glGetString(GL_VENDOR)));
	mprintf((0, "OpenGL Renderer: %s\n", glGetString(GL_RENDERER)));
	mprintf((0, "OpenGL Version: %s\n", version ? version : "unknown"));
	mprintf((0, ENGINE_NAME " GL core path requested 4.5, got %d.%d (%s)\n",
		RendererOpenGLMajorVersion, RendererOpenGLMinorVersion, RendererOpenGLVersionString));
}

#if defined(WIN32) && !defined(SDL3)
void APIENTRY GL_LogDebugMsg(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* msg, const void* user)
{
    if (user) {
        if (type == GL_DEBUG_TYPE_ERROR) Error("Scene inspection GL diagnostic: %s",msg);
        return;
    }
	mprintf((0, "OpenGL debug msg %d: %s\n", id, msg));
}
#endif

// Sets up our OpenGL rendering context
// Returns 1 if ok, 0 if something bad
int GL4Renderer::Init(oeApplication* app, renderer_preferred_state* pref_state)
{
	//int width,height;
	int retval = 1;

	mprintf((0, "Setting up opengl mode!\n"));

	if (pref_state)
	{
		OpenGL_preferred_state = *pref_state;
	}

	if (app != NULL)
	{
		ParentApplication = app;
	}

	int windowX = 0, windowY = 0;
#if defined(SDL3)
	SDLApplication* sdlapp = dynamic_cast<SDLApplication*>(ParentApplication);
	assert(sdlapp);
	if (sdlapp)
	{
		InitImages();
		UpdateWindow();
		if (!Setup(sdlapp->GetWindow()))
		{
			//opengl_Close();
			return 0;
		}

		OpenGL_debugging_enabled = false; //can fix
		OpenGL_buffer_storage_enabled = CheckExtension("GL_ARB_buffer_storage");
	}
	else
	{
		Error("GL4Renderer::Init: Can't get app ptr");
	}
#elif defined(WIN32)
	/***********************************************************
	*               WINDOWS OPENGL
	***********************************************************
	*/
	static HWnd hwnd = NULL;
	if (ParentApplication != NULL)
	{
		hwnd = static_cast<HWnd>(reinterpret_cast<oeWin32Application*>(ParentApplication)->m_hWnd);
	}

	memset(&OpenGL_state, 0, sizeof(rendering_state));

	//	These values are set here - samir
	if (app != NULL)
	{
		hOpenGLWnd = (HWND)((oeWin32Application*)app)->m_hWnd;
	}

	hOpenGLDC = GetDC(hOpenGLWnd);

	InitImages();
	UpdateWindow();

	if (!Setup(hOpenGLDC))
	{
		//opengl_Close();
		return 0;
	}

#if defined(GL_DEBUG) && !defined(NDEBUG)
	OpenGL_debugging_enabled = GLAD_GL_VERSION_4_5 || CheckExtension("GL_KHR_debug");
	if (OpenGL_debugging_enabled)
	{
		glDebugMessageCallback(GL_LogDebugMsg, nullptr);
	}
#else
	OpenGL_debugging_enabled = false;
#endif
    // Renderer selection must not silently enable synchronous driver diagnostics.
    // Keep those explicit (and enabled by the revision-audit verification runs).
    if ((FindArg("-scene-gl-debug") || FindArg("-scene-geometry-revision-audit")) &&
        (GLAD_GL_VERSION_4_5 || CheckExtension("GL_KHR_debug"))) {
        glEnable(GL_DEBUG_OUTPUT); glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(GL_LogDebugMsg,reinterpret_cast<const void*>(1));
    }

	OpenGL_buffer_storage_enabled = CheckExtension("GL_ARB_buffer_storage");

#elif defined(__LINUX__)
	/***********************************************************
	*               LINUX OPENGL
	***********************************************************
	*/
	// Setup OpenGL_state.screen_width & OpenGL_state.screen_height & width & height
	width = OpenGL_preferred_state.width;
	height = OpenGL_preferred_state.height;

	if (!opengl_Setup(app, &width, &height))
	{
		opengl_Close();
		return 0;
	}

	memset(&OpenGL_state, 0, sizeof(rendering_state));
	OpenGL_state.screen_width = width;
	OpenGL_state.screen_height = height;
#else
	// Setup OpenGL_state.screen_width & OpenGL_state.screen_height & width & height

#endif
	// Get some info
	GetInformation();
	OpenGL_max_anisotropy = 1.0f;
	if (CheckExtension("GL_EXT_texture_filter_anisotropic") ||
		CheckExtension("GL_ARB_texture_filter_anisotropic"))
	{
		glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &OpenGL_max_anisotropy);
		OpenGL_max_anisotropy = std::max(1.0f, OpenGL_max_anisotropy);
	}
	mprintf((0, "OpenGL maximum anisotropy: %.0fx\n", OpenGL_max_anisotropy));
	GLfloat line_width_range[2] = {1.0f, 1.0f};
	GLfloat point_size_range[2] = {1.0f, 1.0f};
	glGetFloatv(GL_ALIASED_LINE_WIDTH_RANGE, line_width_range);
	glGetFloatv(GL_ALIASED_POINT_SIZE_RANGE, point_size_range);
	max_line_width = line_width_range[1];
	max_point_size = point_size_range[1];

	//Initialize the common buffer that will be shared across shaders.
	InitShaders();

	framebuffer_ok = false;
	if (glGenFramebuffers == nullptr)
	{
		Error("OpenGL implementation does not appear to expose OpenGL 4.5.");
		return 0;
	}
	framebuffer_ok = true;

	// Update framebuffer
	UpdateFramebuffer();

	mprintf((0, "Setting up multitexture...\n"));

	//In this shader world, multitexture is always supported.
	UseMultitexture = true;
	OpenGL_packed_pixels = false;

	InitCache();

	if (UseMultitexture)
		mprintf((0, "Using multitexture."));
	else
		mprintf((0, "Not using multitexture."));

	SetUploadBufferSize(256, 256);
	SetDefaults();

	// Default passthrough viewport.
	SetViewport();

	//g3_ForceTransformRefresh();

	CHECK_ERROR(4);

	OpenGL_state.initted = 1;

	mprintf((0, "OpenGL initialization at %d x %d was successful.\n", OpenGL_state.screen_width, OpenGL_state.screen_height));

	ApplySwapInterval();

    scene_readonly_depth_supported.fill(false);
    if (GLAD_GL_VERSION_4_5 && glTextureBarrier && glGetInternalformativ) {
        for (int packed=0;packed<2;++packed) {
            const GLenum format=packed ? GL_DEPTH32F_STENCIL8 : GL_DEPTH_COMPONENT32F;
            GLint depth_test=0,stencil_test=GL_FULL_SUPPORT,stencil_write=GL_FULL_SUPPORT;
            glGetInternalformativ(GL_TEXTURE_2D,format,GL_SIMULTANEOUS_TEXTURE_AND_DEPTH_TEST,1,&depth_test);
            if(packed) {
                glGetInternalformativ(GL_TEXTURE_2D,format,GL_SIMULTANEOUS_TEXTURE_AND_STENCIL_TEST,1,&stencil_test);
                glGetInternalformativ(GL_TEXTURE_2D,format,GL_SIMULTANEOUS_TEXTURE_AND_STENCIL_WRITE,1,&stencil_write);
            }
            scene_readonly_depth_supported[packed]=depth_test==GL_FULL_SUPPORT &&
                stencil_test==GL_FULL_SUPPORT && stencil_write==GL_FULL_SUPPORT;
            if(FindArg("-capture-frame")) AutomatedCaptureLog(
                "scene readonly-depth support packed=%d depth=%x stencil_test=%x stencil_write=%x",
                packed,depth_test,stencil_test,stencil_write);
        }
    }

	extern const char* blitVertexSrc;
	extern const char* blitFragmentSrc;
	extern const char* fontVertexSrc;
	extern const char* fontFragmentSrc;
	extern const char* motionVectorDebugFragmentSrc;
	extern const char* pixelMotionBlurFragmentSrc;
	blitshader.AttachSource(blitVertexSrc, blitFragmentSrc);
	blitshader.Use();
	GLint blitshader_source = blitshader.FindUniform("heh");
	if (blitshader_source != -1)
		glUniform1i(blitshader_source, 0);
	blitshader_gamma = blitshader.FindUniform("gamma");
	blitshader_dither = blitshader.FindUniform("dither");
	if (blitshader_gamma == -1)
		Error("GLRenderer::Init: Failed to find gamma uniform!");
	blitshader_uv_origin = blitshader.FindUniform("uv_origin");
	blitshader_uv_scale = blitshader.FindUniform("uv_scale");
	if (blitshader_uv_origin != -1)
		glUniform2f(blitshader_uv_origin, 0.0f, 0.0f);
	if (blitshader_uv_scale != -1)
		glUniform2f(blitshader_uv_scale, 1.0f, 1.0f);


	fontshader.AttachSource(fontVertexSrc, fontFragmentSrc);
	fontshader.Use();
	fontshader_texture = fontshader.FindUniform("fonttexture");
	if (fontshader_texture == -1)
		Error("GLRenderer::Init: Failed to find font texture uniform!");
	glUniform1i(fontshader_texture, 0);
	GLuint font_common_block = glGetUniformBlockIndex(fontshader.Handle(), "CommonBlock");
	if (font_common_block != GL_INVALID_INDEX)
		glUniformBlockBinding(fontshader.Handle(), font_common_block, 1);

	motionvectordebugshader.AttachSource(blitVertexSrc, motionVectorDebugFragmentSrc);
	motionvectordebugshader.Use();
	motionvectordebug_velocity_source = motionvectordebugshader.FindUniform("velocity_source");
	motionvectordebug_depth_source = motionvectordebugshader.FindUniform("depth_source");
	motionvectordebug_object_id_source = motionvectordebugshader.FindUniform("object_id_source");
	motionvectordebug_uv_origin = motionvectordebugshader.FindUniform("uv_origin");
	motionvectordebug_uv_scale = motionvectordebugshader.FindUniform("uv_scale");
	motionvectordebug_screen_size = motionvectordebugshader.FindUniform("screen_size");
	motionvectordebug_current_projection = motionvectordebugshader.FindUniform("current_projection");
	motionvectordebug_current_inverse_modelview =
		motionvectordebugshader.FindUniform("current_inverse_modelview");
	motionvectordebug_previous_view_projection =
		motionvectordebugshader.FindUniform("previous_view_projection");
	motionvectordebug_has_static_reconstruction =
		motionvectordebugshader.FindUniform("has_static_reconstruction");
	motionvectordebug_has_dynamic_velocity =
		motionvectordebugshader.FindUniform("has_dynamic_velocity");
	if (motionvectordebug_velocity_source != -1)
		glUniform1i(motionvectordebug_velocity_source, 0);
	if (motionvectordebug_depth_source != -1)
		glUniform1i(motionvectordebug_depth_source, 1);
	if (motionvectordebug_object_id_source != -1)
		glUniform1i(motionvectordebug_object_id_source, 2);
	if (motionvectordebug_uv_origin == -1 || motionvectordebug_uv_scale == -1 ||
		motionvectordebug_screen_size == -1 || motionvectordebug_depth_source == -1 ||
		motionvectordebug_object_id_source == -1 || motionvectordebug_current_projection == -1 ||
		motionvectordebug_current_inverse_modelview == -1 ||
		motionvectordebug_previous_view_projection == -1 ||
		motionvectordebug_has_static_reconstruction == -1 ||
		motionvectordebug_has_dynamic_velocity == -1)
		Error("GLRenderer::Init: Failed to find motion-vector debug uniforms!");

	motionblurshader.AttachSource(blitVertexSrc, pixelMotionBlurFragmentSrc);
	motionblurshader.Use();
	motionblur_color_source = motionblurshader.FindUniform("color_source");
	motionblur_velocity_source = motionblurshader.FindUniform("velocity_source");
	motionblur_depth_source = motionblurshader.FindUniform("depth_source");
	motionblur_object_id_source = motionblurshader.FindUniform("object_id_source");
	motionblur_velocity_uv_origin = motionblurshader.FindUniform("velocity_uv_origin");
	motionblur_velocity_uv_scale = motionblurshader.FindUniform("velocity_uv_scale");
	motionblur_strength = motionblurshader.FindUniform("strength");
	motionblur_legacy_object_strength = motionblurshader.FindUniform("legacy_object_strength");
	motionblur_center_suppression = motionblurshader.FindUniform("center_suppression");
	motionblur_legacy_object_center_suppression =
		motionblurshader.FindUniform("legacy_object_center_suppression");
	motionblur_sample_count = motionblurshader.FindUniform("sample_count");
	motionblur_current_projection = motionblurshader.FindUniform("current_projection");
	motionblur_current_inverse_modelview = motionblurshader.FindUniform("current_inverse_modelview");
	motionblur_previous_view_projection = motionblurshader.FindUniform("previous_view_projection");
	motionblur_has_static_reconstruction = motionblurshader.FindUniform("has_static_reconstruction");
	motionblur_has_dynamic_velocity = motionblurshader.FindUniform("has_dynamic_velocity");
	motionblur_player_translation_delta = motionblurshader.FindUniform("player_translation_delta");
	if (motionblur_color_source != -1)
		glUniform1i(motionblur_color_source, 0);
	if (motionblur_velocity_source != -1)
		glUniform1i(motionblur_velocity_source, 1);
	if (motionblur_depth_source != -1)
		glUniform1i(motionblur_depth_source, 3);
	if (motionblur_object_id_source != -1)
		glUniform1i(motionblur_object_id_source, 4);
	if (motionblur_color_source == -1 || motionblur_velocity_source == -1 ||
		motionblur_depth_source == -1 || motionblur_object_id_source == -1 ||
		motionblur_velocity_uv_origin == -1 || motionblur_velocity_uv_scale == -1 ||
		motionblur_strength == -1 || motionblur_legacy_object_strength == -1 ||
		motionblur_center_suppression == -1 ||
		motionblur_legacy_object_center_suppression == -1 ||
		motionblur_sample_count == -1 ||
		motionblur_current_projection == -1 || motionblur_current_inverse_modelview == -1 ||
		motionblur_previous_view_projection == -1 || motionblur_has_static_reconstruction == -1 ||
		motionblur_has_dynamic_velocity == -1 || motionblur_player_translation_delta == -1)
		Error("GLRenderer::Init: Failed to find pixel motion blur uniforms!");

	ShaderProgram::ClearBinding();

	bloom.InitShaders();
	ao.InitShaders();

	//Simple shader for testing, before everything is made to use shaders.
	extern const char* testVertexSrc;
	extern const char* testFragmentSrc;
	testshader.AttachSource(testVertexSrc, testFragmentSrc);

	//[ISB] moved here.. stupid.
	SetGammaValue(OpenGL_preferred_state.gamma);

	return retval;
}

// Releases the rendering context
const GL4Renderer::ImageReductionProgram& GL4Renderer::BindImageReduction(float gamma,bool display_output)
{
    const bool linear=d3scene::imageReductionIsLinear(gamma) &&
        !(FindArg("-capture-frame") && FindArg("-scene-general-reduction-reference"));
    auto& program=image_reduction_programs[(linear ? 1 : 0)+(display_output ? 2 : 0)];
    if(!program.shader.Handle()) {
        extern const char* blitVertexSrc;
        extern const char* downsampleFragmentSrc;
        std::string source=downsampleFragmentSrc;
        if(linear) source.insert(source.find('\n')+1,"#define SCENE_LINEAR_REDUCTION 1\n");
        if(display_output) source.insert(source.find('\n')+1,"#define SCENE_DISPLAY_REDUCTION 1\n");
        program.shader.AttachSource(blitVertexSrc,source.c_str());
        program.shader.Use();
        glUniform1i(program.shader.FindUniform("heh"),0);
        program.gamma=program.shader.FindUniform("gamma"); program.dither=program.shader.FindUniform("dither");
        program.destination_origin=program.shader.FindUniform("dest_origin");
        program.source_origin=program.shader.FindUniform("source_visible_origin");
        program.source_size=program.shader.FindUniform("source_visible_size");
        if((!linear && program.gamma<0) || program.destination_origin<0 || program.source_origin<0 || program.source_size<0)
            Error("Image reduction program lost its declared interface");
    } else program.shader.Use();
    return program;
}

void GL4Renderer::Close()
{
#if defined(SDL3)
	if (GLWindow && GLContext)
		SDL_GL_MakeCurrent(GLWindow, GLContext);
#endif

	CHECK_ERROR(5);
	glFinish();
	DestroySceneResources();
	DestroyScenePrograms();

	blitshader.Destroy();
	for(auto& program : image_reduction_programs) program.shader.Destroy();
	for(auto& kind : scene_shown_programs) for(auto& program : kind) program.Destroy();
	CloseHdr();
	fontshader.Destroy();
	motionvectordebugshader.Destroy();
	motionblurshader.Destroy();
	bloom.DestroyShaders();
	ao.Destroy();

	ShaderProgram::StopAhead(!Renderer_recreating);

	FreeImages();
	DestroyFontBatchResources();
	if (framebuffer_ok)
		CloseFramebuffer();

	DestroyPersistentDrawBuffer();
	glFinish();

#if defined(SDL3)
	if (GLContext)
	{
		SDL_GL_MakeCurrent(GLWindow, nullptr);
		SDL_GL_DestroyContext(GLContext);
		GLContext = nullptr;
	}
	GLWindow = nullptr;
#elif defined(WIN32)
	if (!VK_Active())
	{
		wglMakeCurrent(NULL, NULL);
		wglDeleteContext(ResourceContext);
	}
#if defined(D3_VULKAN)
	else
		VK_Stop(!Renderer_recreating);
#endif
#elif defined(__LINUX__)
	// SDL_Quit() handles this for us.
#else

#endif

	FreeUploadBuffers();

	FreeCache();

#if defined(WIN32) && !defined(SDL3)
	//	I'm freeing the DC here - samir
	ReleaseDC(hOpenGLWnd, hOpenGLDC);
#endif

	//mod_FreeModule (OpenGLDLLHandle);
	OpenGL_state.initted = 0;
}


void GL4Renderer::ThreadMakeCurrent(bool current)
{
#if defined(SDL3)
	if (!SDL_GL_MakeCurrent(GLWindow, current ? GLContext : nullptr))
		Error("GL4Renderer::ThreadMakeCurrent failed: %s", SDL_GetError());
#elif defined(WIN32)
	if (VK_Active()) return;
	if (!wglMakeCurrent(current ? hOpenGLDC : nullptr, current ? ResourceContext : nullptr))
		Error("GL4Renderer::ThreadMakeCurrent failed: %lu", GetLastError());
#endif
}
