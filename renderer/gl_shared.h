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

//gl_shared.h
//Things shared by both the compatibility and core implementations.

#pragma once
#include <glad/gl.h>
#include "vk_device.h"
#include "pserror.h"
#include "SceneView.h"

//uncomment to express your love for the best graphics API ever designed and enable extra error checking to show your love.
//#define I_LOVE_OPENGL

#ifdef I_LOVE_OPENGL
constexpr void CHECK_ERROR(int n) //need to decide what it does.
{
	GLenum err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((1, "GL Error in context %d: %x\n", n, err));
		Int3();
	}
}
#else
#define CHECK_ERROR(n)
#endif

struct CommonBlock
{
	float projection[16];
	float modelview[16];
	float pad[32];
};

//Shader definition nonsense
constexpr int SF_HASCOMMON = 1; //Shader will use the common block
constexpr int SF_HASROOM = 2; //Shader will use the room (fog, brightness) block
constexpr int SF_HASSPECULAR = 4; //Shader will use the specular block

struct ShaderDefinition
{
	const char* name;
	int flags; //see SF_ flags above
	const char* vertex_filename;
	const char* fragment_filename;
};

class ShaderProgram
{
	static constexpr int DYNAMIC_LIGHT_CACHE_CAPACITY =
		RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS;
	struct DynamicLightingState
	{
		GLfloat face_normal[3];
		GLfloat positions[DYNAMIC_LIGHT_CACHE_CAPACITY][3];
		GLfloat colors[DYNAMIC_LIGHT_CACHE_CAPACITY][3];
		GLfloat radii[DYNAMIC_LIGHT_CACHE_CAPACITY];
		GLfloat specular_positions[DYNAMIC_LIGHT_CACHE_CAPACITY][3];
		GLfloat specular_radii[DYNAMIC_LIGHT_CACHE_CAPACITY];
		GLfloat specular_scalars[DYNAMIC_LIGHT_CACHE_CAPACITY];
		GLfloat falloffs[DYNAMIC_LIGHT_CACHE_CAPACITY];
		GLfloat directions[DYNAMIC_LIGHT_CACHE_CAPACITY][3];
		GLfloat dot_ranges[DYNAMIC_LIGHT_CACHE_CAPACITY];
		GLint directional[DYNAMIC_LIGHT_CACHE_CAPACITY];
	};

	GLuint m_name;
	GLuint m_begun = 0;  // on its way: given to the driver, and not yet asked after
	static int s_acts;
	static bool s_missing;
	bool Attach(std::initializer_list<std::pair<GLenum, const char*>> shaders);
	void Begin(std::initializer_list<std::pair<GLenum, const char*>> shaders);
	bool Arrived() const;
	void TakeBack(bool wanted);
	void Finish();
	GLint m_dynamic_light_count = -1;
	GLint m_dynamic_face_normal = -1;
	GLint m_dynamic_light_positions = -1;
	GLint m_dynamic_light_colors = -1;
	GLint m_dynamic_light_radii = -1;
	GLint m_dynamic_light_specular_positions = -1;
	GLint m_dynamic_light_specular_radii = -1;
	GLint m_dynamic_light_specular_scalars = -1;
	GLint m_dynamic_light_falloffs = -1;
	GLint m_dynamic_light_directions = -1;
	GLint m_dynamic_light_dot_ranges = -1;
	GLint m_dynamic_light_directional = -1;
	int m_last_dynamic_light_count = -1;
	DynamicLightingState m_last_dynamic_lighting = {};
	bool m_last_dynamic_lighting_valid = false;

	//CreateCommonBindings will find common uniforms and set their default bindings.
	//This includes the common block, which must be named "common",
	//and sampler2Ds named "colortexture", "lightmaptexture", and others later.
	void CreateCommonBindings(int bindindex);
public:
	ShaderProgram()
	{
		m_name = 0;
	}

	// These say false where the program is only on its way (Ahead): whoever asked leaves it at that, and asks again.
	bool AttachSource(const char* vertexsource, const char* fragsource);
	bool AttachComputeSource(const char* source);
	// Whether there is nothing to be done about it now: it is there, or it is asked for ahead of need and left for later.
	bool Settled();
	// Programs asked for ahead of need, for a choice that may be made in the menu. Between Ahead and EndAhead a program that
	// is not there is given to the driver's own threads and not waited for, and one that has come back is taken up, as many
	// as are allowed; EndAhead says whether all that were asked for are there. False from CanBeAhead: the driver would do
	// all of it on the spot.
	static bool CanBeAhead();
	static void Ahead(int acts, bool awaited);  // awaited: the choice has been made, and all speed is wanted
	static bool EndAhead();
	static void AheadFor(void* window);
	static void StopAhead(bool for_good);
	struct Making;
private:
	std::shared_ptr<Making> m_making;
public:
	void AttachSourceFromDefiniton(ShaderDefinition& def);
	//Attaches strings with some preprocessor statements.
	//Defines USE_TEXTURING if textured is true.
	//Defines USE_LIGHTMAP if lightmapped is true.
	//Defines USE_SPECULAR if speculared is true.
	void AttachSourcePreprocess(const char* vertexsource, const char* fragsource, bool textured, bool lightmapped, bool speculared, bool fogged);
	GLint FindUniform(const char* uniform);
	void Destroy();

	void Use();
	void ApplyDynamicLighting(int count, const float* face_normal, const GLfloat* positions,
		const GLfloat* colors, const GLfloat* radii, const GLfloat* specular_positions,
		const GLfloat* specular_radii, const GLfloat* specular_scalars, const GLfloat* falloffs, const GLfloat* directions,
		const GLfloat* dot_ranges, const GLint* directional);

	//Replacement for glUseProgram(0) that nulls the last binding.
	static void ClearBinding();
	static ShaderProgram* Current();

	GLuint Handle() const
	{
		return m_name;
	}
};

// Single-sample depth owned by effect consumers, independent of scene color.
class DepthFramebuffer {
	GLuint framebuffer = 0, texture = 0;
	uint32_t width = 0, height = 0;
public:
	void Update(uint32_t w,uint32_t h);
	void Destroy();
	GLuint Handle() const { return framebuffer; }
	GLuint DepthTextureRaw() const { return texture; }
	GLuint DepthTextureForRead() const { return texture; }
	uint32_t Width() const { return width; }
	uint32_t Height() const { return height; }
	void BlitDepthTo(GLuint target,unsigned x,unsigned y,unsigned w,unsigned h);
};

class Framebuffer
{
	// Storage precision follows the product: legacy-range world/display color
	// uses RGBA8; filtering and motion intermediates retain floating point.
	GLuint		m_name, m_subname;
	GLuint		m_colorname, m_subcolorname, m_depthname, m_subdepthname;
	uint32_t	m_width, m_height;
	uint32_t	m_samples;
	uint32_t	m_requested_samples;
	GLint m_color_format = GL_RGBA16F;
	bool m_stencil = false, m_requested_stencil = false;
	// Whether each sample's color can be read by itself, and whether the sub
	// color holds a finished picture that a pass of the caller's made of it.
	bool m_sampled = false, m_shown = false;
	// Storage swaps may change sample count without destroying this owner.
	std::array<ShaderProgram,3> m_depth_resolve_shaders;
	ShaderProgram m_depth_copy_shader;
	//Track whether the MSAA->sub resolve is up to date. Each MSAA resolve blit
	//costs W*H*samples of bandwidth, and multiple post-process stages can ask
	//for the resolved depth/color in a single frame. We skip the blit when the
	//cached sub framebuffer already matches the MSAA contents.
	bool		m_subcolor_dirty;
	bool		m_subdepth_dirty;

	bool Allocate(int width, int height, int msaa_samples, GLint color_format, bool stencil, bool sampled);
	bool ReadsSubColor() const { return m_samples >= 2 || m_shown; }
	//Used when multisampling is enabled. Blits the requested buffers to the non-multisample sub framebuffer.
	//Leaves the sub framebuffer bound for reading to finish the blit.
	void SubFramebufferBlit(GLbitfield mask);
	void ResolveDepth();
public:
	Framebuffer();
	// Makes the program that depth is resolved with, ahead of its first use.
	void PrepareDepthResolve();
	// Transfer complete framebuffer storage between compositor roles without
	// copying pixels. Resolve shaders are context-owned and storage-independent.
	void SwapStorage(Framebuffer& other);
	// Transfer compatible single-sample color ownership without moving depth,
	// stencil, or the framebuffer's other scene exports.
	bool SwapColorStorage(Framebuffer& other);
	// Optional transient coverage on the raster target. Exported
	// depth remains D32F; no stencil data is exported to image-space consumers.
	void Update(int width, int height, int msaa_samples, GLint color_format = GL_RGBA16F, bool stencil = false, bool sampled = false);
	// Makes the color that is read from here on with the given program, which
	// finds this one's own color, sample by sample if it has them, at unit 0.
	// It holds until the color is next marked dirty.
	void ShowColor(ShaderProgram& program);
	bool HasStencil() const { return m_stencil; }
	void Destroy();
	//Mark the resolved sub framebuffer as stale. Call after writing to the MSAA
	//attachments so the next read triggers a fresh resolve.
	void MarkColorDirty() { m_subcolor_dirty = true; m_shown = false; }
	void MarkDepthDirty() { m_subdepth_dirty = true; }
	void MarkAllDirty() { MarkColorDirty(); m_subdepth_dirty = true; }
	//Clears only the color attachment alpha channel. Used after the scene
	//capture so later cockpit/HUD draws can accumulate overlay coverage.
	void ClearAlphaToZero();
	//Blits to the target framebuffer using glBlitFramebuffer.
	//Will set current read framebuffer to m_name.
	void BlitToRaw(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h, GLenum filter = GL_NEAREST);
	//Blits the depth buffer to the target framebuffer with nearest-neighbor scaling.
	//Resolves multisampling first if needed.
	void BlitDepthTo(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h);
	// Export D32F depth, including conversion from packed raster depth/stencil.
	void CopyDepthRegionTo(GLuint target, int sx, int sy, int sw, int sh, int x, int y, int w, int h);
	//Blits to the target framebuffer using a draw. Bind desired shader before calling.
	//Will set current read framebuffer to m_name. Will not trash viewport.
	void BlitTo(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h, bool linear_filter = false);
	void DownsampleTo(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h,
		GLint gamma_uniform, float gamma, GLint dest_origin_uniform,
		GLint source_visible_origin_uniform = -1, GLint source_visible_size_uniform = -1,
		int source_visible_x = 0, int source_visible_y = 0, int source_visible_w = 0, int source_visible_h = 0,
		int output_origin_x = 0, int output_origin_y = 0);

	//When called without MSAA, just binds m_name to the read slot.
	//When called with MSAA, will resolve to m_subname and bind that.
	void BindForRead();
	GLuint ColorTextureForRead();
	GLuint DepthTextureForRead();
	GLuint ColorTextureRaw() const;
	GLuint DepthTextureRaw() const;
	void ClearAll(bool transparent = false);

	GLuint Handle() const
	{
		return m_name;
	}

	uint32_t Width() const
	{
		return m_width;
	}

	uint32_t Height() const
	{
		return m_height;
	}

	uint32_t Samples() const
	{
		return m_samples;
	}

	uint32_t RequestedSamples() const
	{
		return m_requested_samples;
	}

	bool UsesMsaaRenderbufferStorage() const
	{
		return false; // all scene samples are texture-backed and queryable
	}
};

class ColorFramebuffer
{
	GLuint m_name = 0;
	GLuint m_colorname = 0;
	uint32_t m_width = 0;
	uint32_t m_height = 0;
	GLint m_internal_format = 0;

public:
	void Update(int width, int height, GLint internal_format, GLenum format, GLenum type);
	void Destroy();
	GLuint Handle() const
	{
		return m_name;
	}
	GLuint ColorTextureForRead() const
	{
		return m_colorname;
	}
	uint32_t Width() const
	{
		return m_width;
	}
	uint32_t Height() const
	{
		return m_height;
	}
};

struct SceneSurfaceResources
{
	// One opaque surface record: RG motion, B correspondence validity, A class;
	// integer identity shares its nearest-depth MSAA sample. Color coverage is
	// intentionally separate and is never interpreted as categorical metadata.
	ShaderProgram resolve_shader;
	GLuint velocity_texture = 0;
	GLuint resolved_texture = 0;
	GLuint resolve_framebuffer = 0;
	GLuint surface_framebuffer = 0;
	GLuint object_id_texture = 0;
	GLuint object_id_resolved_texture = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t samples = 0;
	uint32_t read_scale = 1;
	uint32_t ReadWidth() const { return width/read_scale; }
	uint32_t ReadHeight() const { return height/read_scale; }
	bool NeedsResolve() const { return samples >= 2 || read_scale > 1; }
	bool velocity_resolve_valid = false;
	bool object_id_resolve_valid = false;

	void Update(uint32_t width, uint32_t height, uint32_t msaa_samples, uint32_t resolve_scale = 1);
	void Destroy();
	void AttachToFramebuffer(GLuint framebuffer);
	void ClearAttached(GLuint framebuffer);
	void PrepareSurfaceTarget(GLuint depth_texture);
	void WriteStationaryRectangle(d3scene::Rect rectangle);
	void MarkDirty();
	void Resolve(GLuint source_framebuffer, GLuint output_depth = 0);
	GLuint TextureForRead(GLuint source_framebuffer);
	GLuint ObjectIdTextureForRead(GLuint source_framebuffer);
};

struct PostProtectionMaskResources
{
	// One normalized bloom-protection value per scene sample. AO classification
	// and motion identity live in SceneSurfaceResources, not unused RGBA lanes.
	GLuint mask_texture = 0;
	GLuint resolved_texture = 0;
	GLuint resolve_framebuffer = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t samples = 0;
	bool msaa_renderbuffer_storage = false;
	bool resolve_valid = false;

	void Update(uint32_t width, uint32_t height, uint32_t msaa_samples);
	void Destroy();
	void AttachToFramebuffer(GLuint framebuffer);
	void ClearAttached(GLuint framebuffer);
	void UseSceneDrawBuffers(GLuint framebuffer, bool include_motion_vectors = false,
		bool include_motion_object_ids = false);
	GLuint TextureForRead(GLuint source_framebuffer);
};

void GL_BindFramebufferTexture(GLuint texture, int unit, GLenum filter);
void GL_UnbindFramebufferTextures();
void GL_ConfigurePostMaskBlend();
void GL_DrawFramebufferQuad(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h);
void GL_DrawFramebufferQuadNoClear(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h);
void GL_VerifySceneSampleResolve();
int GL_GetSupportedMsaaSamples(int requested_samples);
//Lazy accessor for the framebuffer fullscreen-triangle VAO. Initialises it if
//needed. Use this when you need to draw a fullscreen triangle to a target you
//have already bound yourself (and do not want GL_DrawFramebufferQuad's clear).
GLuint GL_GetFramebufferVAO();

constexpr int NUM_BLOOM_FBOS = 16;
struct BloomResources
{
	ColorFramebuffer framebuffers[NUM_BLOOM_FBOS];
	ShaderProgram thresholdshader;
	ShaderProgram downsampleshader;
	ShaderProgram mergeshader;
	ShaderProgram compositeshader;
	GLint threshold_gamma = -1;
	GLint threshold_value = -1;
	GLint threshold_use_depth_mask = -1;
	GLint threshold_use_protection_mask = -1;
	GLint threshold_use_alpha_occlusion_mask = -1;
	GLint threshold_alpha_occlusion_mask_uv_origin = -1;
	GLint threshold_alpha_occlusion_mask_uv_scale = -1;
	GLint merge_spread = -1;
	GLint composite_gamma = -1, composite_dither = -1;
	GLint threshold_past_white = -1;
	float past_white = 0;   // what the finished picture's alpha tells of what shone past white, at one
	GLint threshold_shown_range = -1, composite_shown_range = -1;
	float shown_knee = 1, shown_most = 1;   // where the picture begins to close in on its brightest, and that, where it is past white
	GLint composite_intensity = -1;
	GLint composite_use_alpha_mask = -1;
	GLint composite_use_protection_mask = -1;
	GLint composite_uv_origin = -1;
	GLint composite_uv_scale = -1;
	GLint composite_scene_uv_origin = -1;
	GLint composite_scene_uv_scale = -1;

	void InitShaders();
	void DestroyShaders();
	void DestroyFramebuffers();
	ColorFramebuffer* Apply(Framebuffer* source, const renderer_preferred_state& pref_state,
		const rendering_state& render_state, float display_gamma, GLuint depth_texture, GLuint protection_mask_texture,
		GLuint alpha_occlusion_mask_texture = 0, float alpha_occlusion_mask_uv_origin_x = 0.0f,
		float alpha_occlusion_mask_uv_origin_y = 0.0f, float alpha_occlusion_mask_uv_scale_x = 1.0f,
		float alpha_occlusion_mask_uv_scale_y = 1.0f);
};

struct AOResult
{
	GLuint ao_texture = 0;
	bool debug_display = false;
	int debug_channel = 0;
};

// Explicit resolved opaque images and the surface records belonging to them.
// No live canvas state or optional camera reconstruction fallback enters AO.
struct AOInputs {
	GLuint depth = 0, surface_records = 0, object_ids = 0;
	int width = 0, height = 0, raster_width = 0, raster_height = 0, raster_scale = 1;
	d3scene::Rect viewport; // logical coordinates, bottom-left origin
	d3scene::ViewMatrices current, previous;
	bool previous_valid = false, moving = false, reset_history = false;
};

//Ambient occlusion. Produces depth-driven visibility and temporal history.
//Scene color is modified only by the explicit world-composition pass.
//Reconstructs view-space normals from the depth buffer (we have no normals G-buffer).
struct AOResources
{
	//Raw source depth resolved/downsampled to the AO working resolution.
	ColorFramebuffer ao_depth_framebuffer;
	//Framebuffer holding the AO result (RG16F: x=AO, y=depth).
	ColorFramebuffer ao_framebuffer;
	//Scratch used as ping-pong for the separable bilateral blur.
	ColorFramebuffer ao_blur_framebuffer;
	//Experimental depth-aware dual-filter blur (-scene-ao-dual-blur): reduced
	//images for the down chain [half, quarter] and the half-resolution up step.
	ColorFramebuffer ao_dual_down[2];
	ColorFramebuffer ao_dual_up;
	ShaderProgram dual_down_shader;
	ShaderProgram dual_up_shader;
	//Experimental reference-resolution hexagonal blur (-scene-ao-hex-blur).
	ShaderProgram hex_shader;
	ShaderProgram star5_shader;
	bool temporal_upsample_set = false;
	ShaderProgram hex_up_shader;
	//Ping-pong history for temporal AO (RGBA16F: x=AO, y=depth, z=history weight).
	ColorFramebuffer ao_history_framebuffers[2];
	int ao_history_index = 0;
	bool ao_history_valid = false;
	unsigned int ao_jitter_frame = 0;

	GLuint noise_texture = 0;

	ShaderProgram depth_shader;
	ShaderProgram blur_x_shader;
	ShaderProgram blur_y_shader;
	ShaderProgram temporal_shader;

	//Depth downsample/resolve shader uniforms.
	GLint depth_source = -1;
	GLint depth_source_ms = -1;
	GLint depth_ao_class = -1;
	GLint depth_has_ao_class = -1;
	GLint depth_ao_weight_is_direct = -1;
	GLint depth_samples = -1;
	GLint depth_input_screen_size = -1;
	GLint depth_ao_screen_size = -1;
	GLint depth_projection = -1;
	GLint depth_terrain_occlusion = -1;
	GLint depth_polyobject_occlusion = -1;
	GLint depth_mine_rock_occlusion = -1;
	GLint depth_mine_occlusion = -1;

	// Quality-keyed programs: generic fallback plus three retained patterns.
	struct SamplingProgram {
		ShaderProgram shader;
		int directions = -1, steps = -1;
		//AO shader uniforms.
		GLint ao_proj_info = -1;        //(2/proj[0], 2/proj[5], -1/proj[0], -1/proj[5])
		GLint ao_near_far = -1;         //(nearZ, farZ)
		GLint ao_radius = -1;           //world-space radius
		GLint ao_radius_pixels = -1;    //radius converted to half-screen-height pixels at depth 1
		GLint ao_max_radius_pixels = -1;
		GLint ao_neg_inv_radius2 = -1;  //-1/(r*r)
		GLint ao_angle_bias = -1;
		GLint ao_inv_screen_size = -1;  //1/width, 1/height
		GLint ao_working_inv_screen_size = -1;
		GLint ao_screen_size = -1;      //width, height
		GLint ao_noise_origin = -1;
		GLint ao_noise_jitter = -1;
		GLint ao_directions = -1;
		GLint ao_steps = -1;
		GLint ao_terrain_occlusion = -1;
		GLint ao_polyobject_occlusion = -1;
		GLint ao_mine_rock_occlusion = -1;
		GLint ao_mine_occlusion = -1;
	};
	SamplingProgram sampling_programs[4];
	unsigned next_sampling_program = 1;
	SamplingProgram& SelectSamplingProgram(int directions, int steps);

	//Blur shader uniforms (same for both x and y).
	GLint blur_x_delta = -1;
	GLint blur_x_sharpness = -1;
	GLint blur_x_radius = -1;
	GLint blur_y_delta = -1;
	GLint blur_y_sharpness = -1;
	GLint blur_y_radius = -1;

	//Temporal shader uniforms.
	GLint temporal_current_ao = -1;
	GLint temporal_history_ao = -1;
	GLint temporal_velocity_source = -1;
	GLint temporal_depth_source = -1;
	GLint temporal_object_id_source = -1;
	GLint temporal_history_valid = -1;
	GLint temporal_has_dynamic_velocity = -1;
	GLint temporal_has_static_reconstruction = -1;
	GLint temporal_history_blend = -1;
	GLint temporal_depth_reject = -1;
	GLint temporal_velocity_reject = -1;
	GLint temporal_source_size = -1;
	GLint temporal_velocity_uv_scale = -1;
	GLint temporal_current_projection = -1;
	GLint temporal_current_inverse_modelview = -1;
	GLint temporal_previous_view_projection = -1;


	//Apply (composite) shader uniforms.

	void InitShaders();
	void DestroyShaders();
	bool HasFramebuffers() const;
	void DestroyFramebuffers();
	void Destroy();
	// Produces occlusion/history products without modifying scene color.
	// Composition belongs exclusively to the scheduled world-light pass.
	AOResult Evaluate(const AOInputs&, const renderer_preferred_state&);
};

inline int RendererSupersamplingFactor(const renderer_preferred_state& state)
{
	if (state.supersampling_factor >= 4)
		return 4;
	if (state.supersampling_factor >= 2)
		return 2;
	return 1;
}

inline int RendererMsaaSamples(const renderer_preferred_state& state)
{
	if (state.msaa_samples >= 4)
		return 4;
	if (state.msaa_samples >= 2)
		return 2;
	return state.antialised ? 4 : 0;
}

#if defined(WIN32) && !defined(SDL3)
extern PFNWGLSWAPINTERVALEXTPROC dwglSwapIntervalEXT;
extern PFNWGLGETSWAPINTERVALEXTPROC dwglGetSwapIntervalEXT;
extern PFNWGLCREATECONTEXTATTRIBSARBPROC dwglCreateContextAttribsARB;
#endif
extern bool Already_loaded;

//A dumb bit of global state that needs to be fixed
void GL_InitFramebufferVAO();

void GL_DestroyFramebufferVAO();
