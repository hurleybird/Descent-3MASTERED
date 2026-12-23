// Descent 3MASTERED - GPL-3.0-or-later
#pragma once
#include "SceneView.h"
#include <map>
#include <stdexcept>

namespace d3scene {
// Independent UI/export work cannot age the world's image cache. A world
// exposure retains its own products and the preceding exposure's storage;
// product readability still requires an exact publication ID match.
inline bool retainViewImageStorage(uint64_t cached,const FrameData& frame) {
    return !frame.temporal_predecessor || cached >= frame.sequence || cached == frame.temporal_predecessor;
}
inline bool sameSurfaceSelection(const View& a,const View& b) {
    return a.motion_composition == b.motion_composition && a.reflections == b.reflections && a.excluded_surfaces == b.excluded_surfaces &&
        a.excluded_objects == b.excluded_objects;
}
inline bool sameClipVolume(const View& a,const View& b) {
    return a.fog_path_origin == b.fog_path_origin && a.has_clip_plane == b.has_clip_plane && (!a.has_clip_plane ||
        (a.clip_plane.normal.x == b.clip_plane.normal.x && a.clip_plane.normal.y == b.clip_plane.normal.y &&
         a.clip_plane.normal.z == b.clip_plane.normal.z && a.clip_plane.constant == b.clip_plane.constant));
}
struct ViewHistorySample {
    uint64_t sequence = 0, lifetime = 0;
    View view;
    ViewMatrices current, previous;
    Transform previous_camera;
    ViewDeformation previous_deformation;
    bool previous_valid = false;
};
// Whether where a point was seen before can still be told from where it is seen now. A view that widens or narrows a little from
// one picture to the next, as with the afterburner and with zoom, is the same camera in motion: each picture is asked with its own
// projection. Only a leap from one width to another is a cut.
inline bool continuousProjection(const ViewHistorySample& a,const ViewHistorySample& b) {
    if (a.view.projection != b.view.projection) return false;
    auto prior = a.current.projection; const auto& now = b.current.projection;
    if (b.view.projection == ViewProjection::Perspective) for (const int scale : {0,5}) {
        if (!(prior[scale]*now[scale] > 0) || prior[scale] > now[scale]*1.25f || now[scale] > prior[scale]*1.25f) return false;
        prior[scale] = now[scale];
    }
    return prior == now;
}
// Image-space consumers receive a complete camera pair and its time/movement
// inputs. They may not reconstruct these from the most recent canvas draw.
struct ImageMotion {
    ViewHistorySample camera;
    float delta_time = 0, afterburner_factor = 0;
    Vec3 player_control_delta;
    bool valid = false, paused = false;
};
inline ImageMotion prepareImageMotion(const FrameData& frame,const ViewHistorySample& camera,
    const ImageMotion& completed) {
    if (camera.sequence != frame.sequence || camera.lifetime != frame.scene_lifetime ||
        camera.view.kind != ViewKind::Main || camera.view.collection != 0 || camera.view.target != ViewTarget::Scene ||
        camera.view.ordering != ViewOrdering::Depth || camera.view.projection != ViewProjection::Perspective)
        throw std::logic_error("Image motion requires this presentation's main camera");
    ImageMotion result;
    result.camera = camera; result.delta_time = frame.delta_time;
    result.afterburner_factor = frame.afterburner_factor;
    result.player_control_delta = frame.player_control_delta;
    result.valid = true; result.paused = frame.paused;
    // Pause repeats the last exposure, but never borrows it across a camera
    // switch, resize, cut, reload or changed paused camera.
    const auto& prior = completed.camera;
    if (frame.paused && completed.valid && !camera.view.camera_cut &&
        prior.lifetime == camera.lifetime &&
        (prior.sequence == camera.sequence || prior.sequence == frame.temporal_predecessor) &&
        prior.view.history_key == camera.view.history_key &&
        prior.view.collection == camera.view.collection &&
        prior.view.target == camera.view.target &&
        prior.view.ordering == camera.view.ordering &&
        prior.view.camera_owner == camera.view.camera_owner &&
        prior.view.camera_variant == camera.view.camera_variant &&
        sameClipVolume(prior.view,camera.view) &&
        sameSurfaceSelection(prior.view,camera.view) &&
        prior.view.world_deformation == camera.view.world_deformation &&
        prior.view.viewport.x == camera.view.viewport.x && prior.view.viewport.y == camera.view.viewport.y &&
        prior.view.viewport.width == camera.view.viewport.width && prior.view.viewport.height == camera.view.viewport.height &&
        prior.view.projection_anchor.x == camera.view.projection_anchor.x && prior.view.projection_anchor.y == camera.view.projection_anchor.y &&
        prior.view.projection_anchor.width == camera.view.projection_anchor.width && prior.view.projection_anchor.height == camera.view.projection_anchor.height &&
        prior.current.projection == camera.current.projection &&
        prior.current.view_projection == camera.current.view_projection) {
        result.camera.previous = prior.previous;
        result.camera.previous_deformation = prior.previous_deformation;
        result.camera.previous_camera = prior.previous_camera;
        result.camera.previous_valid = prior.previous_valid;
        result.delta_time = completed.delta_time;
        result.afterburner_factor = completed.afterburner_factor;
        result.player_control_delta = completed.player_control_delta;
    }
    return result;
}
// History advances only when a view has completed. Querying another view,
// constructing a preview, or replaying a pass cannot replace its predecessor.
class ViewHistory {
    std::map<std::pair<ViewKind,uint64_t>,ViewHistorySample> completed_;
    static bool sameRect(Rect a,Rect b) {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    }
    static bool compatible(const ViewHistorySample& a,const ViewHistorySample& b) {
        return a.lifetime == b.lifetime && a.view.camera_owner == b.view.camera_owner &&
            a.view.collection == b.view.collection &&
            a.view.target == b.view.target &&
            a.view.ordering == b.view.ordering &&
            a.view.camera_variant == b.view.camera_variant &&
            sameClipVolume(a.view,b.view) &&
            sameSurfaceSelection(a.view,b.view) &&
            sameRect(a.view.viewport,b.view.viewport) && sameRect(a.view.projection_anchor,b.view.projection_anchor) &&
            continuousProjection(a,b);
    }
public:
    void clear() { completed_.clear(); }
    size_t size() const { return completed_.size(); }
    ViewHistorySample prepare(const FrameData& frame,const View& view,const Camera& camera) const {
        ViewHistorySample result;
        result.sequence = frame.sequence; result.lifetime = frame.scene_lifetime;
        result.view = view; result.current = viewMatrices(camera); result.previous = result.current;
        result.previous_camera = camera.transform;
        result.previous_deformation = view.world_deformation;
        if (!view.temporal_history) return result;
        const auto found = completed_.find({view.kind,view.history_key});
        if (found == completed_.end()) return result;
        const auto& prior = found->second;
        if (prior.lifetime == result.lifetime && prior.sequence == result.sequence) {
            if (!compatible(prior,result) || prior.current.view_projection != result.current.view_projection ||
                prior.view.world_deformation != result.view.world_deformation ||
                prior.view.camera_cut != result.view.camera_cut)
                throw std::logic_error("A view history key was reused for a different camera in one presentation");
            result.previous = prior.previous; result.previous_valid = prior.previous_valid;
            result.previous_deformation = prior.previous_deformation;
            result.previous_camera = prior.previous_camera;
        } else if (!view.camera_cut && prior.sequence < result.sequence &&
            prior.sequence == frame.temporal_predecessor && compatible(prior,result)) {
            result.previous = prior.current; result.previous_valid = true;
            result.previous_deformation = prior.view.world_deformation;
            result.previous_camera = prior.view.camera;
        }
        return result;
    }
    void commit(const ViewHistorySample& sample) {
        if (!sample.view.temporal_history) return;
        const auto key = std::make_pair(sample.view.kind,sample.view.history_key);
        const auto found = completed_.find(key);
        if (found != completed_.end() && found->second.lifetime == sample.lifetime && found->second.sequence > sample.sequence)
            throw std::logic_error("Cannot advance view history with an older presentation");
        completed_[key] = sample;
    }
};
}
