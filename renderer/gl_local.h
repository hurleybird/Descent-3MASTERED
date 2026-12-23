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
#pragma once

//can't figure out which one of these little jokers is including Windows.h.. (for reference when SDL3 is defined)
#define NOMINMAX
#ifdef SDL3
#include <SDL3/SDL_video.h>
#elif WIN32
#include <Windows.h>
#endif
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <vector>
#include "SceneGeometryAllocator.h"
#include <glad/gl.h>
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
#if defined(WIN32) && !defined(SDL3)
#include "wglext.h"
#endif
#define DD_ACCESS_RING //need direct access to some stuff
#include "application.h"
#include "3d.h"
#include "renderer.h"
#include "vecmat.h"
#include "bitmap.h"
#include "lightmap.h"
#include "mem.h"
#include "mono.h"
#include "pserror.h"
#include "SceneView.h"
#include "SceneDependencies.h"
#include "SceneGpuCache.h"
#include "SceneCompositing.h"
#include "SceneHistory.h"
#include "DisplayImage.h"
#include "gl_shared.h"
#include "IRenderer.h"
#include <unordered_map>

enum gl4_gpu_ao_mark
{
	GL4_GPU_AO_AFTER_SCENE_COLOR_COPY = 0,
	GL4_GPU_AO_AFTER_SCENE_DEPTH_COPY,
	GL4_GPU_AO_AFTER_DEPTH_REDUCE,
	GL4_GPU_AO_AFTER_GENERATE,
	GL4_GPU_AO_AFTER_BLUR_X,
	GL4_GPU_AO_AFTER_BLUR_Y,
	GL4_GPU_AO_AFTER_TEMPORAL,
	GL4_GPU_AO_AFTER_SUPPRESSION,
	GL4_GPU_AO_AFTER_COMPOSITE,
	GL4_GPU_AO_AFTER_DEFERRED_COMPOSITE,
	GL4_GPU_AO_AFTER_COMPOSITE_DEPTH_COPY,
};

void GL4PerfGpuAOMark(gl4_gpu_ao_mark mark);
void GL4BindFramebufferTracked(GLenum target, GLuint framebuffer);
void GL4DeleteFramebuffersTracked(GLsizei count, const GLuint* framebuffers);
bool GL4DrawFramebufferIs(GLuint framebuffer);

// All framebuffer mutations in the GL4 renderer pass through these wrappers.
// This keeps draw-target checks out of glGetIntegerv, which can force the
// driver to reconcile queued state hundreds of times per frame.
#undef glBindFramebuffer
#undef glDeleteFramebuffers
#define glBindFramebuffer(target, framebuffer) \
	GL4BindFramebufferTracked((target), (framebuffer))
#define glDeleteFramebuffers(count, framebuffers) \
	GL4DeleteFramebuffersTracked((count), (framebuffers))

struct color_array
{
	ubyte r, g, b, a;
};

// Ranges in the owned scene's GPU streams; not a public mesh-drawing API.
struct ElementRange
{
	uint32_t offset, count;
	ElementRange() : offset(0), count(0) {}
	ElementRange(uint32_t offset, uint32_t count) : offset(offset), count(count) {}
};

struct tex_array
{
	float s, t, w;
};

struct normal_array
{
	float x, y, z, w;
};

struct vec4_array
{
	float x, y, z, w;
};

struct gl_vertex
{
	vector vert;
	color_array color;
	tex_array tex_coord;
	tex_array tex_coord2;
	normal_array normal;
	vec4_array motion_world_position;
	vec4_array motion_previous_world_position;
	vec4_array field_specular_center[MAX_SPECULARS];
	vec4_array field_specular_color[MAX_SPECULARS];
};

static constexpr GLuint GL4_DRAW_BUFFER_SYNC_POINT_COUNT = 16;
namespace d3scene { struct TerrainBatch; }

constexpr int NUM_GL4_FBOS = 1;
class GL4Renderer : public IRenderer
{
	struct SceneMeshGpu {
		d3scene::AssetId id;
		GLuint vao = 0;
		d3scene::SceneGeometryAllocator::Allocation vertices;
		std::vector<ElementRange> polygons;
		GLuint material_indices = 0;
		std::vector<ElementRange> material_groups;
	};
	struct SceneGeometryPage { GLuint vao = 0, buffer = 0; };
	d3scene::SceneGeometryAllocator scene_geometry_allocator;
	std::vector<SceneGeometryPage> scene_geometry_pages;
	std::vector<SceneMeshGpu> scene_rooms;
	std::vector<std::vector<SceneMeshGpu>> scene_models;
	std::vector<std::vector<SceneMeshGpu>> scene_terrain;
	d3scene::SceneGpuCache<d3scene::MeshAsset,SceneMeshGpu> scene_meshes;
	void UploadSceneMesh(SceneMeshGpu&, d3scene::AssetId, const d3scene::MeshGeometry&, const d3scene::ModelPart* = nullptr);
	struct SceneVertex;
	void UploadSceneVertices(SceneMeshGpu&, d3scene::AssetId, const std::vector<SceneVertex>&);
	void UploadTerrainBatch(SceneMeshGpu&, d3scene::AssetId, const d3scene::TerrainBatch&);
	void ReleaseSceneMesh(SceneMeshGpu&);
	uint64_t scene_asset_lifetime = 0;
	struct SceneUniformLocations {
		GLint colortexture = -1;
		GLint planar_texture = -1;
		GLint lightmaptexture = -1;
		GLint scene_lights = -1;
		GLint scene_influences = -1;
		GLint instance_uvs = -1;
		GLint instance_positions = -1;
		GLint scene_reflections = -1;
		GLint specular_texture = -1;
		GLint scene_fog = -1;
		GLint fog_field_range = -1;
		GLint fog_ray_density = -1;
		GLint display_fog_active = -1;
		GLint display_fog_mapping = -1;
		GLint fog_field_color = -1;
		GLint fog_debug = -1;
		GLint dynamic_light_only = -1;
		GLint scene_shadow_softness = -1, scene_light_facing = -1, scene_light_faceted = -1, scene_lamps_off = -1, scene_light_response = -1, scene_lamps_kept = -1, scene_lamp_bounced = -1, scene_lamps_shared = -1, scene_mover_lamps = -1, scene_mover_grid = -1;
		GLint scene_range = -1;
		GLint scene_cockpit_low = -1, scene_cockpit_scale = -1, scene_cockpit_turn = -1, scene_cockpit_ambient = -1;
		GLint surface_prepass = -1;
		GLint scene_occlusion_enabled = -1;
		GLint scene_occlusion = -1;
		GLint scene_occlusion_intensity = -1;
		GLint scene_highlight_suppression = -1;
		GLint scene_highlight_gamma = -1;
		GLint scene_highlight_threshold = -1;
		GLint opaque_depth = -1;
		GLint depth_snapshot_origin = -1;
		GLint fragment_mapping = -1;
		GLint volume_mapping = -1, volume_edge_only = -1;
		GLint planar_projection = -1;
	};
	struct SceneProgram { ShaderProgram shader; SceneUniformLocations uniforms; };
	// shadows: 0 receives none, 1 receives shadows, 2 shadows and bounced light.
	static size_t SceneProgramIndex(size_t fog_mode,bool uniform_lights,bool unlit,bool layer,bool diffuse,int shadows,bool cockpit);
	SceneProgram& SceneRasterProgram(size_t fog_mode,bool uniform_lights,bool unlit,bool layer,bool diffuse = false,int shadows = 0,bool cockpit = false);
	void DestroyScenePrograms();
	// Light storage x fog mode x layer interface x lighting contract x shadow
	// reception, or the ship's own cockpit in place of that last. Level loading
	// prepares common combinations; the rest link on first use.
	std::array<SceneProgram,256> scene_programs;
	// The light on the ship's own cockpit (gl_scene_cockpit.cpp): what arrives
	// at a small grid of points about the pilot, worked out once a frame.
	static constexpr int SceneCockpitUnit = 30;
	struct SceneCockpitProgram { ShaderProgram shader;
		GLint lights = -1, count = -1, lamps_from = -1, body = -1, eye = -1, right = -1, up = -1, forward = -1, low = -1, span = -1, slice = -1,
			responds = -1, lamp_share = -1, softness = -1, movers = -1, grid = -1; };
	SceneCockpitProgram scene_cockpit_programs[2];  // without the light emitters' surroundings give back, and with it
	GLuint scene_cockpit_texture = 0, scene_cockpit_framebuffer = 0, scene_cockpit_draw_buffer = 0, scene_cockpit_array = 0;
	uint64_t scene_cockpit_lifetime = 0, scene_cockpit_sequence = UINT64_MAX;
	double scene_cockpit_time = 0;
	float scene_cockpit_indoors = 0;  // how far the lamps, and not the baked light, light it
	bool scene_cockpit_ready = false;
	static std::string SceneCockpitDefinitions();
	SceneCockpitProgram& PrepareSceneCockpitProgram(bool bounce);
	void UpdateSceneCockpit(const d3scene::Presentation&);
	void BindSceneCockpit();
	void SendSceneCockpit(const SceneUniformLocations&,const d3scene::Presentation&) const;
	void DestroySceneCockpit();
	// Shadow maps for a budget of the frame's dynamic emitters. One cube per
	// emitter, six array layers each, shared by every view of that frame.
	// The most emitters that may be given maps at once (-shadow-lights, which is 8 unless stated), and the most
	// that may also be given a bounce volume.
	static constexpr int SceneShadowLightCapacity = 64, SceneBounceLightCapacity = 8;
	// Each cube face is a perspective view from the emitter. Geometry nearer
	// than the near distance is not a caster: an emitter resting on, or a hair
	// inside, a wall must not be eclipsed by that wall. The field of view is
	// wider than a right angle by as much as a shadow's edge is wide, near
	// enough, so that all a point asks lies in the one face it is seen in.
	static constexpr float SceneShadowNear = .1f, SceneShadowSpread = 1.1f;
	// The widest a shadow's edge may be, and how far aside its casters are looked for: a tangent seen from the emitter.
	static constexpr float SceneShadowCone = .06f;
	// How much wider than the cone from a point to the emitter the one its casters are looked for in is.
	static constexpr float SceneShadowSlack = 2.f;
	static constexpr float SceneShadowSlopeBias = 3.f; // texels of a caster's depth slope: the receiver filter's reach
	struct SceneShadowSlot {
		d3scene::LightId id{};
		int light = -1;        // index in the prepared frame's emitter table
		float weight = 0;      // fades shadowing in/out when the budget changes hands
		bool used = false;
		bool drawn = false;    // this frame's map exists; drawn when a view first samples it
		bool bounced = false;  // its bounce volume holds this emitter's light from an earlier frame
		bool bounded = false;  // low and high hold the rooms and terrain the emitter reaches
		d3scene::Vec3 low{}, high{};
		// What each face's layer holds: a digest of where the emitter stood and
		// of every draw made into the face, in order. Zero when not known.
		std::array<uint64_t,6> held{};
		// A face's draws fall in two parts: the mine and terrain, which stay
		// as they are around an emitter that stays where it is, and the
		// models, some of which move. held_fixed is the digest of the first
		// part as the face's layer holds it; seen, each part of a model drawn
		// into the layer, in the order they were gathered: its runs' digest,
		// and the part of the layer it fell in.
		std::array<uint64_t,6> held_fixed{};
		struct Seen { uint64_t digest; int rect[4]; };
		std::array<std::vector<Seen>,6> seen;
	};
	std::array<SceneShadowSlot,SceneShadowLightCapacity> scene_shadow_slots{};
	std::vector<d3scene::LightId> scene_shadow_known_lights;
	// One value per emitter of the prepared frame, stored in its table record:
	// zero is unshadowed, otherwise slot+1 plus half the slot's weight.
	std::vector<float> scene_shadow_codes;
	int scene_lamps_from = 0;  // record of the first of the level's lamps, which close the frame's emitter table
	uint64_t scene_shadow_sequence = UINT64_MAX, scene_shadow_lifetime = 0, scene_shadow_state_lifetime = 0;
	double scene_shadow_time = 0;
	int scene_shadow_side = 0, scene_shadow_budget = 0;
	GLuint scene_shadow_texture = 0, scene_shadow_framebuffer = 0;
	// The same maps read as distances instead of comparisons, for finding how
	// far in front of a receiver its casters stand.
	GLuint scene_shadow_depth_sampler = 0;
	static constexpr int SceneShadowDepthUnit = 16;
	ShaderProgram scene_shadow_program;
	GLint scene_shadow_model = -1, scene_shadow_light = -1, scene_shadow_face = -1;
	// front: winding, in a shadow face, of the side that casts; zero when both sides do.
	// digest: of the draw itself, the asset its vertices are of and where it stands among it.
	// caster: for a model's draw, which of this emitter's casters it is of; a room's or the terrain's has none.
	struct SceneShadowBatch { GLuint vao; GLint first; GLsizei count; d3scene::Transform pose; unsigned faces; GLenum front; uint64_t digest;
		uint32_t caster = UINT32_MAX; };
	// The part of each face of one emitter's map that one part of a model falls in: left, bottom, right and top texels.
	struct SceneShadowCover { int rect[6][4]; };
	std::vector<SceneShadowCover> scene_shadow_covers;
	std::vector<SceneShadowBatch> scene_shadow_batches;
	// What a room, or one part of a model, draws into any emitter's map this
	// frame: its solid polygons, joined into runs where one follows another.
	struct SceneShadowRun { GLuint vao; GLint first; GLsizei count; GLenum front; uint64_t digest; };
	// The runs outlast the frame they were read out in for as long as what
	// they were read out of stays the same: the asset, where the card holds
	// its vertices, the published table of its surfaces, and, for a part of
	// a model, which part it is and whether its pose turns it inside out.
	struct SceneShadowRuns { uint64_t lifetime = 0, sequence = UINT64_MAX; d3scene::Transform pose{}; std::vector<SceneShadowRun> runs;
		d3scene::AssetId asset; d3scene::RoomSurfaces surfaces; GLuint vao = 0; uint64_t offset = 0; uint32_t part = UINT32_MAX;
		bool built = false, reversed = false, palette = false;
		uint64_t sum = 0; };  // of its runs' digests, this frame
	std::vector<SceneShadowRuns> scene_shadow_room_runs;
	// The rooms and terrain patches whose lists name each slot's emitter,
	// in the frame's own order, read out of those lists once a frame.
	std::array<std::vector<uint32_t>,SceneShadowLightCapacity> scene_shadow_reach_rooms, scene_shadow_reach_patches;
	uint64_t scene_shadow_reach_lifetime = 0, scene_shadow_reach_sequence = UINT64_MAX;
	std::vector<std::vector<SceneShadowRuns>> scene_shadow_model_runs;
	// Every model that may cast, set down once a frame apart from the scene's
	// own records, and the parts of those some emitter has come near. Each
	// emitter with a map goes over them all: going over the scene's records
	// themselves for every one of sixty-four was most of the gathering.
	// furnishing: part of the level's fixed furnishing. still: a part that neither turns nor swings on what it is fastened to.
	struct SceneShadowCaster { d3scene::Bounds bounds; uint32_t instance, owner; int32_t first; uint32_t count; bool has_owner, refused;
		bool furnishing = false, shut = false; };
	struct SceneShadowCasterPart { d3scene::Bounds bounds; uint32_t part; bool still = true; };
	std::vector<SceneShadowCaster> scene_shadow_casters;
	std::vector<SceneShadowCasterPart> scene_shadow_caster_parts;
	uint64_t scene_shadow_casters_lifetime = 0, scene_shadow_casters_sequence = UINT64_MAX;
	unsigned scene_shadow_faces_drawn = 0, scene_shadow_faces_kept = 0, scene_shadow_draws = 0;  // this frame's
	unsigned scene_shadow_faces_partial = 0;  // of those drawn: only where models lay
	uint64_t scene_shadow_vertices = 0, scene_shadow_texels = 0;  // handed over, and the area cleared for them
	bool SceneShadowsRequested() const;
	// Whether a surface keeps light from what is behind it. Many of the game's textures are marked as able to have
	// holes and have none: what a picture holds is looked at, once, and not how it is marked.
	bool SceneStopsLight(const d3scene::Presentation&,const d3scene::SurfaceBinding&);
	static float SceneImageOpen(const d3scene::ImageAsset&);  // how much of a picture is holes
	struct SceneImageHoles { d3scene::AssetId image; bool holes = false; };
	std::unordered_map<uint32_t,SceneImageHoles> scene_image_holes;  // by the number surfaces know a picture by
	float SceneShadowSoftness() const;
	float SceneLightFacing() const;
	void PrepareSceneShadows(const d3scene::Presentation&);
	void DrawSceneShadows(const d3scene::Presentation&);
	void RasterSceneShadow(const d3scene::Presentation&,int slot);
	void BindSceneShadows();
	void DestroySceneShadows();
	void PrepareSceneShadowProgram();
	void PrepareSceneMoverProgram();
	void PrepareSceneMoverCoverProgram();
	void PrepareVolumeComposite();
	static constexpr int SceneLampBouncePrograms = 5;
	// The level's lamps' light, worked out once and kept on the mine's own
	// surfaces (gl_scene_lamp_cache.cpp): sheets of patches, one to a face,
	// and a table that says where each face's patch lies.
	static constexpr int SceneLampCacheUnit = 20;   // the sheets; then the table; and three more while light is being added
	static constexpr int SceneLampDrawBinding = 11;
	struct SceneLampRun { GLint first; GLsizei count; GLenum front;
		bool operator==(const SceneLampRun& o) const { return first == o.first && count == o.count && front == o.front; } };
	// What of a room stops light, and since when: a wall blown out of it does so no more.
	struct SceneLampSolid { uint32_t born = 0; std::vector<SceneLampRun> runs; };
	struct SceneLampCacheRoom { d3scene::AssetId asset; uint32_t first = 0, count = 0; int layer_low = 0, layer_high = -1; bool laid = false;
		std::vector<SceneLampSolid> solids; unsigned changes = 0; };
	std::vector<SceneLampCacheRoom> scene_lamp_cache_rooms;  // by a room's number
	// A face's patch: its texels across and up with the spare all round, a corner of the face with the two
	// ways along its plane, how far the face lies along each, and texels to a unit.
	struct SceneLampPatch { uint32_t room, polygon; int width, height; d3scene::Vec3 origin, across, up;
		float low_u, low_v, wide, tall, scale_u, scale_v; };
	std::vector<SceneLampPatch> scene_lamp_patches;
	// The table: to a face, its patch's place in three records, and in a fourth the way from there to its place in the bounced light.
	static constexpr int SceneLampFaceRecords = 4;
	std::vector<float> scene_lamp_face_records;
	// By a lamp's own number: the lamp as it was when its light was added, the rooms it reached, and
	// whether its light is in the sheets (1) or has been taken out again because it went out (2).
	// stale: the level about it has changed since its light was worked out, as of the version it was baked at.
	struct SceneLampCacheLamp { d3scene::Light light; std::vector<int32_t> rooms; uint8_t state = 0; bool stale = false; uint32_t baked = 0; };
	std::vector<SceneLampCacheLamp> scene_lamp_cache_lamps;
	// The level's fixed furnishing as the kept light last saw it, in order of identity.
	// Each piece holds what it throws its shadow with, so that light it once stood in can be taken out as it was put in,
	// when the piece is gone: those that are gone wait in a list of their own until no lamp's light knows of them.
	struct SceneLampCastPart { GLuint vao = 0; uint32_t slot = 0, part = 0; d3scene::AssetId asset; d3scene::Transform pose; std::vector<SceneLampRun> runs; };
	struct SceneLampCacheScenery { uint64_t identity = 0, sum = 0; d3scene::Bounds bounds; bool rest = false; uint32_t born = 0, died = UINT32_MAX;
		bool read = false; std::vector<SceneLampCastPart> parts; };
	std::vector<SceneLampCacheScenery> scene_lamp_cache_scenery, scene_lamp_cache_departed;
	uint32_t scene_lamp_cache_version = 0;
	GLuint scene_lamp_cache_texture = 0, scene_lamp_faces_texture = 0, scene_lamp_faces_buffer = 0;
	GLuint scene_lamp_lights_texture = 0, scene_lamp_lights_buffer = 0, scene_lamp_draw_buffer = 0;
	GLuint scene_lamp_map_texture = 0, scene_lamp_stencil = 0, scene_lamp_framebuffers[2] = {0,0};
	int scene_lamp_cache_layers = 0, scene_lamp_cache_side = 0, scene_lamp_map_side = 0;
	uint64_t scene_lamp_cache_lifetime = 0, scene_lamp_cache_frame_lifetime = 0, scene_lamp_cache_sequence = UINT64_MAX, scene_lamp_cache_state = 0;
	bool scene_lamp_cache_ready = false, scene_lamp_cache_whole = false;  // whole: every lamp in reach is in it
	ShaderProgram scene_lamp_bake_program;
	struct { GLint record = -1, marking = -1, scale = -1, table = -1, sheet = -1, softness = -1, facing = -1, faceted = -1; } scene_lamp_uniforms;
	bool SceneLampCacheRequested() const;
	bool LayoutSceneLampCache(const d3scene::FrameData&);
	void PrepareSceneLampBakeProgram();
	void UpdateSceneLampCache(const d3scene::Presentation&);
	void BindSceneLampCache();
	uint32_t SceneLampCacheTable(int32_t room) const;
	void DestroySceneLampCache();
	// What the mine's surfaces give one another of that light, and what moves
	// takes of it (gl_scene_lamp_bounce.cpp).
	static constexpr int SceneLampBounceUnit = 29;   // the gathered light
	static constexpr int SceneLampBounceImage = 5;   // the same while it is written
	static constexpr int SceneLampBounceBodies = 256;  // moving things given bounced light of their own
	static constexpr int SceneLampBounceBatch = 64;
	static constexpr int SceneLampBounceDoors = 256;     // the first is none
	static constexpr int SceneLampBounceEmitters = 64;  // moving emitters asked in one room
	static std::string SceneShadowDisc(const std::string& name,int count,bool search);  // points of a unit disc, written out for a shader
	static constexpr int SceneLampBounceNear = 8;      // neighbours a point's light is evened out over
	struct SceneLampBounce {
		// By a room's number: its points, how many have their links, and whether what the lamps give it has changed.
		struct Room { uint32_t first = 0, count = 0, linked = 0; bool dirty = false;
			bool whole = false;   // every point of it has had its links; while they are followed anew the last ones serve
			int settle = 0;       // times its points are still to be gone over
			bool lit = false, active = false; };  // a moving emitter's light is on it; it, or a room near it, has light that moves
		std::vector<Room> rooms;
		std::vector<int32_t> order;   // room numbers, the nearest first
		struct Body { uint64_t identity = 0; bool seen = false, lit = false; };
		std::vector<Body> body_slots;
		std::vector<int32_t> body_of_instance;  // a moving thing's slot this frame, by its place among the frame's
		uint32_t points = 0, body_first = 0, turn = 0;
		int link_wait = 0, programs_made = 0;
		// A door by the number links name it by: how far open it stands, and is to stand.
		struct Door { uint64_t identity = 0; float open = 1, wanted = 1; };
		std::vector<Door> doors;
		// What is laid out aside, by a thread of its own, and taken up when it is done.
		struct Draft;
		std::shared_ptr<Draft> draft;
		std::future<void> drafting;
		std::shared_ptr<const std::vector<float>> walls;  // the triangles the rays meet, doors and all, as they were last sent
		size_t sweep_at = 0;
		bool laid = false, tried = false, fresh = false, ready = false;
		uint64_t sequence = UINT64_MAX;
		GLuint patch_buffer = 0, point_buffer = 0, node_buffer = 0, triangle_buffer = 0, link_buffer = 0, direct_buffer = 0, given_buffer = 0, raw_buffer = 0, emitted_buffer = 0;
		float apart = 0;  // between two points
		GLint link_apart = -1, gather_doors = -1, body_doors = -1;
		struct { GLint first = -1, count = -1, emitters = -1, emitter_count = -1, squared = -1, softness = -1, facing = -1; } emit_uniforms;
		GLuint texture = 0;
		ShaderProgram link, direct, gather, bodies, emit;
		struct { GLint first = -1, count = -1; } link_uniforms, direct_uniforms;
		struct { GLint first = -1, count = -1, linked = -1; } gather_uniforms;
		struct { GLint places = -1, count = -1, turn = -1, slots = -1; } body_uniforms;
		bool unlinked() const { for (const auto& room : rooms) if (room.linked < room.count) return true; return false; }
	} scene_lamp_bounce;
	bool SceneLampBounceRequested() const;
	int SceneLampBounceLinks() const;
	int SceneLampBounceBodyRays() const;
	bool ReadySceneLampBouncePrograms();
	void PrepareSceneLampBounceProgram(int which);
	void DraftSceneLampBounce(const d3scene::Presentation&,bool doors_alone);
	bool TakeUpSceneLampBounce(const d3scene::Presentation&);
	void UpdateSceneLampBounce(const d3scene::Presentation&);
	void BindSceneLampBounce();
	float SceneLampBounceBody(size_t instance) const;
	void DestroySceneLampBounce();
	static const char* SceneLightingSource();
	static std::string SceneLightGatherDefinitions(int search,int taps);  // what that text is told where light is gathered apart from drawing
	std::string SceneBounceDefinitions(float offset) const;
	static std::string SceneLightResponseDefinitions(); // how lamp-lit light is shown, wherever that source is compiled for shadows  // the text every program that works light out starts with
	// The shadows moving things throw of the lamps' light where that light is
	// kept (gl_scene_mover_shadows.cpp): a small map of each such thing for
	// each of the lamps that light it most, and a table that tells each
	// room's surfaces which lamps and things to ask.
	static constexpr int SceneMoverUnit = 25;  // the maps as comparisons; then as stored depth; then the table; then the cells
	static constexpr int SceneMoverCoverUnit = 31;  // how much of each patch of a map its thing covers
	static bool SceneMoverCoverRequested();
	static constexpr int SceneMoverGridX = 32, SceneMoverGridY = 24, SceneMoverGridZ = 32;  // cells about the watcher
	static constexpr int SceneMoverPairCapacity = 256;
	GLuint scene_mover_texture = 0, scene_mover_framebuffer = 0, scene_mover_depth_sampler = 0;
	GLuint scene_mover_table_texture = 0, scene_mover_table_buffer = 0, scene_mover_cell_texture = 0, scene_mover_cell_buffer = 0;
	float scene_mover_grid[4]{};  // the cells' low corner, and one over a cell's side
	int scene_mover_side = 0, scene_mover_layers = 0;  // a map's side, and how many maps to a row of the sheet
	uint64_t scene_mover_lifetime = 0, scene_mover_sequence = UINT64_MAX;
	bool scene_mover_ready = false;  // this frame has a table
	ShaderProgram scene_mover_program, scene_mover_cover_program;
	GLuint scene_mover_cover_texture = 0, scene_mover_cover_framebuffer = 0;
	struct { GLint model = -1, emitter = -1, across = -1, upward = -1, toward = -1; } scene_mover_uniforms;
	// A door that has been seen to stand shut, and how its parts stood then. The lamps' kept light holds its
	// shadow so from then on; whenever the door stands otherwise, what it lets through and what it hides are
	// made up for where the light is read. In order of identity; the place among this frame's models, if any.
	struct SceneDoorRest { uint64_t identity = 0, sum = 0; d3scene::Bounds bounds; std::vector<d3scene::Transform> poses; std::vector<uint8_t> cast;
		std::vector<d3scene::Bounds> boxes;  // the box about each part, as it stood
		uint32_t instance = UINT32_MAX; bool shut = false; };
	std::vector<SceneDoorRest> scene_door_rests;
	uint64_t scene_door_rests_lifetime = 0, scene_door_rests_sequence = UINT64_MAX;
	void UpdateSceneDoorRests(const d3scene::Presentation&);
	bool SceneMoverShadowsRequested() const;
	void UpdateSceneMoverShadows(const d3scene::Presentation&);
	void BindSceneMoverShadows();
	void DestroySceneMoverShadows();
	// One bounce of a shadowed emitter's light. Its maps show every surface it
	// lights; a coarse sample of those surfaces, each with the light it takes
	// and the area it stands for, is gathered into a volume of cells about the
	// emitter that the receiving shader reads once per pixel.
	int SceneBouncePoints() const;  // samples along a cube face's side
	int SceneBounceCells() const;   // cells along the volume's side
	static constexpr int SceneBounceUnit = 17;
	// Two volumes: what falls on faces turned along the axes, and against them.
	// Each is a flat sheet, its slices side by side, a band of rows to a slot.
	GLuint scene_bounce_looks[2]{}, scene_bounce_points[2]{}, scene_bounce_volume[2]{}, scene_bounce_framebuffers[4]{};
	// Each volume's low and high corners about its emitter: two layers a slot.
	GLuint scene_bounce_extents = 0;
	float scene_bounce_share = 1;  // of this frame's gathering in the volume; the rest stays from before
	ShaderProgram scene_bounce_point_program, scene_bounce_join_program, scene_bounce_volume_program;
	bool SceneBounceRequested() const;
	float SceneBounceAlbedo() const;
	void GatherSceneBounce(const d3scene::Presentation&,int slot);
	GLuint scene_light_buffer = 0, scene_light_texture = 0;
	GLuint scene_draw_buffer = 0;
    GLuint scene_view_buffer = 0;
	size_t scene_draw_record_bytes = 0;
	struct SceneDrawPacket { const d3scene::SurfaceBinding* binding; GLuint vao; ElementRange range; d3scene::MaterialPolicy policy; GLuint index_buffer = 0; ElementRange indices; GLint base_vertex = 0; d3scene::DrawAttribution attribution = d3scene::DrawAttribution::Other; };
	std::vector<SceneDrawPacket> scene_draw_packets;
	std::vector<float> scene_draw_records;
	std::vector<int32_t> scene_influence_records;
	GLuint scene_influence_buffer = 0, scene_influence_texture = 0;
	ElementRange scene_view_fog;
    std::vector<uint32_t> scene_view_fog_volumes;
	GLuint scene_uv_buffer = 0, scene_uv_texture = 0;
	GLuint scene_position_buffer = 0, scene_position_texture = 0;
	GLuint scene_reflection_buffer = 0, scene_reflection_texture = 0;
	struct SceneSurfaceRanges { ElementRange reflections, normals, field, lights, uv, texture_uv; };
	std::vector<SceneSurfaceRanges> scene_surface_ranges;
	struct SceneRoomBindings { d3scene::RoomSurfaces surfaces; std::vector<SceneSurfaceRanges> ranges; bool reusable = false; };
	std::vector<SceneRoomBindings> scene_room_bindings;
	struct ScenePartRanges {
		ElementRange positions;
        uint32_t light_table = 0; // offset+1; zero uses the draw's constant list
        d3scene::Transform previous_world;
        uint32_t motion_identity = 0;
        bool motion_valid = false;
    };
	std::vector<ScenePartRanges> scene_part_ranges;
	struct SceneReflectionRanges { ElementRange sources, normals, field; };
	std::unordered_map<uint64_t, SceneReflectionRanges> scene_reflection_assets;
	d3scene::RetainedDependencies<uint64_t> scene_reflection_dependencies;
	struct SceneFogGpu {
		GLuint buffer = 0, texture = 0;
		void Destroy();
	};
	d3scene::SceneGpuCache<d3scene::FogAsset,SceneFogGpu> scene_fog_assets;
	SceneFogGpu scene_empty_fog;
	GLuint scene_fog_nodes_texture = 0; // float view of the shared per-view influence stream
	struct FogFieldProgram { ShaderProgram shader; GLint range = -1, overflow_offset = -1; };
	enum class FogKernel { FullBins, CompactBins, Repair, Intervals };
	FogFieldProgram& FogProgram(bool scalar_field,bool half_field,FogKernel kernel);
	void PrepareFogTileProgram();
	void PrepareFogExecution();
	void BuildDisplayFog(GLuint depth_texture,const d3scene::Rect&,float near_z,float field_range,bool diagnostic);
	void RenderViewImage(const d3scene::PreparedViewImage&,GLint color_format);
	int prepared_fog_samples = -1;
	// Capture-only (-scene-gpu-steps <ms>): what each step of a scene takes on the card, read once it is known, never waited for.
	struct SceneGpuStep { const char* name; int frame; GLuint begin, end; };
	std::vector<SceneGpuStep> scene_gpu_steps;
	size_t scene_gpu_steps_read = 0;
	struct SceneGpuTimer {
		GL4Renderer* owner = nullptr; size_t number = 0;
		SceneGpuTimer(GL4Renderer& renderer,const char* name);
		~SceneGpuTimer();
	};
	// What the level's programs were last made for (LevelProgramFamily), and whether the level has fog.
	int prepared_level_family = -1;
	bool prepared_level_fog = false;
	size_t level_programs_drawn = 0;  // how many of the ways they are drawn in have been gone through; SIZE_MAX once all have
	GLuint scene_nowhere_buffer = 0;
	bool scene_lights_overflowed = false;
	int LevelProgramFamily() const;
	void LinkLevelPrograms(bool has_fog);
	void AskLevelPrograms(bool has_fog);
	// What the menu's lighting choices ask for is made ahead, a little to a frame, and a choice made before all of it is
	// there waits, with the world still lit as it was. What waits is in lighting_wanted.
	renderer_preferred_state lighting_wanted{};
	bool lighting_waits = false, lighting_programs_ready = false;
	// Lamps to come: once their programs are there, their light is worked out over some frames before any of it is shown.
	bool lighting_rehearses = false, lighting_rehearsed = false;
	int lighting_patience = 0;
	static bool LampsToCome(const renderer_preferred_state& from,const renderer_preferred_state& to) {
		return to.dynamic_shadows && to.lamp_lighting && to.lamp_cache && !(from.dynamic_shadows && from.lamp_lighting);
	}
	void RehearseLighting(const d3scene::Presentation& frame);
	void MakeSceneShadowMaps();
	std::atomic<bool> lamps_shown{false};
	static void CopyLighting(const renderer_preferred_state& from,renderer_preferred_state& to);
	bool ReadyLightingPrograms(const renderer_preferred_state& choice,int acts,bool awaited);
	void AdvanceLighting();
	bool LampsShown() const override { return lamps_shown; }
	std::array<FogFieldProgram,16> scene_fog_field_programs;
	GLuint scene_fog_field_texture = 0;
	GLuint scene_fog_intervals = 0;
	int scene_interval_width = 0, scene_interval_height = 0;
	GLuint display_fog_image = 0;
	int display_fog_width = 0, display_fog_height = 0;
	ShaderProgram display_fog_program;
	GLint display_fog_origin = -1, display_fog_near_range = -1;
	ShaderProgram scene_fog_tile_program;
	GLuint scene_fog_tile_buffer = 0;
	size_t scene_fog_tile_capacity = 0;
	uint32_t scene_fog_tile_words = 0, scene_fog_tile_max_stride = 0;
	GLenum scene_fog_field_format = GL_RGBA32F;
	int scene_fog_field_width = 0, scene_fog_field_height = 0, scene_fog_field_slices = 0;
	struct SceneDepthSnapshot {
		GLuint texture = 0, framebuffer = 0;
		int width = 0, height = 0;
		void Destroy();
	};
	std::map<std::pair<d3scene::ViewKind,uint64_t>,SceneDepthSnapshot> scene_depth_snapshots;
	std::array<bool,2> scene_readonly_depth_supported{}; // D32F, D32F/S8; context-owned
	ShaderProgram scene_volume_composite;
	GLuint scene_volume_sampler = 0;
	GLint scene_volume_rectangle = -1, scene_volume_extent = -1;
	GLint scene_volume_mapping = -1, scene_volume_edge = -1, scene_volume_depth_origin = -1;
	std::weak_ptr<const d3scene::Presentation> scene_frame_owner;
	std::vector<ElementRange> scene_mesh_position_ranges;
	void PrepareSceneViewTables(const d3scene::PreparedView&);
	void BindSceneTables();
	struct SceneImageGpu {
		d3scene::AssetId id;
		GLuint texture = 0;
		uint32_t width = 0, height = 0, levels = 0;
	};
	std::unordered_map<uint32_t,SceneImageGpu> scene_images;
	std::vector<uint8_t> scene_image_upload;
	struct SceneSamplerGpu { GLuint sampler = 0; float anisotropy = -1; };
	std::array<SceneSamplerGpu,8> scene_samplers;
	struct SceneViewImageGpu {
		Framebuffer buffer;
		Framebuffer reduced, reduction_scratch;
		uint32_t scale = 1;
		Framebuffer& Color() { return scale > 1 ? reduced : buffer; }
		void Destroy() { buffer.Destroy(); reduced.Destroy(); reduction_scratch.Destroy(); depth.Destroy(); }
		SceneDepthSnapshot depth;
		d3scene::ViewHistory history;
		d3scene::ViewMatrices matrices;
		uint64_t sequence = 0;
	};
	std::unordered_map<uint64_t,SceneViewImageGpu> scene_view_images;
	Framebuffer scene_display_backdrop;
	ShaderProgram scene_image_compositor;
	GLint scene_image_gamma = -1, scene_image_origin = -1, scene_image_encoded_overlay = -1;
	void BindSceneImage(const d3scene::ImageAsset&,int unit,bool wrap,bool baked,
		d3scene::TextureFilter filter = d3scene::TextureFilter::Default);
	void BindSceneSampler(int unit,bool wrap,bool filter,bool mip);
	void DestroySceneResources();
	void EnsureSceneLifetime(const d3scene::Presentation&);
	enum class SceneOutputRole { MainWorld, SceneLayer, Display, Image, ModalUI };
	// Non-owning raster attachment view. Color-only canvases do not acquire
	// world depth/MSAA storage merely to use the owned scene executor.
	struct SceneColorTarget {
		GLuint name; uint32_t width,height,samples;
		Framebuffer* depth_owner;
		SceneColorTarget(Framebuffer& source) : name(source.Handle()),width(source.Width()),height(source.Height()),
			samples(source.Samples()),depth_owner(&source) {}
		SceneColorTarget(ColorFramebuffer& source) : name(source.Handle()),width(source.Width()),height(source.Height()),
			samples(0),depth_owner(nullptr) {}
		GLuint Handle() const { return name; }
		uint32_t Width() const { return width; }
		uint32_t Height() const { return height; }
		uint32_t Samples() const { return samples; }
		void MarkColorDirty() const { if (depth_owner) depth_owner->MarkColorDirty(); }
		void MarkDepthDirty() const {
			if (!depth_owner) throw std::logic_error("Color-only target has no depth storage");
			depth_owner->MarkDepthDirty();
		}
		GLuint DepthTextureForRead() const {
			if (!depth_owner) throw std::logic_error("Color-only target has no depth storage");
			return depth_owner->DepthTextureForRead();
		}
	};
	struct SceneRasterTarget {
		SceneColorTarget framebuffer;
		d3scene::Rect raster;
		SceneOutputRole role;
		SceneDepthSnapshot& depth;
		d3scene::ViewHistory& history;
		d3scene::Rect coverage; // optional raster-space scissor, independent of projection
	};
	d3scene::VisibilityReport ExecuteSceneView(const d3scene::PreparedView&,const SceneRasterTarget&);
	//MAIN
	oeApplication* ParentApplication = nullptr;

	bool OpenGL_multitexture_state = false;
	bool OpenGL_packed_pixels = false;
	bool Fast_test_render = false;

	Framebuffer framebuffers[NUM_GL4_FBOS];
	Framebuffer resolved_framebuffer;
	Framebuffer downscale_framebuffer;
	// Depth shared by AO, motion and bloom; no redundant opaque color export.
	struct OpaqueSceneImages {
		DepthFramebuffer images;
		bool ready = false;
		void Destroy() { images.Destroy(); ready = false; }
	} opaque_scene;
	Framebuffer post_present_framebuffer;
	Framebuffer post_composite_framebuffer;
	Framebuffer motion_blur_framebuffer;
	ColorFramebuffer modal_ui_framebuffer;
	bool modal_ui_frame_active = false;
	int modal_ui_width = 0;
	int modal_ui_height = 0;
	int modal_ui_origin_x = 0;
	int modal_ui_origin_y = 0;
	bool modal_ui_apply_gamma = false;
	bool modal_ui_composite_pending = false;
	GLint modal_ui_destination_framebuffer = 0;
	GLint modal_ui_destination_read_framebuffer = 0;
	GLint modal_ui_destination_draw_buffer = GL_COLOR_ATTACHMENT0;
	GLint modal_ui_destination_viewport[4] = {};
	GLuint soft_particle_depth_texture = 0;
	SceneSurfaceResources surface_records;
	PostProtectionMaskResources post_protection_mask;

	static constexpr int FRAME_PACING_FENCE_COUNT = 4;
	GLsync frame_pacing_fences[FRAME_PACING_FENCE_COUNT] = {};
	int frame_pacing_fence_head = 0;
	int frame_pacing_fence_count = 0;
	int frame_pacing_queue_depth = 0;
	bool frame_pacing_telemetry_enabled = false;
	double frame_pacing_last_present_time = 0.0;
	double frame_pacing_latest_present_interval_ms = 0.0;
	double frame_pacing_latest_swap_call_ms = 0.0;
	double frame_pacing_latest_queue_wait_ms = 0.0;
	double frame_pacing_latest_limit_wait_ms = 0.0;
	double frame_pacing_present_deadline = 0.0;
	uint64_t frame_pacing_present_serial = 0;
	// Telemetry: the card's own clock says when each picture was done.
	struct PictureDone { GLuint query = 0; double controls = 0.0; uint64_t serial = 0; bool pending = false; };
	PictureDone pictures_done[8];
	double frame_controls_read = 0.0;
	double frame_last_done = 0.0;
	bool sync_limit_stale = true;
	double sync_limit = 0.0;
	double frame_card_clock_offset = 0.0;
	int frame_card_clock_age = 0;
	double frame_latest_controls_to_done_ms = 0.0;
	double frame_latest_done_interval_ms = 0.0;
	uint64_t frame_latest_done_serial = 0;
	void MarkPictureDone();
	void CollectPicturesDone();
	void SubmitFramePacingFence();
	void DestroyFramePacingFences();
	int framebuffer_current_draw = 0;
	int framebuffer_logical_width = 0;
	int framebuffer_logical_height = 0;
	int framebuffer_logical_offset_x = 0;
	int framebuffer_logical_offset_y = 0;
	d3scene::DisplayImagePublication display_image;
	int msaa_downshift_release_frames = 0;
	int msaa_forced_off_target_samples = 0;
	bool msaa_forced_off_scene_presented = false;
	renderer_preferred_state msaa_deferred_preferred_state = {};
	bool msaa_deferred_preferred_state_valid = false;
	bool msaa_deferred_apply_pending = false;
	bool framebuffer_state_snapshot_pending = false;

	unsigned int framebuffer_blit_x = 0, framebuffer_blit_y = 0, framebuffer_blit_w = 0, framebuffer_blit_h = 0;

	ShaderProgram blitshader;
	struct ImageReductionProgram {
		ShaderProgram shader;
		GLint gamma=-1, destination_origin=-1, source_origin=-1, source_size=-1, dither=-1;
	};
	std::array<ImageReductionProgram,4> image_reduction_programs;
	const ImageReductionProgram& BindImageReduction(float gamma,bool display_output=false);
	// The world's picture is kept as it was lit, past white, until it is whole;
	// then one pass brings every sample of it into range (gl_scene_shown.cpp).
	std::array<std::array<ShaderProgram,4>,2> scene_shown_programs;   // cut off at white or closing in on it, by samples
	bool scene_picture_open = false;           // whether this frame's lights were left unrounded
	static bool ScenePictureDeep();
	static std::string SceneShownDefinitions();
	void ShowScenePicture();
	float DisplayDither() const { return ScenePictureDeep() && !hdr.on ? 1.f/255.f : 0.f; }
	static float SceneShownKnee();
	std::array<std::array<GLint,4>,2> scene_shown_most;   // those programs' uniform for the brightest
	// A display that shows more than white (gl_hdr.cpp). The finished picture
	// then holds light above one, and is encoded for the window at the last.
	struct HdrOutput { bool on = false; float white = 0, peak = 0; } hdr;
	GLint display_format = GL_RGBA8;           // of the finished picture there is
	ColorFramebuffer hdr_window, hdr_picture;
	ShaderProgram hdr_encode, hdr_ordinary;
	GLint hdr_encode_screen = -1, hdr_ordinary_range = -1;
	void UpdateHdr();
	float ShownMost() const;
	GLuint PresentTarget();
	void ClearPresentTarget();
	void EncodeHdr();
	ColorFramebuffer* HdrPictureForReading();
	void CloseHdr();
	ShaderProgram fontshader;
	ShaderProgram motionvectordebugshader;
	ShaderProgram motionblurshader;
	ShaderProgram scene_ao_debug_shader;
	BloomResources bloom;
	AOResources ao;
	//Cached projection matrix and near/far for AO. Updated on every
	//UpdateCommon(depth=0) call so the AO pass uses the main world projection.
	float last_projection[16] = {};
	float last_nearz = 1.0f;
	float last_farz = 10000.f;
	bool cockpit_scene_frame_active = false;
	float presentation_gamma = 1.0f;
	d3scene::ImageMotion scene_motion, completed_scene_motion;
	float current_projection[16] = {};
	float current_view_projection[16] = {};
	float current_inverse_view_projection[16] = {};
	float current_inverse_modelview[16] = {};
	float previous_view_projection[16] = {};
	bool have_current_projection = false;
	bool have_current_view_projection = false;
	bool have_current_inverse_view_projection = false;
	bool have_current_inverse_modelview = false;
	bool have_previous_view_projection = false;
	//Temp shader to test the shader systems.
	ShaderProgram testshader;
	GLint blitshader_gamma = -1, blitshader_dither = -1;
	GLint blitshader_uv_origin = -1;
	GLint blitshader_uv_scale = -1;
	GLint fontshader_texture = -1;
	GLint motionvectordebug_velocity_source = -1;
	GLint motionvectordebug_depth_source = -1;
	GLint motionvectordebug_object_id_source = -1;
	GLint motionvectordebug_uv_origin = -1;
	GLint motionvectordebug_uv_scale = -1;
	GLint motionvectordebug_screen_size = -1;
	GLint motionvectordebug_current_projection = -1;
	GLint motionvectordebug_current_inverse_modelview = -1;
	GLint motionvectordebug_previous_view_projection = -1;
	GLint motionvectordebug_has_static_reconstruction = -1;
	GLint motionvectordebug_has_dynamic_velocity = -1;
	GLint motionblur_color_source = -1;
	GLint motionblur_velocity_source = -1;
	GLint motionblur_depth_source = -1;
	GLint motionblur_object_id_source = -1;
	GLint motionblur_velocity_uv_origin = -1;
	GLint motionblur_velocity_uv_scale = -1;
	GLint motionblur_strength = -1;
	GLint motionblur_legacy_object_strength = -1;
	GLint motionblur_center_suppression = -1;
	GLint motionblur_legacy_object_center_suppression = -1;
	GLint motionblur_sample_count = -1;
	GLint motionblur_current_projection = -1;
	GLint motionblur_current_inverse_modelview = -1;
	GLint motionblur_previous_view_projection = -1;
	GLint motionblur_has_static_reconstruction = -1;
	GLint motionblur_has_dynamic_velocity = -1;
	GLint motionblur_player_translation_delta = -1;
	GLfloat max_line_width = 1.0f;
	GLfloat max_point_size = 1.0f;

	int OpenGL_last_frame_polys_drawn = 0;
	int OpenGL_last_frame_verts_processed = 0;
	int OpenGL_last_uploaded = 0;

	//DRAW
	gl_vertex GL_vertices[100];
	std::vector<gl_vertex> font_batch_vertices[2];
	GLuint font_texture_array = 0;
	int font_texture_array_width = 0;
	int font_texture_array_height = 0;
	int font_texture_array_layers = 0;
	std::vector<int> font_texture_array_handles;

	float OpenGL_Alpha_factor = 1.0f;
	float Alpha_multiplier = 1.0f;

	int OpenGL_polys_drawn = 0;
	int OpenGL_verts_processed = 0;

	int Overlay_map = -1;
	int Bump_map = 0;
	int Bumpmap_ready = 0;
	ubyte Overlay_type = OT_NONE;

	bool OpenGL_blending_on = true;

	GLuint drawbuffer = 0;
	//The next committed vertex is where to start writing vertex data to the buffer
	GLuint nextcommittedvertex = 0;
	static constexpr int DRAW_SHADER_COUNT = 8;
	ShaderProgram drawshaders[DRAW_SHADER_COUNT];
	GLint drawshader_phong_enabled_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_light_direction_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_count_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_face_normal_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_positions_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_colors_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_radii_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_falloffs_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_directions_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_dot_ranges_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_dynamic_directional_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_per_pixel_specular_enabled_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_ao_suppression_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_bloom_suppression_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_texture_bloom_protection_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_texture_bloom_range_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_texture_bloom_opaque_coverage_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_ao_class_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_ao_weight_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_ao_capture_weight_mode_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_post_mask_blend_mode_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_fast_additive_bitmap_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_cockpit_backing_enabled_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_cockpit_backing_alpha_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_cockpit_backing_darkness_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_cockpit_scanlines_enabled_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_cockpit_scanline_strength_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_cockpit_scanline_spacing_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_cockpit_scanline_thickness_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_cockpit_scanline_phase_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_motion_vector_mode_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_motion_vector_current_view_projection_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_motion_vector_previous_view_projection_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_motion_vector_has_previous_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_motion_vector_payload_type_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_motion_vector_object_id_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_soft_particle_enabled_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_soft_particle_screen_size_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_soft_particle_depth_range_uniforms[DRAW_SHADER_COUNT] = {};
	GLint drawshader_fog_composite_mode_uniforms[DRAW_SHADER_COUNT] = {};
	int lastdrawshader = -1;
	bool legacy_draw_uniforms_dirty = true;
	float ao_suppression_draw_value = 0.0f;
	float bloom_suppression_draw_value = 0.0f;
	float texture_bloom_protection_draw_value = 0.0f;
	int ao_class_draw_value = 0;
	float ao_weight_draw_value = 1.0f;
	renderer_cockpit_backing_effect cockpit_backing_effect = {};
	bool post_mask_only_draw = false;
	bool post_protection_mask_dirty = false;
	bool post_protection_mask_cleared_this_frame = false;
	renderer_draw_call_category draw_call_category = RENDERER_DRAW_CALL_3D;
	bool depth_write_enabled = true;
	bool depth_snapshot_invalidation_enabled = true;
	vector per_pixel_light_direction = { 0, 0, -1 };
	vector per_pixel_dynamic_face_normal = { 0, 0, 1 };
	int per_pixel_dynamic_light_count = 0;
	GLfloat per_pixel_dynamic_positions[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS][3] = {};
	GLfloat per_pixel_dynamic_colors[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS][3] = {};
	GLfloat per_pixel_dynamic_radii[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS] = {};
	GLfloat per_pixel_dynamic_specular_positions[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS][3] = {};
	GLfloat per_pixel_dynamic_specular_radii[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS] = {};
	GLfloat per_pixel_dynamic_specular_scalars[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS] = {};
	GLfloat per_pixel_dynamic_falloffs[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS] = {};
	GLfloat per_pixel_dynamic_directions[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS][3] = {};
	GLfloat per_pixel_dynamic_dot_ranges[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS] = {};
	GLint per_pixel_dynamic_directional[RENDERER_MAX_PER_PIXEL_DYNAMIC_LIGHTS] = {};
	bool soft_particle_draw_enabled = false;
	float soft_particle_depth_range = 2.0f;
	bool soft_particle_depth_copy_valid = false;
	GLuint soft_particle_depth_source_framebuffer = 0;

	GLuint drawvao = 0;
	void* drawbuffermap = 0;
	GLuint drawbuffer_vertex_capacity = 0;
	GLsync drawbuffer_sync_points[GL4_DRAW_BUFFER_SYNC_POINT_COUNT] = {};
	GLuint drawbuffer_vertices_per_sync_point = 0;
	GLuint drawbuffer_used_sync_point = 0;
	GLuint drawbuffer_available_sync_point = GL4_DRAW_BUFFER_SYNC_POINT_COUNT;
	bool motion_object_active = false;
	bool motion_vectors_dirty = false;
	bool motion_vectors_capture_locked = false;
	int motion_vector_write_suppression_depth = 0;
	bool cockpit_motion_object_active = false;
	bool motion_object_force_capture = false;
	unsigned int motion_object_id = 0;
	float cockpit_previous_view_projection[16] = {};
	bool have_cockpit_previous_view_projection = false;

	//IMAGE

	ushort* OpenGL_bitmap_remap = nullptr;
	ushort* OpenGL_lightmap_remap = nullptr;
	ubyte* OpenGL_bitmap_states = nullptr;
	ubyte* OpenGL_lightmap_states = nullptr;

	unsigned int opengl_last_upload_res = 0;
	uint* opengl_Upload_data = nullptr;
	uint* opengl_Translate_table = nullptr;
	uint* opengl_4444_translate_table = nullptr;

	ushort* opengl_packed_Upload_data = nullptr;
	ushort* opengl_packed_Translate_table = nullptr;
	ushort* opengl_packed_4444_translate_table = nullptr;

	//Texture list
	GLuint texture_name_list[10000];
	int Cur_texture_object_num = 1;
	int Last_texel_unit_set = -1;

	int OpenGL_last_bound[4];
	int OpenGL_sets_this_frame[10];
	int OpenGL_uploads = 0;

	bool OpenGL_cache_initted = false;


	//SHADER
	GLuint commonbuffername = 0;
	GLuint legacycommonbuffername = 0;
	GLuint fogbuffername = 0;
	GLuint specularbuffername = 0;
	GLuint terrainfogbuffername = 0;
	int terrainfogcounter = 0;

	ShaderProgram* lastshaderprog = nullptr;

	//FRAMEBUFFER
	GLuint fbVAOName = 0;
	GLuint fbVBOName = 0;

	//INIT
	renderer_preferred_state OpenGL_preferred_state = { false, true, false, 32, 1.0, 0, 0, 0, 0, false, 1, 0, false, false, 0.75f, 0.75f, 0.75f, 1.0f, 150.0f, false, AO_RESOLUTION_HALF, 32, 6, 4.0f, 2.5f, 0.25f, 107, false, 0.9f, 0.03f, 128.0f, false, 0.5f, 0.5f, 0.5f, 1.0f, RENDERER_MOTION_VECTOR_OFF, false, 0.0f, false, 1.0f, 1.0f / 20.0f, 0.20f, 2.0f, 24, 1.5f, 1.0f, 0.0f, 0.0f, 0.0f, 9, 0.08f, 2.0f };
	rendering_state OpenGL_state = {};

	bool OpenGL_debugging_enabled = false;
	bool OpenGL_buffer_storage_enabled = false;
	float OpenGL_max_anisotropy = 1.0f;

#if defined(SDL3)
	SDL_GLContext GLContext = nullptr;
	SDL_Window* GLWindow = nullptr;
#elif defined(WIN32)
	//	Moved from DDGR library
	HWND hOpenGLWnd = nullptr;
	HDC hOpenGLDC = nullptr;
	HGLRC ResourceContext = nullptr;
#endif

	// The font characteristics
	float rend_FontRed[4], rend_FontBlue[4], rend_FontGreen[4], rend_FontAlpha[4];

	//if false, never, ever do anything with framebuffers while I try to get out of here.
	bool framebuffer_ok = false;
	int pipeline_warmup_next = 0;

private:
	//DRAW
	void UseDrawVAO();
	bool InitPersistentDrawBuffer(size_t size);
	void DestroyPersistentDrawBuffer();
	void ResetPersistentDrawBufferSyncs();
	void AddPersistentDrawBufferSyncsForOffset(GLuint offset);
	void WaitForPersistentDrawBufferSync(GLsync& sync);
	void EnsurePersistentDrawBufferSyncsWaitedForOffset(GLuint offset);
	int CopyVertices(int numvertices);
	int CopyVertices(const gl_vertex* vertices, int numvertices);
	void SetDrawDefaults();
	void SelectDrawShader(bool retained_setup = false);
	void SetBloomProtectionBitmap(int handle);
	bool CurrentDrawNeedsPostMask(bool include_ao_class) const;
	GLuint PrepareSoftParticleDepthTexture();
	void InvalidateSoftParticleDepthTexture();
	void BuildDrawVertex(gl_vertex& vert, const g3Point* pnt, float xscalar, float yscalar,
		ubyte fr, ubyte fg, ubyte fb);
	void FlushFontBatch();
	void FlushFontBatchVertices(int batch_index);
	bool FontBatchHasVertices() const;
	void ClearFontBatchVertices();
	void SetFontBatchFullscreenDrawState(GLint old_viewport[4]);
	void RestoreFontBatchDrawState(const GLint old_viewport[4]);
	int GetFontTextureLayer(int bm_handle);
	void UploadFontTextureLayer(int layer, int bm_handle);
	void DestroyFontBatchResources();
	bool SceneSurfaceConsumerActive() const;
	bool SceneSurfaceTargetEnabled() const;
	// Motion-only surface records come from the logical-resolution prepass
	// (as with occlusion) when world color is supersampled or multisampled.
	// Decided with the framebuffer allocation it describes.
	bool surface_motion_prepass = false;
	bool PixelMotionVectorModeEnabled() const;
	bool MotionVectorsFrozen() const;
	bool MotionVectorWritesEnabled() const;
	bool CurrentDrawWritesPixelMotionVectors() const;
	bool CurrentDrawWritesMotionObjectId() const;
	bool CurrentDrawIsLateCockpitPixelMotionVectorDraw() const;
	bool CurrentDrawUsesPixelMotionTarget() const;
	Framebuffer* ApplyPixelMotionBlur(Framebuffer* source,int supersampling_factor,
		float color_uv_x,float color_uv_y,float color_uv_w,float color_uv_h);
	void DrawMotionVectorDebugPreview(int supersampling_factor);
	void UseSceneDrawBuffers();
	void ExportOpaqueScene(bool prepass_ready);
	d3scene::ViewHistory scene_view_history;
	std::vector<d3scene::ViewPass> scene_view_passes;
	bool scene_temporal_reset = true;
	bool scene_sample_resolve_verified = false;
	// AO changes surface radiance, never fog/emissive radiance. This image stays
	// in lockstep with scene compositing instead of estimating it from color.

	// Turns on/off multitexture blending
	void SetMultitextureBlendMode(bool state);

	//INIT
	// Sets default states for our renderer
	void SetDefaults();
#ifdef SDL3
	int Setup(SDL_Window* window);
#elif WIN32
	int Setup(HDC glhdc);
#endif
	void ApplySwapInterval();
	void GetInformation();

	//IMAGES
	void InitImages();
	void FreeImages();
	int MakeTextureObject(int tn, bool wrap);
	int MakeBitmapCurrent(int handle, int map_type, int tn);
	void MakeWrapTypeCurrent(int handle, int map_type, int tn);
	void MakeFilterTypeCurrent(int handle, int map_type, int tn);
	int InitCache();
	void FreeCache();
	void FreeUploadBuffers();
	void SetUploadBufferSize(int width, int height);
	void TranslateBitmapToOpenGL(int texnum, int bm_handle, int map_type, int replace, int tn);

	bool CheckExtension(char* extName);
	void UpdateFramebuffer();
	void CloseFramebuffer();
	void SetViewport();
	void UpdateWindow();
	void RefreshViewSize();
	void UpdatePresentRect();
	void StartCockpitSceneFrame(int x1, int y1, int x2, int y2);
	bool ResolveCockpitLayerToPostComposite();
	void ClearPostPresentAlpha();
	void BlendLayerOverPostPresent(Framebuffer& layer,int x,int y,int width,int height);
	void CompositeWorldDisplay(Framebuffer* world_source,Framebuffer* color_source,ColorFramebuffer* bloom_output,
		GLuint protection_mask,float uv_x,float uv_y,float uv_w,float uv_h,float display_gamma);
	void CompositePendingModalUI();
	d3scene::ImageMip ReadDisplayImage();
	int SupersamplingFactor() const;
	int FramebufferWidth() const;
	int FramebufferHeight() const;
	d3scene::RasterMapping CompatibilityRasterMapping() const;
	int ScaledX(int x) const;
	int ScaledY(int y) const;
	int ScaledW(int w) const;
	int ScaledH(int h) const;
	void SetAlwaysAlpha(bool state);
	float GetAlphaMultiplier();

	//Shader
	void InitShaders();
	void WarmUpScenePipelines();
	void UpdateLegacyBlock(float* projection, float* modelview);

public:
	GL4Renderer();
	d3scene::VisibilityReport RenderSceneView(const d3scene::PreparedView&) override;
	void RenderForeground(const d3scene::Presentation&, const d3scene::ForegroundLayer&) override;
	void RenderViewImage(const d3scene::PreparedViewImage&) override;
	d3scene::ImageMip ReadViewImage(const d3scene::Presentation&, uint64_t image) override;

	//INITIALIZATION

	// Init our renderer, pass the application object also.
	int Init(oeApplication* app, renderer_preferred_state* pref_state) override;
	// de-init the renderer
	void Close() override;

	//STATE

	// Tells the software renderer whether or not to use mipping
	void SetMipState(sbyte) override;

	// Sets the fog state to TRUE or FALSE
	void SetFogState(sbyte on) override;

	// Sets the near and far plane of fog
	void SetFogBorders(float fog_near, float fog_far) override;

	// Sets the color for fill based primitives;
	void SetFlatColor(ddgr_color color) override;

	void SetTextureType(texture_type) override;

	// Sets the state of bilinear filtering for our textures
	void SetFiltering(sbyte state) override;

	// Sets the state of zbuffering to on or off
	void SetZBufferState(sbyte state) override;

	// Sets the near and far planes for z buffer
	void SetZValues(float nearz, float farz) override;

	// Sets a bitmap as an overlay to rendered on top of the next texture map
	void SetOverlayMap(int handle) override;

	// Sets the type of overlay operation
	void SetOverlayType(ubyte type) override;

	// Sets the color of fog
	void SetFogColor(ddgr_color fogcolor) override;

	// sets the alpha type
	void SetAlphaType(sbyte alphatype) override;

	// Sets the constant alpha value
	void SetAlphaValue(ubyte val) override;

	// Sets the overall alpha scale factor (all alpha values are scaled by this value)
	// usefull for motion blur effect
	void SetAlphaFactor(float val) override;

	// Returns the current Alpha factor
	float GetAlphaFactor() override;

	// Sets the wrap parameter
	void SetWrapType(wrap_type val) override;


	// Sets some global preferences for the renderer
	// Returns -1 if it had to use the default resolution/bitdepth
	int SetPreferredState(renderer_preferred_state* pref_state) override;
	int GetMaxAnisotropy() const override;

	// Sets the hardware bias level for coplanar polygons
	// This helps reduce z buffer artifaces
	void SetCoplanarPolygonOffset(float factor) override;

	void SetCullFace(bool state) override;

	// color model
	void SetColorModel(color_model) override;

	void SetLighting(light_state) override;
	void SetPerPixelLightingDirection(const vector *lightdir) override;
	void SetPerPixelDynamicLighting(const vector *face_normal, int count,
		const renderer_per_pixel_light *lights) override;

	// Adds a bias to each coordinates z value.  This is useful for making 2d bitmaps
	// get drawn without being clipped by the zbuffer
	void SetZBias(float z_bias) override;

	// Enables/disables writes the depth buffer
	void SetZBufferWriteMask(int state) override;

	// Gets a bumpmap ready for drawing, or turns off bumpmapping
	void SetBumpmapReadyState(int state, int map) override;

	void SetGammaValue(float val) override;

	//INFORMATION

	// returns rendering statistics for the frame
	void GetStatistics(tRendererStats* stats) override;

	// Fills in some variables so the 3d math routines know how to project
	void GetProjectionParameters(int* width, int* height) override;
	void GetProjectionScreenParameters(int& screenLX, int& screenTY, int& screenW, int& screenH) override;

	// Returns the aspect ratio of the physical screen
	float GetAspectRatio() override;

	// Fills in the passed in pointer with the current rendering state
	void GetRenderState(rendering_state* rstate) override;

	// Fills in the passed in pointer with the current rendering state
	// Uses legacy structure for compatibiltity with current DLLs.
	void DLLGetRenderState(DLLrendering_state* rstate) override;

	// Returns 1 if there is mid video memory, 2 if there is low vid memory, or 0 if there is large vid memory
	int LowVidMem() override;

	// Returns 1 if the renderer supports bumpmapping
	int SupportsBumpmapping() override;

	//IMAGES

	void UpdateBitmapTextureRegion(int handle, int x, int y, int width, int height) override;

	// Clears the texture cache
	void ResetCache() override;
	void RetireScene() override;
	void PrepareLevelPrograms(bool has_fog) override;
	void ThreadMakeCurrent(bool current) override;

	//DRAWING

	// Tells the renderer we're starting a frame.  Clear flags tells the renderer
	// what buffer (if any) to clear
	void StartFrame(int x1, int y1, int x2, int y2, int clear_flags = RF_CLEAR_ZBUFFER) override;

	// Tells the renderer the frame is over
	void EndFrame() override;

	void PerfGpuSceneMark(renderer_gpu_scene_mark mark) override;

	// Clears the display to a specified color
	void ClearScreen(ddgr_color color) override;

	// Clears the zbuffer
	void ClearZBuffer() override;

	// Given a handle to a bitmap and nv point vertices, draws a 3D polygon
	void DrawPolygon3D(int handle, g3Point** p, int nv, int map_type = MAP_TYPE_BITMAP) override;
	void DrawPolygon3DBatch(int handle, const renderer_poly_batch_item *items, int count,
		int map_type = MAP_TYPE_BITMAP) override;
	bool DrawWeatherQuadBatch(int handle, const renderer_weather_quad *items, int count,
		int map_type = MAP_TYPE_BITMAP) override;
	// Given a handle to a bitmap and nv point vertices, draws a 2D polygon
	void DrawPolygon2D(int handle, g3Point** p, int nv) override;

	void BeginMotionObject(int object_handle, int motion_object_flags = RENDERER_MOTION_OBJECT_DEFAULT) override;
	void EndMotionObject() override;
	void SuspendMotionVectorWrites() override;
	void ResumeMotionVectorWrites() override;
	void FillMotionVectorRegion(int object_handle) override;
	bool GetMotionVectorSample(const vector *current_world, const vector *previous_world,
		float *current_u, float *current_v, float *velocity_u, float *velocity_v) override;
	void SetAOSuppression(float value) override;
	void SetBloomSuppression(float value) override;
	void SetAOClass(int value) override;
	void SetPostMaskOnly(int state) override;
	void SetSoftParticleState(int state) override;
	void NotifyDepthBufferWrite() override;
	void SetDepthSnapshotInvalidation(bool enabled) override
	{
		depth_snapshot_invalidation_enabled = enabled;
	}
	void SetCockpitBackingEffect(const renderer_cockpit_backing_effect *effect) override;

	// Draws a scaled 2d bitmap to our buffer
	// NOTE: scripts are expecting the old prototype that has a zvalue (which is ignored) before color
	void DrawScaledBitmap(int x1, int y1, int x2, int y2, int bm, float u0, float v0, float u1, float v1, int color = -1, float* alphas = nullptr) override;

	void DrawScaledBitmapWithZ(int x1, int y1, int x2, int y2, int bm, float u0, float v0, float u1, float v1, float zval, int color, float* alphas = nullptr, const vector* world_position = nullptr) override;

	//	given a chunked bitmap, renders it.
	void DrawChunkedBitmap(chunked_bitmap* chunk, int x, int y, ubyte alpha) override;

	//	given a chunked bitmap, renders it.scaled
	void DrawScaledChunkedBitmap(chunked_bitmap* chunk, int x, int y, int neww, int newh, ubyte alpha) override;

	// Draws a simple bitmap at the specified x,y location
	void DrawSimpleBitmap(int bm_handle, int x, int y) override;

	// Fills a rectangle on the display
	void FillRect(ddgr_color color, int x1, int y1, int x2, int y2) override;

	// Sets a pixel on the display
	void SetPixel(ddgr_color color, int x, int y) override;

	// Sets a pixel on the display
	ddgr_color GetPixel(int x, int y) override;

	// Sets the argb characteristics of the font characters.  color1 is the upper left and proceeds clockwise
	void SetCharacterParameters(ddgr_color color1, ddgr_color color2, ddgr_color color3, ddgr_color color4) override;

	// Sets up a font character to draw.  We draw our fonts as pieces of textures
	void DrawFontCharacter(int bm_handle, int x1, int y1, int x2, int y2, float u, float v, float w, float h) override;
	void FlushTextLayer() override;

	// Draws a line
	void DrawLine(int x1, int y1, int x2, int y2) override;

	//	Draws spheres
	void FillCircle(ddgr_color col, int x, int y, int rad) override;

	//	draws circles
	void DrawCircle(int x, int y, int rad) override;

	// Flips the surface
	void Flip() override;
	void ConfigureFramePacing(int max_frames_in_flight, bool telemetry_enabled) override;
	bool SchedulePresent(double interval_seconds) override;
	double WaitForFramePacing() override;
	void NoteControlsRead(double when) override;
	double GetSyncLimit() override;
	void GetFramePacingInfo(renderer_frame_pacing_info* info) override;
	void GetVrrInfo(renderer_vrr_info* info) override;
	bool BeginPostPresentFrame() override;
	bool BeginDisplayFrame(int width,int height) override;
	bool GetDisplayImageExtent(int& width,int& height) const override;
	bool IsPostPresentFramePending() const override;
	void StartPostPresentFrame(int x1, int y1, int x2, int y2, int clear_flags = RF_CLEAR_ZBUFFER) override;
	void EndPostPresentFrame() override;
	bool BeginCockpitFrame() override;
	void EndCockpitFrame() override;
	bool BeginModalUIFrame(int reference_height) override;
	void EndModalUIFrame() override;
	void MapModalUIInput(int* x, int* y) override;
	void SetModalUIGamma(bool enabled) override;

	// Draws a line using the states of the renderer
	void DrawSpecialLine(g3Point* p0, g3Point* p1) override;
	void DrawSpecialLineBatch(const renderer_line_batch_item *items, int count) override;

	//OTHER TRANSFERS

	// Takes a screenshot of the current frame and puts it into the handle passed
	void Screenshot(int bm_handle) override;
	int SaveScreenshotPNG(const char* filename, int output_scale = 1) override;

	//NEW STATE

	void UpdateCommon(float* projection, float* modelview, int depth = 0) override;
	void SetCommonDepth(int depth) override;

	//Gets a handle to a shader by name
	uint32_t GetPipelineByName(const char* name) override;

	//Given a handle from rend_GetShaderByName, binds that particular pipeline object
	void BindPipeline(uint32_t handle) override;

	//Updates specular components
	void UpdateSpecular(SpecularBlock* specularstate) override;

	//Updates brightness/fog components
	void UpdateFogBrightness(RoomBlock* roomstate, int numrooms) override;
	void SetCurrentRoomNum(int roomblocknum) override;
	void UpdateTerrainFog(float color[4], float start, float end) override;

	//These are temporary, used to test shader code.
	//Use the test shader.
	void UseShaderTest() override;

	//Revert to non-shader rendering
	void EndShaderTest() override;

	void BindBitmap(int handle) override;
	void BindLightmap(int handle) override;

	void RestoreLegacy() override;

	void GetScreenSize(int& screen_width, int& screen_height) override;
	double GetDisplayRefreshRate() override;

	void ClearBoundTextures() override;
};

#define GL_DEBUG

#define GET_WRAP_STATE(x)	((x>>2) & 0x03)
#define GET_MIP_STATE(x)	((x>>1) & 0x01);
#define GET_FILTER_STATE(x)	(x & 0x01)
#define GET_ANISOTROPY_STATE(x) ((x>>4) & 0x07)

#define SET_WRAP_STATE(x,s) {x&=0xF3; x|=(s<<2);}
#define SET_MIP_STATE(x,s) {x&=0xFD; x|=(s<<1);}
#define SET_FILTER_STATE(x,s) {x&=0xFE; x|=(s);}
#define SET_ANISOTROPY_STATE(x,s) {x&=0x8F; x|=((s)<<4);}
