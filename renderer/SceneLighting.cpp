// Descent 3MASTERED - GPL-3.0-or-later
#include "SceneLighting.h"
#include "SceneGeometry.h"
#include "SceneTerrain.h"
#include <algorithm>
#include <cmath>

namespace d3scene {
Vec3 resolveModelAmbient(const ModelAmbientInput& input,Vec3 position,Vec3 constant) {
    if (input.source == ModelAmbientInput::Source::Constant) return constant;
    const auto volume = [](const RoomAssetRef& asset,float scalar,Vec3 position) {
        if (!asset || asset->volume().colors.empty()) return Vec3{1,1,1};
        const auto color = sampleVolume(asset->volume(),position);
        return Vec3{color.x*scalar,color.y*scalar,color.z*scalar};
    };
    Vec3 color;
    if (input.source == ModelAmbientInput::Source::Terrain) {
        const float scalar = sampleTerrainExposure(input.terrain->grid(),position,input.terrain_cell);
        color = {scalar,scalar,scalar};
    } else {
        color = volume(input.volume,input.volume_scalar,position);
        if (input.blend_previous) {
            const auto old = volume(input.previous_volume,input.previous_scalar,input.previous_position);
            const float t = input.previous_weight;
            color = {old.x*t+color.x*(1-t),old.y*t+color.y*(1-t),old.z*t+color.z*(1-t)};
        }
    }
    if (input.minimum > 0)
        color = {std::max(input.minimum,color.x),std::max(input.minimum,color.y),std::max(input.minimum,color.z)};
    if (input.clamp_after_multiplier)
        color = {std::min(1.f,color.x*input.multiplier),std::min(1.f,color.y*input.multiplier),std::min(1.f,color.z*input.multiplier)};
    return color;
}
float roomLightScalar(float time, uint8_t pulse, uint8_t offset, uint32_t room, bool strobe, bool flicker, bool editor) {
    if (editor) return 1;
    float scalar = 1;
    if (pulse) {
        const float half_period = std::max(pulse*.01f,.04f);
        const float clock = time+offset*.01f;
        const float phase = (clock-static_cast<int>(clock/(half_period*2))*(half_period*2))/half_period;
        // Preserve authored pulse arithmetic inside its physical range. Near
        // a period boundary, quotient/product rounding can put phase just
        // outside [0,2]; radiance must not become negative at the wrap.
        scalar = std::max(0.f,std::min(1.f,phase > 1 ? 2-phase : phase));
    }
    if (strobe && ((static_cast<int>(time*10)+room)%2)) scalar = 0;
    if (flicker && (visualNoise(time,room,3)&1u)) scalar = 0;
    return scalar;
}
Vec3 sampleVolume(const VolumeGrid& grid,Vec3 position) {
    if (grid.colors.empty()) return {1,1,1};
    return sampleVolume(VolumeGridView{grid.origin,grid.width,grid.height,grid.depth,grid.spacing,grid.colors.data()},position);
}
Vec3 sampleVolume(VolumeGridView grid,Vec3 position) {
    if (!grid.colors || !grid.width || !grid.height || !grid.depth || grid.spacing <= 0) return {1,1,1};
    const auto coordinate = [&](float p,float origin,uint32_t size) {
        return std::max(0.f,std::min((p-origin)/grid.spacing,static_cast<float>(size-1)));
    };
    const float x = coordinate(position.x,grid.origin.x,grid.width);
    const float y = coordinate(position.y,grid.origin.y,grid.height);
    const float z = coordinate(position.z,grid.origin.z,grid.depth);
    const uint32_t ix = static_cast<uint32_t>(x), iy = static_cast<uint32_t>(y), iz = static_cast<uint32_t>(z);
    const auto sample = [&](uint32_t dx,uint32_t dy,uint32_t dz) {
        const auto color = grid.colors[(std::min(iz+dz,grid.depth-1)*grid.height+std::min(iy+dy,grid.height-1))*grid.width+
            std::min(ix+dx,grid.width-1)];
        return Vec3{(color>>5)/7.f,((color>>2)&7)/7.f,(color&3)/3.f};
    };
    const auto mix = [](Vec3 a,Vec3 b,float t) { return Vec3{a.x*(1-t)+b.x*t,a.y*(1-t)+b.y*t,a.z*(1-t)+b.z*t}; };
    return mix(mix(mix(sample(0,0,0),sample(0,1,0),y-iy),mix(sample(1,0,0),sample(1,1,0),y-iy),x-ix),
        mix(mix(sample(0,0,1),sample(0,1,1),y-iy),mix(sample(1,0,1),sample(1,1,1),y-iy),x-ix),z-iz);
}
uint32_t visualNoise(double time, uint32_t key, uint32_t salt) {
    const double wrapped = std::fmod(std::floor(time*60.0),4294967296.0);
    uint32_t value = static_cast<uint32_t>(wrapped < 0 ? wrapped+4294967296.0 : wrapped) * 0x9e3779b9u;
    value ^= key*0x85ebca6bu; value ^= salt*0xc2b2ae35u;
    value ^= value >> 16; value *= 0x7feb352du; value ^= value >> 15; value *= 0x846ca68bu;
    return value ^ (value >> 16);
}
float lightAttenuation(const Light& light, Vec3 world) {
    const Vec3 delta{world.x-light.position.x,world.y-light.position.y,world.z-light.position.z};
    const float distance = std::sqrt(delta.x*delta.x+delta.y*delta.y+delta.z*delta.z);
    if (light.radius <= 0 || distance >= light.radius) return 0;
    float attenuation;
    if (light.area > 0) {
        float part = distance/light.radius; part *= part; part = 1-part*part;
        attenuation = light.area/(3.14159265f*distance*distance+light.area)*part*part;
    } else attenuation = std::pow(1-distance/light.radius,light.falloff);
    if (light.directional) {
        const float dot = distance > 1.e-6f ? (delta.x*light.direction.x+delta.y*light.direction.y+
            delta.z*light.direction.z)/distance : 1.f;
        attenuation *= std::max(0.f,(dot-light.cone)/std::max(1.e-6f,1-light.cone));
    }
    return attenuation;
}
namespace {
bool touchesBounds(const Light& light,const Bounds& b) {
    const float x = std::max(b.minimum.x-light.position.x,std::max(0.f,light.position.x-b.maximum.x));
    const float y = std::max(b.minimum.y-light.position.y,std::max(0.f,light.position.y-b.maximum.y));
    const float z = std::max(b.minimum.z-light.position.z,std::max(0.f,light.position.z-b.maximum.z));
    return x*x+y*y+z*z <= light.radius*light.radius;
}
enum class LightTarget { Receiver, Portal };
class LightSurface {
    MeshView mesh_;
    const MeshPolygon& polygon_;
    const Transform& transform_;
    Vec3 first_, normal_;
    Bounds bounds_;
    bool have_bounds_ = false, have_normal_ = false;
public:
    LightSurface(MeshView mesh,const MeshPolygon& polygon,const Transform& transform)
        : mesh_(mesh),polygon_(polygon),transform_(transform),
          first_(transformPoint(transform,mesh.positions[polygon.corners[0].vertex])) {}
    bool touches(const Light& light, LightTarget target) {
        // The ship's beam adds to baked light by cone and distance, not
        // receiver normal. Another camera can see the face while the ship
        // is behind it. A portal, however, is still a directed crossing.
        if (light.directional && (target == LightTarget::Portal || !light.headlight)) {
            if (!have_normal_) { normal_ = transformDirection(transform_,polygon_.normal); have_normal_ = true; }
            if (normal_.x*(light.position.x-first_.x)+normal_.y*(light.position.y-first_.y)+
                normal_.z*(light.position.z-first_.z) < 0) return false;
        }
        // Geometry depends on the placed surface, not the light. Build it once
        // for all candidates, but keep the cheap back-plane rejection first.
        if (!have_bounds_) {
            auto& low = bounds_.minimum; auto& high = bounds_.maximum;
            low = high = first_;
            for (const auto& corner : polygon_.corners) {
                const auto p = transformPoint(transform_,mesh_.positions[corner.vertex]);
                low.x = std::min(low.x,p.x); low.y = std::min(low.y,p.y); low.z = std::min(low.z,p.z);
                high.x = std::max(high.x,p.x); high.y = std::max(high.y,p.y); high.z = std::max(high.z,p.z);
            }
            have_bounds_ = true;
        }
        if (!touchesBounds(light,bounds_)) return false;
        // What shines to one side gives nothing to what lies wholly behind
        // it: a lamp on a wall lights neither that wall nor what is past it.
        // Said only of a beam no wider than the half of space it faces.
        if (light.directional && light.cone >= 0) {
            const auto& d = light.direction;
            const auto& low = bounds_.minimum; const auto& high = bounds_.maximum;
            const float ahead = d.x*((d.x > 0 ? high.x : low.x)-light.position.x)+d.y*((d.y > 0 ? high.y : low.y)-light.position.y)+
                d.z*((d.z > 0 ? high.z : low.z)-light.position.z);
            if (ahead <= 0) return false;
        }
        return true;
    }
};
}
void appendSurfaceLightIndices(const FrameData& data,LightCandidateRange candidates,
    MeshView mesh,const MeshPolygon& polygon,const Transform& transform,std::vector<int32_t>& output) {
    const auto lights = data.lightCandidates(candidates);
    if (lights.empty()) return;
    LightSurface surface(mesh,polygon,transform);
    for (const auto index : lights)
        if (surface.touches(data.lights[index],LightTarget::Receiver)) output.push_back(static_cast<int32_t>(index));
}
void prepareLightInfluences(FrameData& data) {
    auto& packed = data.light_candidate_indices;
    packed.clear();
    const auto startRange = [&] {
        if (packed.size() > UINT32_MAX) throw std::length_error("Too many light candidates");
        return LightCandidateRange{uint32_t(packed.size()),0};
    };
    const auto finishRange = [&](LightCandidateRange& range) {
        if (packed.size()-range.offset > UINT32_MAX) throw std::length_error("Too many light candidates");
        range.count = uint32_t(packed.size()-range.offset);
    };
    // Camera-anchored meshes cannot be spatially culled during view-independent
    // preparation. Keep the canonical light table; the shader evaluates range.
    auto exterior_models = startRange();
    for (size_t i = 0; i < data.lights.size(); ++i) packed.push_back(uint32_t(i));
    finishRange(exterior_models);
    for (auto& mesh : data.meshes) {
        mesh.surface.light_indices.clear();
        mesh.light_influences_prepared = true;
        mesh.light_candidates = mesh.surface.unlit ? LightCandidateRange{} : exterior_models;
    }
    SceneLookup<int32_t,size_t> rooms;
    rooms.reserve(data.rooms.size());
    for (size_t i = 0; i < data.rooms.size(); ++i) rooms.emplace(data.rooms[i].number,i);
    // Reachability is a dense light/room relation, not a separately allocated
    // hash node for every visited room. Traversal and all consumers share it.
    const size_t room_count = data.rooms.size();
    if (room_count && data.lights.size() > (std::numeric_limits<size_t>::max)()/room_count)
        throw std::length_error("Light reachability table overflow");
    static thread_local std::vector<uint8_t> reachable,exterior;
    reachable.assign(data.lights.size()*room_count,0);
    exterior.assign(data.lights.size(),0);
    static thread_local std::vector<size_t> queue;
    queue.reserve(room_count);
    const Transform identity{};
    for (size_t i = 0; i < data.lights.size(); ++i) {
        const auto& light = data.lights[i];
        queue.clear();
        const auto* origin = rooms.find(light.room);
        if (origin) { queue.push_back(origin->second); reachable[i*room_count+origin->second] = 1; }
        else { // Exterior policy remains conservative until terrain portals migrate.
            std::fill(reachable.begin()+i*room_count,reachable.begin()+(i+1)*room_count,1);
            exterior[i] = 1;
        }
        for (size_t next = 0; next < queue.size(); ++next) {
            const auto& room = data.rooms[queue[next]];
            exterior[i] |= room.exterior;
            for (const auto& portal : room.portals) {
                const auto* destination = rooms.find(portal.destination_room);
                if (!destination || reachable[i*room_count+destination->second]) continue;
                if (!LightSurface(MeshView(room.asset->geometry()),room.asset->geometry().polygons[portal.polygon],identity)
                        .touches(light,LightTarget::Portal)) continue;
                reachable[i*room_count+destination->second] = 1; queue.push_back(destination->second);
            }
        }
    }
    static thread_local std::vector<LightCandidateRange> room_models;
    room_models.resize(room_count);
    for (size_t r = 0; r < room_count; ++r) {
        auto& room = data.rooms[r];
        room.light_influences_prepared = true;
        auto& candidates = room.light_candidates;
        candidates = startRange();
        for (size_t i = 0; i < data.lights.size(); ++i) if (reachable[i*room_count+r] &&
            touchesBounds(data.lights[i],room.asset->bounds())) packed.push_back(uint32_t(i));
        finishRange(candidates);
        auto& models = room_models[r];
        models = startRange();
        for (size_t i = 0; i < data.lights.size(); ++i)
            if (reachable[i*room_count+r]) packed.push_back(uint32_t(i));
        finishRange(models);
    }
    for (auto& object : data.model_instances) {
      const auto* room = rooms.find(object.room);
      for (auto& model : data.variants(object)) {
        if (model.deferred_pose) {
            model.light_influences_prepared = true;
            model.light_candidates = object.room < 0 ? exterior_models : room ? room_models[room->second] : LightCandidateRange{};
            continue;
        }
        for (size_t part = 0; part < model.parts.size(); ++part) {
        auto& pose = model.parts[part];
        pose.light_influences_prepared = true;
        auto& candidates = pose.light_candidates;
        candidates = startRange();
        if (!pose.draw) continue;
        Bounds bounds;
        if (pose.vertices.empty())
            bounds = transformBounds(compose(object.current,pose.current),model.asset->geometry().parts[part].local_bounds);
        for (size_t i = 0; i < data.lights.size(); ++i)
            if ((object.room < 0 || (room && reachable[i*room_count+room->second])) &&
                (!pose.vertices.empty() || touchesBounds(data.lights[i],bounds))) packed.push_back(uint32_t(i));
        finishRange(candidates);
    }
    }
    }
    data.terrain.light_influences_prepared = true;
    if (data.terrain.asset) for (size_t patch = 0; patch < data.terrain.patches.size(); ++patch) {
        const auto& bounds = data.terrain.asset->patches()[patch].bounds;
        auto& candidates = data.terrain.patches[patch].light_candidates;
        candidates = startRange();
        for (size_t light = 0; light < data.lights.size(); ++light) {
            const auto& source = data.lights[light];
            if (!exterior[light]) continue;
            const auto axis = [](float p,float lo,float hi) { return p-std::max(lo,std::min(p,hi)); };
            const float x = axis(source.position.x,bounds.minimum.x,bounds.maximum.x);
            const float y = axis(source.position.y,bounds.minimum.y,bounds.maximum.y);
            const float z = axis(source.position.z,bounds.minimum.z,bounds.maximum.z);
            if (x*x+y*y+z*z <= source.radius*source.radius) packed.push_back(static_cast<uint32_t>(light));
        }
        finishRange(candidates);
    }
}
}
