// Descent 3MASTERED - GPL-3.0-or-later
#pragma once
#include "../renderer/Scene.h"
#include "../renderer/SceneCache.h"
#include "vecmat.h"

struct object;
struct ModelTransforms;
struct HUDCanvasLayout;
struct GameAuxiliarySchedule;
class SceneFeedbackTransaction;
struct FrameScreenBlend;
// Identity allocation only; independent UI/export publications cannot advance
// the game world's temporal/object-history stream.
uint64_t AllocateGamePresentationSequence();
// Capture the physical main camera and its logical crop once, before scene
// publication. World and camera-bound foregrounds consume the same value.
struct GameMainView {
    d3scene::View world;
    d3scene::Rect display_viewport;
    bool player_first_person = false;
};
inline uint64_t GameObjectModelIdentity(uint32_t owner) { return uint64_t(owner)+1; }
inline d3scene::ViewDeformationResponse GameModelDeformationResponse() { return {1.f/19,10.f/19}; }
d3scene::FrameData ExtractGameFrame(double time,float delta,bool paused,bool advance_history = true,
    const d3scene::Presentation* retained_frame = nullptr,bool audit_geometry = false);

// One extraction per presentation, shared by main and auxiliary views. This
// reads simulation state but does not draw, advance RNG, or mark visibility.
d3scene::PresentationRef ExtractGamePresentation(double time, float delta, bool paused, bool advance_history = true,
    const d3scene::Presentation* retained_frame = nullptr);
void ResetGamePresentationScene();
// Geometry/volume writers invalidate at their mutation boundary. Material,
// light intensity and visibility changes are not geometry mutations.
void InvalidateGameSceneGeometry();
void InvalidateGameSceneAppearance();
uint64_t GameSceneGeometryRevision();
uint64_t GameSceneAppearanceRevision();
// Where a room's published geometry gets the direction each face corner is
// taken to face for dynamic light: one per corner, face after face, for the
// geometry revision current at the call. With none set, or an empty answer,
// every face is lit by its own plane.
using GameRoomShading = const std::vector<d3scene::Vec3>& (*)(int room);
void SetGameRoomShading(GameRoomShading source);
// Publish only immutable room geometry/volume. UI/map consumers do not need a
// gameplay frame, object inventory, material table or temporal advance for it.
d3scene::RoomAssetRef PrepareGameRoomAsset(int number,bool audit_geometry = false);
void PrepareGameModelInstances(d3scene::FrameData&, const d3scene::Presentation* previous,bool retain_materials = false,bool attachments = true);
void PrepareLoadedGameScene();
d3scene::ModelAssetRef PrepareGameModelAsset(int number,bool audit_geometry = false);
void AuditGameModelPoses(const d3scene::Presentation&);
struct ScenePreviewLighting {
    d3scene::Vec3 ambient{1,1,1}, direction{0,-1,0};
    bool unlit = true;
};
void PrepareGameStaticModel(d3scene::FrameData&,int model,const d3scene::Transform&,uint64_t identity,uint64_t collection = 0,
    ScenePreviewLighting lighting = {},int custom_texture = -1);
// Resource dependency history belongs to a publication producer, not whichever
// world/UI/map frame happened to run most recently on the render thread.
class GameSceneResources {
    struct State;
    d3scene::SceneCache<State> state_;
public:
    GameSceneResources() = default;
    GameSceneResources(const GameSceneResources&) = delete;
    GameSceneResources& operator=(const GameSceneResources&) = delete;
    void prepare(d3scene::FrameData&,bool evaluate_procedurals = true);
    d3scene::PresentationRef publish(d3scene::FrameData);
};
// A UI-owned model producer has its own time, material selection and image.
// It never borrows the gameplay clock or emits immediate world geometry.
struct GameModelImage {
    int model = -1, custom_texture = -1;
    uint64_t identity = 0;
    double time = 0;
    d3scene::Transform placement;
    d3scene::Vec3 eye;
    d3scene::Rect destination;
    d3scene::ViewTarget target = d3scene::ViewTarget::Display;
    ScenePreviewLighting lighting;
};
void RenderGameModelImage(GameSceneResources&,const GameModelImage&);
void PrepareGameInspectionBanner(d3scene::FrameData&);
void PrepareGameDisplayLabels(d3scene::FrameData&,d3scene::Rect display);
void PrepareGameSceneLights(d3scene::FrameData&);
void PrepareGameTerrain(d3scene::FrameData&);
void PrepareGameSky(d3scene::FrameData&,bool advance_history = true);
void PrepareGameEffects(d3scene::FrameData&,const GameMainView* = nullptr);
void PrepareGameObjectEffects(d3scene::FrameData&);
void PrepareGameCameraEffects(d3scene::FrameData&,const GameMainView*);
void PrepareGameScorches(d3scene::FrameData&);
constexpr uint64_t SceneCockpitBase = 0x434f434b50495401ull;
constexpr uint64_t SceneCockpitLate = 0x434f434b50495402ull;
constexpr uint64_t SceneCockpitAfterGauges = 0x434f434b50495403ull;
constexpr uint64_t SceneCockpitGauges = 0x434f434b50495404ull;
constexpr uint64_t SceneCockpitMonitorBacking = 0x434f434b50495405ull;
constexpr uint64_t SceneCockpitText = 0x434f434b50495406ull;
constexpr uint64_t SceneCockpitPrimaryView = 0x434f434b50495407ull;
constexpr uint64_t SceneCockpitSecondaryView = 0x434f434b50495408ull;
constexpr uint64_t SceneReticle = 0x4855445245540001ull;
constexpr uint64_t SceneHUDItems = 0x4855444954450001ull;
constexpr uint64_t SceneHUDMessages = 0x4855444d53470001ull;
constexpr uint64_t SceneHUDStatus = 0x4855445354410001ull;
constexpr uint64_t SceneHUDDiagnostics = 0x4855444449410001ull;
constexpr uint64_t SceneDisplayLabels = 0x444953504c414201ull;
constexpr uint64_t SceneHUDAuxiliary = 0x4855444155580001ull;
constexpr uint64_t SceneViewImageProbe = 0x56494557494d4701ull;
constexpr uint64_t SceneInspectionBanner = 0x5445535442414e01ull;
constexpr uint64_t SceneCloseScreenEffects = 0x5745415448455201ull;
constexpr uint64_t SceneFrameScreenBlend = 0x53435245454e0001ull;
constexpr float SceneCockpitZoom = .56f;
void PrepareGameCockpitGauges(d3scene::FrameData&,const ModelTransforms&,const d3scene::Transform&,bool moving);
void PrepareGameCockpit(d3scene::FrameData&, bool advance,const d3scene::FrameData* previous,bool retain_materials,
    const d3scene::Transform& camera);
void PrepareGameReticle(d3scene::FrameData&,const HUDCanvasLayout&);
void PrepareGameHUD(d3scene::FrameData&,const HUDCanvasLayout&,bool advance,std::vector<d3scene::ViewImageRequest>&);
void PrepareGameHUDDiagnostics(d3scene::FrameData&,const HUDCanvasLayout&,const GameMainView&,bool advance);
void RenderPreparedReticle(const d3scene::Presentation&);
void RenderGameForegrounds(const d3scene::Presentation&,d3scene::ForegroundPhase,
    const d3scene::Presentation* overlays = nullptr);
void PrepareCockpitComposition(d3scene::FrameData&,d3scene::Rect viewport,float zoom);
// Independent captures publish their own scene without advancing cockpit/HUD
// animation or replacing the gameplay presentation's motion-history source.
d3scene::PresentationRef PrepareGamePresentation(bool advance = true,const GameMainView* = nullptr,
    const std::vector<FrameScreenBlend>* overlays = nullptr,const HUDCanvasLayout* hud_layout = nullptr);
// A game-owned post-observation publication. It owns HUD/module descriptions,
// never extracts another world or advances the world's temporal predecessor.
d3scene::PresentationRef PrepareGameOverlayPresentation(const d3scene::Presentation& world,
    const HUDCanvasLayout&,const GameMainView&,bool advance,std::vector<d3scene::ViewImageRequest>& world_images,const GameAuxiliarySchedule* auxiliary = nullptr);
void RenderGameSceneView(const d3scene::Presentation&, d3scene::View,
    SceneFeedbackTransaction* game_observations = nullptr);
bool SceneGeometryInspection();
void RenderModuleSceneView(object*, vector*, int, matrix*, float, bool);

d3scene::View MakeGameSceneView(d3scene::ViewKind kind, uint64_t history_key,
    const object* viewer, const vector& eye, int room, const matrix& orientation,
    float zoom, bool rear, d3scene::Rect viewport, d3scene::Rect projection_anchor);
