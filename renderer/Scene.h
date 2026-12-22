// Descent 3MASTERED - GPL-3.0-or-later
#pragma once
#include "SceneLookup.h"
#include "../lib/ImmutablePixels.h"

// The scene boundary deliberately has no game, OpenGL, g3, or renderer-state
// dependencies. Owned values cross it; pointers into the simulation do not.
#include <cstdint>
#include <memory>
#include <vector>
#include <utility>
#include <array>
#include <unordered_map>
#include <stdexcept>
#include <initializer_list>

struct ModelAnimation;
namespace d3scene {

struct Vec2 { float x = 0, y = 0; };
struct Vec3 { float x = 0, y = 0, z = 0; };
struct ViewDeformation { Vec3 displacement; uint32_t seed = 0; };
struct ViewDeformationResponse { float vertices = 1, translation = 0; };
inline bool operator==(const ViewDeformation& a,const ViewDeformation& b) {
    return a.displacement.x == b.displacement.x && a.displacement.y == b.displacement.y &&
        a.displacement.z == b.displacement.z && a.seed == b.seed;
}
inline bool operator!=(const ViewDeformation& a,const ViewDeformation& b) { return !(a == b); }
struct Plane { Vec3 normal; float constant = 0; };
struct Transform {
    Vec3 position;
    Vec3 right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, 1};
};
struct Bounds { Vec3 minimum, maximum; };
Vec3 transformPoint(const Transform&, Vec3);
Vec3 transformDirection(const Transform&, Vec3);
Transform compose(const Transform& parent, const Transform& local);
Bounds transformBounds(const Transform&,const Bounds&);

struct AssetId {
    uint64_t lifetime = 0;
    uint64_t revision = 0;
    uint32_t slot = 0;
};
bool operator==(AssetId a, AssetId b);
bool operator!=(AssetId a, AssetId b);

// Authored polygon topology is retained, not recovered from camera-clipped
// triangles. Triangulation and GPU buffers belong to the renderer.
struct MeshCorner {
    uint32_t vertex = 0;
    float u = 0, v = 0, light_u = 0, light_v = 0;
    uint8_t alpha = 255;
};
struct MeshPolygon {
    Vec3 normal;
    std::vector<MeshCorner> corners;
    bool bounds_volume = true; // room shell, not non-shell detail or floating trigger sheets
};
struct MeshGeometry {
    std::vector<Vec3> vertices;
    std::vector<Vec3> vertex_normals; // empty means authored flat polygon normals
    std::vector<Vec3> vertex_colors; // empty means white; explicit authored Gouraud color
    std::vector<Vec2> raster_offsets; // optional raster-pixel offsets for batched background markers
    std::vector<MeshPolygon> polygons;
    // Which way each corner is taken to face for the angle a dynamic light
    // meets it at: one per corner, polygon after polygon. A rounded surface
    // built of flat faces carries directions that turn across each face, so
    // its light does not step at their edges. Empty means the corner's
    // vertex normal, or its polygon's.
    std::vector<Vec3> shading_normals;
};
bool operator==(const MeshGeometry& a, const MeshGeometry& b);
class MeshAsset final {
public:
    AssetId id() const { return id_; }
    const MeshGeometry& geometry() const { return geometry_; }
    bool hasVertexAlpha() const { return vertex_alpha_; }
private:
    friend class SceneAssets;
    MeshAsset(AssetId id,MeshGeometry geometry);
    AssetId id_;
    MeshGeometry geometry_;
    bool vertex_alpha_ = false;
};
using MeshAssetRef = std::shared_ptr<const MeshAsset>;

struct VolumeGrid {
    Vec3 origin;
    uint32_t width = 0, height = 0, depth = 0;
    float spacing = 10;
    std::vector<uint8_t> colors;
};
bool operator==(const VolumeGrid&,const VolumeGrid&);

class RoomAsset final {
public:
    AssetId id() const { return id_; }
    const MeshGeometry& geometry() const { return geometry_; }
    const VolumeGrid& volume() const { return volume_; }
    const Bounds& bounds() const { return bounds_; }
private:
    friend class SceneAssets;
    RoomAsset(AssetId id, MeshGeometry geometry, VolumeGrid volume);
    AssetId id_;
    MeshGeometry geometry_;
    VolumeGrid volume_;
    Bounds bounds_;
};
using RoomAssetRef = std::shared_ptr<const RoomAsset>;

struct ModelPart {
    MeshGeometry geometry;
    std::vector<int32_t> polygon_materials;
    std::vector<Vec3> polygon_colors;
    int32_t parent = -1;
    Vec3 offset;
    uint32_t authored_flags = 0;
    // Compiled once with the model. Equivalent face appearances share one
    // instance record; geometry and per-face lighting remain independent.
    std::vector<uint32_t> surface_for_polygon, surface_polygons;
    std::vector<std::vector<uint32_t>> surface_groups; // authored face order within each material
    Bounds local_bounds;
    float motion_radius = 0; // conservative root-space radius across all animation tracks
    bool hierarchy_hidden = false; // authored traversal exclusion, compiled with the asset
};
struct ModelGeometry {
    std::shared_ptr<const ModelAnimation> animation;
    std::vector<ModelPart> parts;
    std::vector<int32_t> textures;
    // Compiled local-to-model transforms for an unanimated rest pose. Empty
    // means evaluation is required (e.g. an autonomous rotating submodel).
    std::vector<Transform> rest_pose;
    bool pose_uses_clock = false;
};
bool operator==(const ModelGeometry&, const ModelGeometry&);
class ModelAsset final {
public:
    AssetId id() const { return id_; }
    const ModelGeometry& geometry() const { return geometry_; }
    bool hasViewAttachments() const { return !view_attachments_.empty(); }
    const std::vector<uint32_t>& viewAttachments() const { return view_attachments_; }
private:
    friend class SceneAssets;
    ModelAsset(AssetId id, ModelGeometry geometry);
    AssetId id_;
    ModelGeometry geometry_;
    // Authored candidates in part order; instance masks/custom policy remain
    // dynamic. Ordinary material parts need no per-instance attachment walk.
    std::vector<uint32_t> view_attachments_;
};
using ModelAssetRef = std::shared_ptr<const ModelAsset>;

enum class ImageFormat : uint8_t { ARGB1555, ARGB4444, RGBA8 };
struct ImageMip {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> pixels;
};
struct ImageExtent { uint32_t width = 0, height = 0; };
struct ImageSource;
class ImageAsset final {
    struct ConstructionKey {};
public:
    // Only the publishing owner can supply the key. Public construction lets
    // make_shared allocate the immutable value and its ownership block together.
    ImageAsset(ConstructionKey,AssetId,const ImageSource&);
    AssetId id() const { return id_; }
    ImageFormat format() const { return format_; }
    // Layout inspection never evaluates pixels. Each pixel payload has one
    // owner: this asset for copied data, or the retained immutable recipe.
    size_t mipCount() const { return mip_count_; }
    ImageExtent extent(size_t level) const {
        if (level >= mip_count_) throw std::out_of_range("Image mip index outside asset");
        return {(std::max)(1u,base_extent_.width >> level),(std::max)(1u,base_extent_.height >> level)};
    }
    const std::vector<uint8_t>& pixels(size_t level) const;
    uint32_t generatedLevels() const { return generated_levels_; }
    uint32_t paddedExtent() const { return padded_extent_; }
private:
    friend class SceneAssets;
    AssetId id_;
    ImageFormat format_;
    // Publication validates a contiguous halving chain. Its dimensions are
    // completely specified by this base extent and count, not a heap table.
    ImageExtent base_extent_;
    uint32_t mip_count_ = 0;
    std::vector<std::vector<uint8_t>> pixels_;
    ImmutablePixelsRef deferred_;
    uint32_t generated_levels_ = 0;
    uint32_t padded_extent_ = 0;
};
using ImageAssetRef = std::shared_ptr<const ImageAsset>;
// Authored reflection anchors are baked appearance data, not dynamic emitters.
// Positions and optional corner normals are world-space for room surfaces.
struct ReflectionSource { Vec3 position, color; };
// Baked reflected lobes are not point lights: each virtual center encodes a
// reflected direction at its corner. Never reflect it a second time.
struct ReflectionCorner {
    std::array<ReflectionSource,4> lobes{};
    Vec3 baked_modulation{1,1,1};
};
struct ReflectionData {
    std::vector<ReflectionSource> sources;
    std::vector<Vec3> corner_normals;
    std::vector<ReflectionCorner> field_corners;
};
class ReflectionAsset final {
public:
    AssetId id() const { return id_; }
    const ReflectionData& data() const { return data_; }
private:
    friend class SceneAssets;
    ReflectionAsset(AssetId id,ReflectionData data) : id_(id),data_(std::move(data)) {}
    AssetId id_;
    ReflectionData data_;
};
using ReflectionAssetRef = std::shared_ptr<const ReflectionAsset>;
struct TerrainGrid;
class TerrainAsset;
using TerrainAssetRef = std::shared_ptr<const TerrainAsset>;
struct TerrainOcclusionData;
class TerrainOcclusionAsset;
using TerrainOcclusionRef = std::shared_ptr<const TerrainOcclusionAsset>;
class FogAsset;
struct RoomState;
using FogAssetRef = std::shared_ptr<const FogAsset>;

// Immutable revisions keep already-published frames alive across level unload,
// slot reuse, and geometry changes. Reset never invalidates an existing frame.
template<class T> class SceneCache;
class SceneAssets final {
public:
    SceneAssets();
    SceneAssets(const SceneAssets&) = delete;
    SceneAssets& operator=(const SceneAssets&) = delete;
    void reset();
    RoomAssetRef room(uint32_t slot) const;
    RoomAssetRef publishRoom(uint32_t slot, MeshGeometry geometry, VolumeGrid volume = {});
    void removeRoom(uint32_t slot);
    ModelAssetRef model(uint32_t slot) const;
    ModelAssetRef publishModel(uint32_t slot, ModelGeometry geometry);
    void removeModel(uint32_t slot);
    ImageAssetRef image(uint32_t slot) const;
    ImageAssetRef image(uint32_t slot,uint64_t content_revision) const;
    ImageAssetRef publishImage(uint32_t slot,const ImageSource&);
    ReflectionAssetRef publishReflection(uint32_t slot,ReflectionData);
    TerrainAssetRef terrain() const { return terrain_; }
    TerrainAssetRef publishTerrain(const TerrainGrid&);
    TerrainOcclusionRef terrainOcclusion() const { return terrain_occlusion_; }
    TerrainOcclusionRef publishTerrainOcclusion(const TerrainOcclusionData&);
    MeshAssetRef publishMesh(uint32_t,MeshGeometry);
    // Allocation-owned topology (fragments, generated authored pieces). It is
    // retained by its producer and published frames, not a scene-global slot.
    MeshAssetRef createMesh(MeshGeometry);
    // Canonical topology belongs to the scene lifetime, not to each sprite or
    // text run. Slots 2, 9..12 and 258..384 are reserved for these primitives.
    MeshAssetRef quadMesh(uint32_t count = 1);
    MeshAssetRef fadingStrokeMesh();
    MeshAssetRef strokeMesh();
    MeshAssetRef radialDiskMesh();
    MeshAssetRef gradientQuadMesh();
    FogAssetRef publishFog(const std::vector<RoomState>&);
    uint64_t lifetime() const { return lifetime_; }
    size_t retainedProducerStates() const { return producer_states_.size(); }
private:
    template<class T> friend class SceneCache;
    void retainProducerState(uint64_t lifetime,std::shared_ptr<void> state);
    uint64_t lifetime_ = 0;
    uint64_t revision_ = 0;
    std::vector<RoomAssetRef> rooms_;
    std::vector<ModelAssetRef> models_;
    std::vector<ImageAssetRef> images_;
    std::vector<uint64_t> image_source_revisions_;
    // Reflection identities span authored faces, compiled fields and shared
    // environment sources. Storage must scale with live assets, not max ID.
    std::unordered_map<uint32_t,ReflectionAssetRef> reflections_;
    TerrainAssetRef terrain_;
    TerrainOcclusionRef terrain_occlusion_;
    std::vector<MeshAssetRef> meshes_;
    std::array<MeshAssetRef,128> quad_meshes_{};
    MeshAssetRef fading_stroke_mesh_;
    MeshAssetRef stroke_mesh_, radial_disk_mesh_, gradient_quad_mesh_;
    FogAssetRef fog_;
    // Publisher-side cache data only, never deferred gameplay callbacks. Weak
    // cache handles cannot extend the scene; held producer borrows may finish.
    std::vector<std::shared_ptr<void>> producer_states_;
};

enum class RenderLayer : uint8_t { Background, World };
enum class BlendMode : uint8_t { Solid, Alpha, Additive, Multiply, PremultipliedAlpha };
enum class DepthMode : uint8_t { Automatic, ReadWrite, ReadOnly, Disabled };
enum class TextureAlpha : uint8_t { Ignore, Cutout, Continuous };
enum class TextureFilter : uint8_t { Default, Nearest, Linear };
enum class OcclusionClass : uint8_t { Default, Terrain, Model, MineRock, Mine };
struct MaterialPolicy {
    uint64_t planar_slot = 0; // compiled layered reflection; alpha belongs to its surface film
    bool planar_glow = false; // the film adds its light to the reflection instead of covering it
    RenderLayer layer = RenderLayer::World;
    BlendMode blend = BlendMode::Solid;
    DepthMode depth = DepthMode::ReadWrite; // fully resolved; never Automatic
    TextureAlpha texture_alpha = TextureAlpha::Ignore;
    bool medium_transport = true;
    float alpha_cutoff = .01f;
    bool blended() const { return blend != BlendMode::Solid; }
    bool testsDepth() const { return depth != DepthMode::Disabled; }
    bool writesDepth() const { return depth == DepthMode::ReadWrite; }
    bool writesSolidDepth() const { return writesDepth() && !blended(); }
    bool requiresLatePass() const { return !writesSolidDepth(); }
    bool allowsBehind() const { return !planar_slot && (blended() || texture_alpha != TextureAlpha::Ignore); }
};
// These are authoring bindings, not alternate material implementations. The
// material compiler must resolve them before execution is enabled.
struct SurfaceBinding {
    // Assigned at publication; stable within this immutable presentation.
    uint32_t compiled_index = 0;
    MaterialPolicy material; // compiled by publication, shared by all consumers
    OcclusionClass occlusion_class = OcclusionClass::Default;
    ReflectionAssetRef reflection;
    // Authored specular response, independent of draw ordering and mutable
    // game texture tables. Zero strength disables this lobe.
    float specular_strength = 0, specular_exponent = 6;
    float specular_lightmap_mix = 0, specular_alpha_strength = 1;
    float static_specular_strength = 1;
    int specular_bitmap = -1;
    uint32_t specular_image = 0; // stable resource binding; zero means no image
    int32_t color_texture = -1, specular_texture = -1; // authored image-sequence sources
    Vec2 scroll_period; // seconds per UV repeat; zero disables that axis
    float authored_alpha = 1; // pre-texture alpha, retained for format-policy changes
    RenderLayer layer = RenderLayer::World;
    bool unlit = false, two_sided = false;
    // Canvas/foreground radiance is already composed. It does not travel
    // through the published world's participating medium a second time.
    bool medium_transport = true;
    BlendMode blend = BlendMode::Solid; // non-solid modes explicitly request compositing
    DepthMode depth = DepthMode::Automatic;
    int32_t composition_order = 0; // only consulted by explicit compositing views
    // Optional repeating horizontal coverage in raster pixels: period, phase,
    // covered fraction. Zero period disables it; no application/widget identity.
    Vec3 raster_stripe;
    bool texture_wrap = true;
    TextureFilter texture_filter = TextureFilter::Default;
    float soft_depth_range = 0; // zero disables intersection fading; positive requires opaque depth
    // Authored translucent effect depth in eye units, not a geometry/fog shift.
    // Excluded from opaque depth and temporal surface products.
    float effect_depth_offset = 0;
    std::vector<uint32_t> light_indices;
    std::vector<Vec2> baked_uvs; // optional per-instance corner UVs, never shared model scratch
    Vec3 ambient_color{1,1,1}, ambient_direction{0,-1,0};
    bool directional_ambient = false;
    float lighting_modulation = 1;
    Vec3 base_color{1, 1, 1};
    Vec3 color_modulation{1,1,1};
    int32_t bitmap = -1, lightmap_bitmap = -1;
    uint32_t color_image = 0, baked_image = 0;
    ImageFormat color_format = ImageFormat::ARGB1555;
    ImageFormat specular_format = ImageFormat::ARGB1555;
    uint64_t view_image_slot = 0; // view-local input slot, never a global bitmap/target
    bool lightmap_wrap = false;
    float lightmap_u_scale = 1, lightmap_v_scale = 1;
    float u_offset = 0, v_offset = 0, alpha = 1;
    Vec2 texture_scale{1,1};
    bool draw_surface = true, texture_alpha = false;
    int32_t texture = -1, lightmap = -1, special = -1, portal = -1;
    uint32_t authored_flags = 0;
    uint8_t light_multiple = 0;
};
MaterialPolicy compileMaterialPolicy(const SurfaceBinding&, const MeshPolygon&);
// Instance radiance/opacity never changes immutable material identity.
struct SurfaceModulation { Vec3 ambient{1,1,1}, color{1,1,1}; float alpha = 1; };
SurfaceModulation modulatedSurface(const SurfaceBinding&,const SurfaceModulation&);
MaterialPolicy modulatedMaterialPolicy(const SurfaceBinding&,float alpha);
// A range in the presentation's packed emitter-index table. Instances and
// terrain patches share lists without duplicating material records.
struct LightCandidateRange {
    uint32_t offset = 0, count = 0;
    bool empty() const { return count == 0; }
};
struct TerrainPatchState {
    LightCandidateRange light_candidates;
    uint32_t surface_base = 0;
};
struct TerrainState {
    TerrainAssetRef asset;
    TerrainOcclusionRef occlusion; // null means authored table is unavailable/invalidated
    float observation_distance = 0; // world units; zero means not published
    std::vector<SurfaceBinding> materials;
    std::vector<TerrainPatchState> patches;
    bool light_influences_prepared = false;
    const SurfaceBinding& surface(size_t patch,size_t batch) const;
};
enum class MeshAlignment : uint8_t { World, Camera, FacingEye, CameraUpright, Axis, Velocity };
struct BillboardMotion {
    Vec3 velocity;
    float bank = 0; // view-independent angular perturbation, radians
    float speed_stretch = 0,maximum_stretch = 0,proximity_range = 0;
};
// A retained raster marker may expand along its previous view-space exposure.
// Displacement and reference length are in eye units. Zero length disables it.
struct RasterTrail {
    float minimum_delta = 0, length = 0, minimum_alpha = 1, alpha_falloff = 0;
    float reference_length = 1;
    uint32_t camera_kinds = UINT32_MAX;
};
// Author permits display-resolution sampling for low-frequency volume sprites.
// The view scheduler must still establish safe depth and compositing semantics.
enum class RasterDomain : uint8_t { Surface, SoftVolume };
enum class CameraMatch : uint8_t { Any, Only, Except };
struct MeshViewStyle {
    uint32_t camera_owner = 0;
    uint32_t camera_kinds = UINT32_MAX; // selected camera kinds; all by default
    CameraMatch match = CameraMatch::Any;
    bool forward_only = false;
    // Nonzero unit axis gives abs(dot(camera.forward,axis)) opacity in other
    // cameras; the attached source camera remains fully visible.
    Vec3 directional_opacity;
};
// Submission attribution only; never affects visibility, materials or batching.
enum class DrawPurpose : uint8_t { Geometry, Text, Cockpit, Gauge };
struct PreparedMesh {
    ViewDeformationResponse deformation_response{0,0};
    MeshAssetRef asset;
    MeshViewStyle view_style;
    MeshViewStyle primary_view_style; // primary audience selection, independent of visual camera rules
    BillboardMotion billboard_motion;
    RasterDomain raster_domain = RasterDomain::Surface;
    // Pixel-width extrusion around the segment world.position +/- world.up.
    // Geometry supplies signed transverse/longitudinal raster offsets. Facing
    // is compiled independently for each view; endpoints remain world-space.
    float raster_stroke_width = 0;
    RasterTrail raster_trail;
    Transform previous_world;
    bool has_previous_world = false;
    bool light_influences_prepared = false;
    LightCandidateRange light_candidates;
    uint64_t collection = 0; // zero is the world; other collections are isolated view content
    uint64_t alternate_collection = 0; // optional second audience; geometry is still prepared once
    std::vector<Vec3> vertices; // owned frame-local positions; empty uses authored geometry
    std::vector<Vec2> texture_uvs; // optional per-vertex base UVs; split vertices at seams
    SurfaceBinding surface;
    Transform world;
    Vec3 camera_translation; // sky follows the eye with authored half-height parallax
    float eye_distance = 0; // positive projects the world anchor onto a view-centered shell
    Vec2 size_fade_range; // eye-depth start/end; zero disables view-local size fade
    // Optional authored detail cutoff, tested against the nearest depth of an
    // explicit local reference volume, not the current polygon/mesh center.
    float maximum_depth = 0;
    Bounds depth_reference;
    MeshAlignment alignment = MeshAlignment::World;
    // Axis alignment preserves world.up (half the segment, toward its start)
    // and uses the length of world.right as radius. Facing is view-local.
    int32_t room = -1;
    int32_t receiver_polygon = -1; // optional room-surface visibility dependency (decals)
    uint32_t owner = 0;
    bool has_owner = false; // same allocation-generation identity as ObjectState
    DrawPurpose draw_purpose = DrawPurpose::Geometry; // uses existing flag padding
    uint64_t model_instance = 0; // optional dependency on a prepared model, not a game object
    int32_t model_part = -1; // sprite position is local to this part; its basis remains camera-local
    int32_t model_variant = -1;
    // Publication validates owner hints against the full handle and resolves
    // stale hints. Ordinals belong only to this owned frame.
    size_t compiled_owner = size_t(-1), compiled_model = size_t(-1);
};
struct Portal {
    int32_t polygon = -1, destination_room = -1, destination_portal = -1;
    int32_t combine_master = -1;
    uint32_t flags = 0;
    bool traversable = true;
    bool two_sided = false; // aperture policy, independent of surface winding
    bool surface_controls_visibility = false; // compile traversal from the final material
};
struct PlanarSurface {
    Plane plane;
    std::vector<uint32_t> polygons;
};
// Published room appearance is shared across frames. Mutable builders are
// deep-copied at publication; editing a published table first detaches it.
// This preserves held frames even when a builder retains element references.
class RoomSurfaces {
public:
    struct ImageDependency { int handle; bool baked; uint32_t binding; ImageFormat format; bool wrap; float u_scale, v_scale; bool classify_alpha = false; int texture = -1; };
private:
    using Storage = std::vector<SurfaceBinding>;
    struct Table {
        Storage values;
        AssetId publication;
        uint32_t part = UINT32_MAX;
        bool palette = false;
        std::shared_ptr<const std::vector<ImageDependency>> images;
        std::shared_ptr<const std::vector<uint64_t>> reflections;
        std::vector<PlanarSurface> planar;
        uint64_t required_light_count = 0;
        Table() = default;
        explicit Table(const Storage& source) : values(source) {}
    };
    // One table identity owns values and their compiled metadata. Copying a
    // published binding no longer increments a separate refcount per metadata
    // list. Dependency collectors may still independently retain those lists.
    std::shared_ptr<Table> table_;
    Storage& edit() {
        if (!table_) table_ = std::make_shared<Table>();
        else if (published() || table_.use_count() != 1) table_ = std::make_shared<Table>(table_->values);
        // A new/detached table contains values only. An unpublished builder
        // never has compiled metadata to invalidate on each element access.
        return table_->values;
    }
    void seal(AssetId asset,uint32_t part = UINT32_MAX,bool palette = false,const std::vector<PlanarSurface>* planar = nullptr);
    friend class Presentation;
public:
    RoomSurfaces() = default;
    RoomSurfaces(const RoomSurfaces& other) : table_(!other.table_ || other.published() ? other.table_ :
        std::make_shared<Table>(other.table_->values)) {}
    RoomSurfaces& operator=(const RoomSurfaces& other) {
        if (this != &other) { RoomSurfaces copy(other); *this = std::move(copy); } return *this;
    }
    RoomSurfaces(RoomSurfaces&&) = default;
    RoomSurfaces& operator=(RoomSurfaces&&) = default;
    bool publishedFor(AssetId asset,uint32_t part = UINT32_MAX,bool palette = false) const {
        return published() && table_->publication == asset && table_->part == part && table_->palette == palette;
    }
    bool published() const { return table_ && table_->publication.revision != 0; }
    bool sharesPublication(const RoomSurfaces& other) const { return published() && table_ == other.table_; }
    bool publishedForRoom(AssetId asset,const std::vector<PlanarSurface>& planar) const;
    const std::vector<ImageDependency>& images() const { static const std::vector<ImageDependency> empty; const auto& images = imageDependencies(); return images ? *images : empty; }
    const std::shared_ptr<const std::vector<ImageDependency>>& imageDependencies() const {
        static const std::shared_ptr<const std::vector<ImageDependency>> empty;
        return table_ ? table_->images : empty;
    }
    const std::vector<uint64_t>& reflections() const { static const std::vector<uint64_t> empty; const auto& reflections = reflectionDependencies(); return reflections ? *reflections : empty; }
    const std::shared_ptr<const std::vector<uint64_t>>& reflectionDependencies() const {
        static const std::shared_ptr<const std::vector<uint64_t>> empty;
        return table_ ? table_->reflections : empty;
    }
    uint64_t requiredLightCount() const { return table_ ? table_->required_light_count : 0; }
    size_t size() const { return read().size(); }
    bool empty() const { return read().empty(); }
    const Storage& read() const { static const Storage empty; return table_ ? table_->values : empty; }
    const SurfaceBinding& operator[](size_t i) const { return read()[i]; }
    SurfaceBinding& operator[](size_t i) { return edit()[i]; }
    const SurfaceBinding& at(size_t i) const { return read().at(i); }
    SurfaceBinding& at(size_t i) { return edit().at(i); }
    Storage::const_iterator begin() const { return read().begin(); }
    Storage::const_iterator end() const { return read().end(); }
    Storage::iterator begin() { return edit().begin(); }
    Storage::iterator end() { return edit().end(); }
    const SurfaceBinding* data() const { return read().data(); }
    SurfaceBinding* data() { return edit().data(); }
    void clear() { table_.reset(); }
    void reserve(size_t n) { edit().reserve(n); }
    void resize(size_t n) { edit().resize(n); }
    void push_back(const SurfaceBinding& value) { edit().push_back(value); }
};
// A compiled portal table owns the material publication that proved its
// traversal policy. Copying either table cannot silently reuse another
// material's visibility decision; mutation detaches the proof with the values.
class RoomPortals {
    using Storage = std::vector<Portal>;
    struct Table {
        Storage values;
        RoomSurfaces material;
        bool sealed = false;
        Table() = default;
        explicit Table(const Storage& source) : values(source) {}
    };
    std::shared_ptr<Table> table_;
    Storage& edit() {
        if (!table_) table_ = std::make_shared<Table>();
        else if (table_->sealed || table_.use_count() != 1) table_ = std::make_shared<Table>(table_->values);
        return table_->values;
    }
    void seal(const RoomSurfaces& material) {
        if (empty() || publishedFor(material)) return;
        edit(); table_->material = material; table_->sealed = true;
    }
    friend class Presentation;
public:
    RoomPortals() = default;
    RoomPortals(std::initializer_list<Portal> values) : table_(std::make_shared<Table>(Storage(values))) {}
    RoomPortals(const RoomPortals& other) : table_(!other.table_ || other.table_->sealed ? other.table_ :
        std::make_shared<Table>(other.table_->values)) {}
    RoomPortals& operator=(const RoomPortals& other) { if (this != &other) { RoomPortals copy(other); *this = std::move(copy); } return *this; }
    RoomPortals(RoomPortals&&) = default;
    RoomPortals& operator=(RoomPortals&&) = default;
    const Storage& read() const { static const Storage empty; return table_ ? table_->values : empty; }
    size_t size() const { return read().size(); }
    bool empty() const { return read().empty(); }
    bool publishedFor(const RoomSurfaces& material) const {
        return empty() || (table_->sealed && table_->material.sharesPublication(material));
    }
    const Portal& operator[](size_t i) const { return read()[i]; }
    Portal& operator[](size_t i) { return edit()[i]; }
    auto begin() const { return read().begin(); }
    auto end() const { return read().end(); }
    auto begin() { return edit().begin(); }
    auto end() { return edit().end(); }
    void push_back(Portal portal) { edit().push_back(portal); }
};
struct RoomState {
    int32_t number = -1;
    uint64_t source_material_revision = 0;
    int32_t source_mirror_face = -1;
    RoomAssetRef asset;
    Bounds bounds;
    RoomSurfaces surfaces;
    uint32_t surface_base = 0;
    bool uses_room_illumination = false;
    bool light_influences_prepared = false;
    LightCandidateRange light_candidates; // conservative room set; refined after visibility
    RoomPortals portals;
    uint32_t authored_flags = 0;
    float fog_depth = 0;
    Vec3 fog_color;
    uint8_t pulse_time = 0, pulse_offset = 0;
    std::vector<PlanarSurface> mirrors;
    float light_scalar = 1;
    bool blocks_portals = false, exterior = false;
    bool observation_unclipped = false; // authored door-room admission
    bool fog_enabled = false;
};
struct FogTriangle { Vec3 a, b, c, inward; };
struct FogNode {
    Bounds bounds;
    uint32_t first = 0, count = 0, escape = 0;
};
struct FogVolume {
    std::vector<int32_t> rooms;
    std::vector<FogTriangle> boundary;
    Vec3 color;
    float depth = 1;
    Bounds bounds;
    std::vector<FogNode> nodes; // depth-first, stackless traversal; no query depth cap
};
struct ExteriorFog {
    bool enabled = false;
    Vec3 color;
    float start = 0, end = 1;
};

struct PreparedModelPart {
    uint32_t compiled_index = 0;
    // Model-space transforms, composed once from the complete hierarchy.
    Transform current, previous;
    bool draw = true;
    bool has_previous = false;
    Bounds render_bounds; // world-space, compiled from this pose during freeze
    bool has_render_bounds = false;
    std::vector<Vec3> vertices, previous_vertices; // empty means immutable authored positions
    RoomSurfaces surfaces;
    bool material_palette = false;
    uint32_t surface_base = 0;
    bool light_influences_prepared = false;
    std::array<float,16> appearance_inputs{};
    LightCandidateRange light_candidates; // conservative part set; refined after visibility
    const SurfaceBinding& surface(const ModelPart& asset,size_t polygon) const {
        return surfaces[material_palette ? asset.surface_for_polygon[polygon] : polygon];
    }
};
// Stable part bindings can outlive a frame. Publication seals the table;
// mutation detaches it, so held presentations never observe a later edit.
class ModelParts {
public:
    struct Summary {
        AssetId asset;
        uint64_t surface_count = 0, required_light_count = 0;
        uint64_t required_candidate_count = 0;
        uint32_t drawn_parts = 0; // deferred source models have at most 32 parts
        float motion_radius = 0;
        bool has_geometry = false;
        Bounds rest_bounds;
        bool has_rest_bounds = false;
        std::shared_ptr<const std::vector<RoomSurfaces::ImageDependency>> images;
        std::shared_ptr<const std::vector<uint64_t>> reflections;
    };
private:
    using Storage = std::vector<PreparedModelPart>;
    struct Table {
        Storage values;
        Summary publication;
        bool sealed = false;
        Table() = default;
        explicit Table(const Storage& source) : values(source) {}
    };
    std::shared_ptr<Table> table_;
    Storage& edit() {
        if (!table_) table_ = std::make_shared<Table>();
        else if (table_->sealed || table_.use_count() != 1) table_ = std::make_shared<Table>(table_->values);
        return table_->values;
    }
    void seal(const ModelAsset& asset);
    friend class Presentation;
public:
    ModelParts() = default;
    ModelParts(const ModelParts& other) : table_(!other.table_ || other.table_->sealed ? other.table_ :
        std::make_shared<Table>(other.table_->values)) {}
    ModelParts& operator=(const ModelParts& other) { if (this != &other) { ModelParts copy(other); *this = std::move(copy); } return *this; }
    ModelParts(ModelParts&&) = default;
    ModelParts& operator=(ModelParts&&) = default;
    const Storage& read() const { static const Storage empty; return table_ ? table_->values : empty; }
    size_t size() const { return read().size(); }
    bool empty() const { return read().empty(); }
    bool publishedFor(AssetId asset) const { return table_ && table_->sealed && table_->publication.asset == asset; }
    const Summary* summary() const { return table_ && table_->sealed ? &table_->publication : nullptr; }
    const PreparedModelPart& operator[](size_t i) const { return read()[i]; }
    PreparedModelPart& operator[](size_t i) { return edit()[i]; }
    auto begin() const { return read().begin(); }
    auto end() const { return read().end(); }
    auto begin() { return edit().begin(); }
    auto end() { return edit().end(); }
    const PreparedModelPart* data() const { return read().data(); }
    void clear() { table_.reset(); }
    void reserve(size_t n) { edit().reserve(n); }
    void resize(size_t n) { edit().resize(n); }
    void push_back(PreparedModelPart value) { edit().push_back(std::move(value)); }
};
// Producer inputs for a complete model binding table. Pose, placement and
// instance modulation do not participate in the lifetime of that table.
struct ModelBindingInputs {
    std::array<float,8> appearance{};
    uint64_t baked_layout_revision = 0;
    uint32_t subobject_mask = 0;
    bool material_palette = false, valid = false;
    bool operator==(const ModelBindingInputs& other) const {
        return valid && other.valid && appearance == other.appearance &&
            baked_layout_revision == other.baked_layout_revision &&
            subobject_mask == other.subobject_mask && material_palette == other.material_palette;
    }
};
struct PoseInputRange {
    uint32_t offset = 0, count = 0;
    bool empty() const { return count == 0; }
};
struct ModelTransformRange {
    uint32_t offset = 0, count = 0;
    bool empty() const { return count == 0; }
};
struct PreparedModel {
    ModelAssetRef asset;
    ModelBindingInputs binding_inputs;
    SurfaceModulation modulation;
    uint64_t pose_source_revision = 0;
    PoseInputRange pose_inputs, previous_pose_inputs;
    ModelTransformRange composed_pose, previous_composed_pose;
    bool deferred_pose = false, previous_pose_valid = false;
    double previous_pose_time = 0;
    float deformation = 0, previous_deformation = 0;
    uint32_t deformation_owner = 0, resolved_index = 0, surface_base = 0, part_base = 0;
    uint32_t previous_draw_mask = UINT32_MAX;
    bool light_influences_prepared = false;
    LightCandidateRange light_candidates;
    ModelParts parts;
    Bounds render_bounds;
    bool has_render_bounds = false;
};
// Game observation/camera identity includes allocation generation, not just its
// slot. Render geometry is independently published in ModelInstance/PreparedMesh.
struct ObjectState {
    uint32_t handle = 0;
    bool visible = true; // presentation eligibility, independent of a camera query
    int32_t room = -1;
    uint8_t type = 0, render_type = 0, lighting_type = 0;
    bool scenery = false; // part of the level's furnishing that stays where it was put: its shadow can be worked out once
    bool shut = false; // a door that stands closed and still: until it stirs, as fixed as the walls about it
    uint16_t authored_id = 0;
    Transform current, previous;
    bool has_previous = false;
    float radius = 0;
    // Simulation-observation volume, deliberately independent of posed model
    // bounds, LOD, triangle visibility and renderer pass membership.
    Bounds observation_bounds;
    float observation_radius = 0;
    bool observation_eligible = false, observation_unbounded = false;
    bool observation_front_to_back = false;
    std::vector<uint32_t> camera_hidden_objects; // additional allocation-generation identities in this camera rig
};
// A renderable model is not a simulation object. Ownership is optional (e.g.
// cockpit/preview), while identity and pose belong to this presentation domain.
struct ModelAmbientInput {
    enum class Source : uint8_t { Constant, RoomVolume, Terrain };
    Source source = Source::Constant;
    RoomAssetRef volume, previous_volume;
    TerrainAssetRef terrain;
    Vec3 previous_position;
    float volume_scalar = 1, previous_scalar = 1;
    float previous_weight = 0, minimum = 0, multiplier = 1;
    uint32_t terrain_cell = 0;
    bool blend_previous = false, clamp_after_multiplier = false;
};
struct ModelInstance {
    ViewDeformationResponse deformation_response;
    uint64_t identity = 0; // stable nonzero presentation identity; unique within a scene
    uint64_t collection = 0;
    uint64_t alternate_collection = 0;
    MeshViewStyle view_style;
    MeshViewStyle primary_view_style;
    uint32_t owner = 0;
    bool has_owner = false, visible = true;
    DrawPurpose draw_purpose = DrawPurpose::Geometry; // uses existing flag padding
    int32_t room = -1;
    Transform current, previous;
    bool has_previous = false;
    // Capture inputs, not whole-level volume samples. Resolution uses only
    // this presentation's owned room/terrain data, after view visibility.
    uint32_t ambient_input = UINT32_MAX;
    // All eligible variants exist before any camera query. LOD selection is
    // view-local; prepared attachments identify their owning variant as well.
    uint32_t model_begin = 0, model_count = 0;
    Vec2 lod_distances;
    std::array<uint32_t,3> lod_models{{0,0,0}};
    Bounds render_bounds; // union of every variant, never the simulation radius
    bool has_render_bounds = false;
    size_t compiled_owner = size_t(-1); // validated owner hint -> publication-owned ordinal
};

enum class LightSource : uint8_t { Object, Effect, Fixture };
struct LightId {
    LightSource source = LightSource::Object;
    uint64_t owner = 0;
    uint32_t channel = 0;
};
struct Light {
    LightId id;
    int32_t room = -1;
    Vec3 position, color, direction{0,0,1};
    float radius = 0, falloff = 1, cone = 0;
    float specular_strength = 1;
    // How large the glowing thing is. A point casts hard edges; an emitter of
    // some size is partly hidden behind an edge, and its shadow softens with
    // distance from whatever casts it.
    float source_radius = 0;
    // A lit panel rather than a point, when this is more than nothing: its
    // area. What it gives a point then thins as area/(pi*distance^2+area),
    // as a matte disc's light does, and is eased to nothing at its reach;
    // `falloff` is not asked.
    float area = 0;
    bool directional = false, headlight = false;
};

enum class LightingQuality : uint8_t { Vertex, Pixel };
struct CameraPerturbation {
    uint32_t owner = 0;
    Transform rotation; // world-space rotation only; never moves simulation geometry
};
class Presentation;
using PresentationRef = std::shared_ptr<const Presentation>;

enum class ViewKind { Main, Auxiliary, Mirror, SaveThumbnail, Automap, Preview };
enum class ViewTarget { Scene, Display, ModalUI };
enum class ViewOrdering { Depth, Compositing };
enum class ViewProjection { Perspective, Orthographic };
enum class FogPathOrigin { Camera, ClipPlane };
enum class ReflectionPolicy { Images, SurfaceFilm };
struct Rect { int32_t x = 0, y = 0, width = 0, height = 0; };
// Logical screen regions published with the geometry that determines their pose.
struct ViewRegion { uint64_t identity = 0; Rect rectangle; };
enum Feedback : uint8_t { NoFeedback = 0, Automap = 1, ObjectVisibility = 2, EffectEligibility = 4 };
struct ViewImageInput {
    uint64_t slot = 0, image = 0;
    // Empty means a producer in this publication. Cross-publication consumers
    // retain the exact immutable producer; they never request "latest image".
    PresentationRef producer;
};
inline bool operator==(const ViewImageInput& a,const ViewImageInput& b) {
    return a.slot == b.slot && a.image == b.image && a.producer == b.producer;
}
// A room number alone can silently select replacement topology. Selections are
// qualified by the immutable asset revision and validated against the frame.
struct RoomSurfaceId { AssetId room; uint32_t polygon = 0; };
inline bool operator==(const RoomSurfaceId& a,const RoomSurfaceId& b) {
    return a.room == b.room && a.polygon == b.polygon;
}
struct View {
    ViewKind kind = ViewKind::Main;
    ViewTarget target = ViewTarget::Scene;
    ViewOrdering ordering = ViewOrdering::Depth;
    ViewProjection projection = ViewProjection::Perspective;
    Vec2 orthographic_size{1,1}, orthographic_depth{0,1};
    bool clear_depth = false; // scoped to this view's raster viewport
    // Independent scene-layer images do not inherit the main camera's blur.
    // Stationary publishes explicit zero velocity, not a fabricated object ID.
    enum class MotionComposition : uint8_t { Preserve, Stationary };
    MotionComposition motion_composition = MotionComposition::Preserve;
    uint64_t collection = 0; // selects content, independently of camera/history/target
    uint64_t history_key = 0;
    // Canvas composition has no temporal camera predecessor. Its publication
    // clock must not replace a world camera sharing the same content identity.
    bool temporal_history = true;
    Transform camera;
    Vec3 camera_velocity; // physical motion input, not inferred from temporal images
    ViewDeformation world_deformation; // visual-only; simulation visibility volumes remain unchanged
    bool has_clip_plane = false;
    Plane clip_plane; // world space; retain normal.point + constant >= 0
    FogPathOrigin fog_path_origin = FogPathOrigin::Camera;
    ReflectionPolicy reflections = ReflectionPolicy::Images;
    uint32_t camera_owner = 0;
    uint32_t camera_variant = 0; // discontinuous source mode, e.g. forward/rear
    bool attached_camera = false;
    bool camera_effects_resolved = false; // resolution state must not erase camera attachment identity
    int32_t room = -1;
    bool exclude_camera_rig = false;
    std::vector<uint32_t> excluded_objects;
    std::vector<RoomSurfaceId> excluded_surfaces;
    std::vector<ViewImageInput> image_inputs;
    Rect viewport, projection_anchor;
    // Optional view-local pixel footprint; zero means full view. Consumers
    // cannot read outside it. Projection and sample positions stay unchanged.
    Rect coverage;
    float zoom = 1;
    bool dynamic_lighting = true;
    bool soft_particles = true;
    bool portal_visibility = true;
    bool exterior_origin = false; // explicit exterior root, not an unknown room fallback
    uint8_t feedback = NoFeedback;
    bool camera_cut = false;
    bool cockpit = false; // shows the ship's own cockpit, which the frame's light reaches as FrameData::cockpit says
};
void validateView(const View& view);
struct ViewImageRequest {
    uint64_t image = 0;
    View view;
    // Raster quality only: the published color image always has viewport size.
    // Reduction completes before consumers/readback can access the image.
    uint32_t scale = 1, samples = 0;
    // Opaque black preserves the established image contract. Transparent
    // producers retain accumulated coverage and require premultiplied blending.
    bool transparent_background = false;
};
void validateViewImage(const ViewImageRequest&);
// Produces an independently owned color/depth image. It cannot publish the
// main presentation's AO/motion/protection products or gameplay observations.
// All declared dependencies are checked and scheduled before executing any
// producer. Inputs cannot silently reuse a previous presentation's image.
void renderViewImages(const Presentation&,const std::vector<ViewImageRequest>&);
class PreparedImagePlan;
void renderViewImages(const PreparedImagePlan&);
// Explicit blocking readback for thumbnails/export, never part of frame
// rendering. RGBA8 pixels are packed bottom row first, as in renderer images.
// Rejects products from another presentation or scene lifetime.
ImageMip readViewImage(const Presentation&,uint64_t image);

// A result of visibility, not a side effect of drawing a depth/color pass.
// Commit policy remains game-owned; replay does not mutate the simulation.
struct ReportStoragePool;
struct VisibilityReport {
    VisibilityReport();
    ~VisibilityReport();
    VisibilityReport(const VisibilityReport&);
    VisibilityReport& operator=(const VisibilityReport&);
    VisibilityReport(VisibilityReport&&) noexcept = default;
    VisibilityReport& operator=(VisibilityReport&&) noexcept;
    uint64_t frame_sequence = 0, scene_lifetime = 0, view_history_key = 0;
    uint8_t feedback = NoFeedback;
    std::vector<int32_t> rooms;
    std::vector<uint32_t> objects;
    bool terrain = false;
private:
    std::shared_ptr<ReportStoragePool> storage_pool_;
};

// Renderer-owned scene publication; separate from context-dependent GL assets.
// The application is single-threaded today. Concurrent extraction will require
// an explicit publisher, not unsynchronized access to this store.
SceneAssets& assets();
VisibilityReport renderView(const Presentation& frame, const View& view);
// Ordered independent foreground views share a freshly cleared scene-resolution
// image/depth buffer, then resolve once over the completed world. Display views
// follow that resolve (e.g. an authored late canopy or native-resolution UI).
struct ForegroundStoragePool;
enum class ForegroundComposition { Isolated, InScene };
struct ForegroundLayer {
    ForegroundLayer();
    ForegroundLayer(std::initializer_list<View> scene,std::initializer_list<View> display);
    ~ForegroundLayer();
    ForegroundLayer(const ForegroundLayer&) = default;
    ForegroundLayer& operator=(const ForegroundLayer&) = default;
    ForegroundLayer(ForegroundLayer&&) noexcept = default;
    ForegroundLayer& operator=(ForegroundLayer&&) noexcept = default;
    std::vector<View> scene_views;
    std::vector<View> display_views;
    // InScene is depth-independent compositing onto the still-live world
    // image, before final resolve/postprocessing. It needs no extra target.
    ForegroundComposition composition = ForegroundComposition::Isolated;
private:
    std::shared_ptr<ForegroundStoragePool> storage_pool_;
};
void renderForeground(const Presentation& frame, const ForegroundLayer& layer);

// Game layout publishes camera, placement and ordering alongside geometry.
// Execution selects a named layer; it never consults live window/HUD state.
enum class ForegroundPhase { AfterMainWorld, AfterWorldViews, WorldOverlay, PostHUD, FinalOverlay };
struct PreparedForeground {
    uint64_t identity = 0;
    ForegroundLayer layer;
    int32_t order = 0;
    ForegroundPhase phase = ForegroundPhase::WorldOverlay;
};
template<class T> struct ModelRange {
    T* first = nullptr;
    size_t count = 0;
    T* begin() const { return first; }
    T* end() const { return count ? first+count : first; }
    T* data() const { return first; }
    size_t size() const { return count; }
    bool empty() const { return count == 0; }
    T& operator[](size_t index) const { return first[index]; }
    T& at(size_t index) const { if (index >= count) throw std::out_of_range("Model variant"); return first[index]; }
};
struct FrameStoragePool;
struct FrameImageInterface;
struct FrameCompilationStorage;
// Derived execution data borrows part ranges owned by its presentation. It is
// not a mutable material-authoring table and never detaches ModelParts to pose it.
struct ResolvedModel {
    ModelAssetRef asset;
    SurfaceModulation modulation;
    ModelRange<const PreparedModelPart> parts;
    Bounds render_bounds;
    bool has_render_bounds = false;
};
struct FrameData {
    FrameData() = default;
    FrameData(const FrameData&) = default;
    FrameData& operator=(const FrameData&) = default;
    FrameData(FrameData&&) noexcept = default;
    FrameData& operator=(FrameData&&) noexcept = default;
    ~FrameData();
    uint32_t compiled_surface_count = 0, compiled_part_count = 0;
    bool has_planar_surfaces = false; // compiled from published room mirror groups
    bool has_reflection_fields = false; // compiled dependency demand, not a caller policy
    uint64_t sequence = 0, scene_lifetime = 0;
    // Explicit predecessor in this producer's exposure stream. Publication IDs
    // are globally unique, not consecutive: thumbnails/UI may publish between
    // world exposures without advancing their camera or object history.
    uint64_t temporal_predecessor = 0;
    double simulation_time = 0;
    float delta_time = 0;
    bool paused = false;
    bool observation_inputs_prepared = false;
    bool draw_statistics = false; // opt-in detailed native-submission attribution
    Vec3 player_control_delta; // realized player-controlled translation, not camera motion
    // Where the world is being watched from, for ranking which emitters get
    // a shadow map. A property of the published world, not of any one view:
    // every view of this frame shares the same shadowed emitters.
    Vec3 shadow_focus;
    bool has_shadow_focus = false;
    // Changes whenever one of the level's lamps goes out or the lamps are
    // counted anew: whatever was worked out from them is then worked out again.
    uint32_t lamp_epoch = 0;
    // The lamps that have gone out, by their own numbers: what was worked out
    // from one of them is taken out again.
    std::vector<uint32_t> lamps_out;
    // The ship's own cockpit, where one is shown. It is drawn in the camera's
    // own space, apart from the world; this is where in the world it is, for
    // the light that reaches it there.
    struct CockpitPlace {
        bool present = false, outdoors = false;
        uint32_t owner = 0;     // the ship, as its lights and its model name it
        uint64_t ship = 0;
        Transform view;         // the camera
        Bounds bounds;          // the cockpit about it, in the camera's space
        float hull = 0;         // how far from there the ship reaches
        Vec3 ambient;           // the light baked into the level there
    } cockpit;
    float afterburner_factor = 0;
    LightingQuality lighting_quality = LightingQuality::Pixel;
    std::vector<RoomState> rooms;
    std::vector<ObjectState> objects;
    std::vector<ModelInstance> model_instances;
    std::vector<PreparedModel> model_variants;
    // Only sampled ambient fields occupy storage. Constant-lit instances carry
    // no resource handles or field payload; all LODs share the instance input.
    std::vector<ModelAmbientInput> model_ambient_inputs;
    const ModelAmbientInput& ambientFor(const ModelInstance& instance) const {
        static const ModelAmbientInput constant;
        if (instance.ambient_input == UINT32_MAX) return constant;
        if (instance.ambient_input >= model_ambient_inputs.size()) throw std::invalid_argument("Missing model ambient input");
        return model_ambient_inputs[instance.ambient_input];
    }
    uint32_t appendAmbientInput(ModelAmbientInput input) {
        if (input.source == ModelAmbientInput::Source::Constant) return UINT32_MAX;
        if (model_ambient_inputs.size() >= UINT32_MAX) throw std::invalid_argument("Too many model ambient inputs");
        const auto index = uint32_t(model_ambient_inputs.size());
        model_ambient_inputs.push_back(std::move(input)); return index;
    }
    // Dynamic animation samples belong to the frame, not separately allocated
    // reference-counted vectors on each model. Ranges survive vector growth.
    std::vector<float> model_pose_inputs;
    // Producers that already compose a hierarchy (including attachments) can
    // publish it once. Material tables never carry these changing transforms.
    std::vector<Transform> model_transforms;
    ModelTransformRange appendModelTransforms(const Transform* values,size_t count) {
        if (!count) return {};
        if (!values || count > UINT32_MAX || model_transforms.size() > UINT32_MAX-count)
            throw std::invalid_argument("Invalid model transform count");
        const ModelTransformRange range{uint32_t(model_transforms.size()),uint32_t(count)};
        model_transforms.insert(model_transforms.end(),values,values+count);
        return range;
    }
    ModelRange<const Transform> modelTransforms(ModelTransformRange range) const {
        if (range.offset > model_transforms.size() || range.count > model_transforms.size()-range.offset)
            throw std::invalid_argument("Invalid model transform range");
        return {range.count ? model_transforms.data()+range.offset : nullptr,range.count};
    }
    PoseInputRange appendPoseInputs(const float* values,size_t count) {
        if (!count) return {};
        if (!values || count > UINT32_MAX || model_pose_inputs.size() > UINT32_MAX-count)
            throw std::invalid_argument("Invalid pose input count");
        const PoseInputRange range{uint32_t(model_pose_inputs.size()),uint32_t(count)};
        model_pose_inputs.insert(model_pose_inputs.end(),values,values+count);
        return range;
    }
    ModelRange<const float> poseInputs(PoseInputRange range) const {
        if (range.offset > model_pose_inputs.size() || range.count > model_pose_inputs.size()-range.offset)
            throw std::invalid_argument("Invalid pose input range");
        return {range.count ? model_pose_inputs.data()+range.offset : nullptr,range.count};
    }
    ModelRange<PreparedModel> variants(const ModelInstance& instance) {
        if (instance.model_begin > model_variants.size() || instance.model_count > model_variants.size()-instance.model_begin)
            throw std::invalid_argument("Invalid model variant range");
        return {instance.model_count ? model_variants.data()+instance.model_begin : nullptr,instance.model_count};
    }
    ModelRange<const PreparedModel> variants(const ModelInstance& instance) const {
        if (instance.model_begin > model_variants.size() || instance.model_count > model_variants.size()-instance.model_begin)
            throw std::invalid_argument("Invalid model variant range");
        return {instance.model_count ? model_variants.data()+instance.model_begin : nullptr,instance.model_count};
    }
    ModelRange<PreparedModel> modelsFor(size_t instance) { return variants(model_instances.at(instance)); }
    ModelRange<const PreparedModel> modelsFor(size_t instance) const { return variants(model_instances.at(instance)); }
    void appendModel(ModelInstance& instance,PreparedModel model) {
        if (model_variants.size() >= UINT32_MAX) throw std::invalid_argument("Too many model variants");
        if (!instance.model_count) instance.model_begin = uint32_t(model_variants.size());
        if (uint64_t(instance.model_begin)+instance.model_count != model_variants.size())
            throw std::invalid_argument("Model variants must be appended contiguously");
        model_variants.push_back(std::move(model)); ++instance.model_count;
    }
    // After filtering instances, compact their ranges without reallocating or
    // keeping orphaned variants. Instance ordering remains the storage order.
    void compactModels() {
        size_t write = 0;
        for (auto& instance : model_instances) {
            const auto range = variants(instance);
            if (instance.model_begin < write) throw std::invalid_argument("Overlapping model ranges");
            for (size_t i = 0; i < range.size(); ++i)
                if (write+i != instance.model_begin+i) model_variants[write+i] = std::move(range[i]);
            instance.model_begin = uint32_t(write); write += range.size();
        }
        model_variants.resize(write);
    }
    std::vector<Light> lights;
    std::vector<uint32_t> light_candidate_indices;
    ModelRange<const uint32_t> lightCandidates(LightCandidateRange range) const {
        if (range.offset > light_candidate_indices.size() || range.count > light_candidate_indices.size()-range.offset)
            throw std::invalid_argument("Invalid light candidate range");
        return {range.count ? light_candidate_indices.data()+range.offset : nullptr,range.count};
    }
    // Per-frame immutable pixel revisions. Surface tables name stable slots,
    // never own a pixel revision that would invalidate their material storage.
    struct ImageBinding { uint32_t binding; ImageAssetRef asset; };
    std::vector<ImageBinding> images;
    // Optional immutable union of retained material requirements. Producers
    // may carry it from their previous snapshot; publication verifies its
    // source lists, then checks the union against current images. Owns only
    // metadata, never pixel revisions or game state.
    std::shared_ptr<const FrameImageInterface> image_interface;
    std::vector<CameraPerturbation> camera_perturbations;
    TerrainState terrain;
    std::vector<PreparedMesh> meshes;
    std::vector<PreparedForeground> foregrounds;
    std::vector<ViewRegion> view_regions;
    bool sky_enabled = false;
    Vec3 sky_color;
    FogAssetRef fog;
    ExteriorFog exterior_fog;
private:
    friend FrameData acquireFrameData();
    friend class Presentation;
    std::shared_ptr<FrameStoragePool> storage_pool_;
    std::shared_ptr<FrameCompilationStorage> compilation_storage_;
};
// Empty builder backed by released snapshot storage. No storage is reclaimed
// until its presentation's last reader releases it. An abandoned builder also
// returns its lease without throwing away warm capacity; at most two spare sets
// are retained per publishing thread. Ordinary FrameData builders remain valid.
FrameData acquireFrameData();

struct SceneIndexSpan {
    const uint32_t* first = nullptr;
    size_t count = 0;
    const uint32_t* begin() const { return first; }
    const uint32_t* end() const { return count ? first+count : first; }
};
struct SceneCollection {
    SceneIndexSpan models,meshes;
    bool has_receivers = false;
};
class Presentation final : public std::enable_shared_from_this<Presentation> {
public:
    ~Presentation();
    // Copies at the publication boundary so a caller retaining a mutable
    // reference cannot change an already-published frame.
    static PresentationRef freeze(const FrameData& data);
    // Consumes an exclusively-owned builder. The caller relinquishes the data
    // and all mutable element references; use freeze when aliases may remain.
    static PresentationRef publish(FrameData&& data);
    const FrameData& data() const { return data_; }
    const ImageAsset& image(uint32_t binding) const;
    // Pure derived pose, memoized for this immutable presentation. Requests
    // from auxiliary views never read game state or depend on the main view.
    const ResolvedModel& resolvedModel(size_t instance,size_t variant) const;
    const ForegroundLayer* foreground(uint64_t identity) const;
    SceneCollection collection(uint64_t identity) const;
    const SceneLookup<int32_t,size_t>& roomIndices() const;
    const SceneLookup<uint32_t,size_t>& objectIndices() const;
    const SceneLookup<uint64_t,size_t>& modelIndices() const;
private:
    Presentation(FrameData&& data,std::shared_ptr<FrameCompilationStorage> storage)
        : data_(std::move(data)),storage_(std::move(storage)) {}
    static PresentationRef complete(FrameData data);
    FrameData data_;
    std::shared_ptr<FrameCompilationStorage> storage_;
};

void validateViewImageInputs(const FrameData&,const View&);
} // namespace d3scene
