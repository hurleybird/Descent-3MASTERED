// Descent 3MASTERED - GPL-3.0-or-later
#pragma once
#include "Scene.h"
namespace d3scene {
struct Camera;
struct PortalVisibility;
enum class FogIntegrationMode { Automatic, Exact, Field };
// A tiny textured room and additive depth-reading surface. The loading
// executor uses the normal pass planner and never renders a gameplay frame.
PresentationRef makeFogReadinessScene(SceneAssets& private_assets);
constexpr int DefaultFogFieldWidth = 320;
int fogFieldWidth(const char* option = nullptr);
// Automatic uses the view field where supported; orthographic views retain
// boundary integration. An explicitly requested unsupported field is an error.
FogIntegrationMode chooseFogIntegration(FogIntegrationMode request,bool field_supported,bool orthographic);
// Conservative storage eligibility, including repeated store-rounding growth.
// This is an overflow guard, not an image-quality guarantee.
bool fogFieldFitsHalf(double optical_bound,size_t volume_count);
// Exact common-color factorization; densities may differ. False leaves color zero.
bool fogFieldCommonColor(const std::vector<FogVolume>&,const std::vector<uint32_t>& candidates,Vec3& color);
// The interval record tags two density sources, and measures spatial
// contrast in opacity. Call only after proving a common color per view.
bool fogIntervalLayoutEligible(size_t candidate_count,Vec3 common_color);
// Room-owned media use the same conservative portal admission as geometry.
// Missing/unowned room metadata stays admitted; visible faces are not required.
bool fogMayReachView(const FogVolume&,const Presentation&,const PortalVisibility&);
// Fog integrates camera-to-surface rays, not just the geometry clipping range.
// Never apply the geometry near plane or mirror plane to optical candidates.
bool fogMayIntersectView(const Bounds&,const Camera&,bool perspective);
struct FogViewNode { uint32_t source,escape; };
// View-local threaded traversal of the immutable boundary tree. Omitted
// branches cannot intersect any camera-to-surface ray in this optical cone.
void prepareFogViewNodes(const FogVolume&,const Camera&,bool optical_cone,std::vector<FogViewNode>&);
// Two vec4s per view-local node: bounds plus leaf first/count or internal escape.
// Leaves always advance by one, so traversal needs no separate indirection table.
void appendFogViewRecords(const FogVolume&,const std::vector<FogViewNode>&,std::vector<float>&);
constexpr uint32_t FogFieldTileSide=32,FogFieldHeaderWords=8,FogFieldTriangleWords=24;
// View-owned projected boundary candidates plus the reference traversal. Eight
// integer header words precede the nodes. Each candidate holds a rectangle,
// three half-open homogeneous edges, a triangle plane and its authored inward
// normal. The GPU builds tile bitsets without CPU per-tile lists. Returns mask
// words per tile; mask_base is measured in uint32 words. Node address: start+2
// vec4s. Integer and float GPU views share this storage. No near/mirror clipping.
uint32_t appendFogFieldRecords(const FogVolume&,const Camera&,const std::vector<FogViewNode>&,uint32_t mask_base,std::vector<float>&);
// Connected authored space, compiled before any camera query. Interior portal
// faces disappear from the boundary; all other faces close the volume.
struct FogPortalSource { int32_t polygon, destination_room, destination_portal; bool open; };
struct FogRoomSource {
    int32_t number;
    RoomAssetRef asset;
    Vec3 color;
    float depth;
    std::vector<FogPortalSource> portals;
};
class FogAsset final {
public:
    AssetId id() const { return id_; }
    const std::vector<FogVolume>& volumes() const { return volumes_; }
private:
    friend class SceneAssets;
    FogAsset(AssetId id,std::vector<FogRoomSource> source,std::vector<FogVolume> volumes) :
        id_(id), source_(std::move(source)), volumes_(std::move(volumes)) {}
    AssetId id_;
    std::vector<FogRoomSource> source_;
    std::vector<FogVolume> volumes_;
};
const std::vector<FogVolume>& fogVolumes(const FrameData&);
void buildFogAcceleration(FogVolume&);
bool fogContains(const FogVolume&,Vec3);
int fogWinding(const FogVolume&,Vec3);
// Start distance trims the optical interval, but crossings before that distance
// still establish containment. No per-fragment containment query is necessary.
float fogSegmentLength(const FogVolume&,Vec3 eye,Vec3 endpoint,bool eye_inside,float start_distance = 0);
// Slow independent reference for field audits/tests: sort crossings and integrate
// positive occupancy, including overlapping sheets. Not a per-frame CPU query.
float fogOccupiedLength(const FogVolume&,Vec3 eye,Vec3 endpoint,int eye_winding,float start_distance = 0);
// Audit a field column along one fixed unit ray. Reconstructing a float world
// endpoint and subtracting the eye for each sample can switch sides of an edge.
float fogOccupiedRayLength(const FogVolume&,Vec3 eye,Vec3 unit_direction,double length,int eye_winding,float start_distance);
float fogRayStart(const View&,Vec3 endpoint);
}
