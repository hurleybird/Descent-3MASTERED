// Descent 3MASTERED - GPL-3.0-or-later
#include "SceneFixtureLights.h"
#include "SceneExtraction.h"
#include "gametexture.h"
#include "args.h"
#include "config.h"
#include "gameloop.h"
#include "game.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cctype>
#include <string>
#include <unordered_map>
#include <vector>

// A lamp is taken as the game's own light-breaking code takes one (see
// DestroyLight): it shines with its texture's light colour times a quarter
// of its face's multiple, over its area, and what it gives a point falls as
// area/(pi*distance^2+area). That is the share of a matte disc's light that
// reaches a point facing it, and stays finite at the lamp itself.
namespace {
struct Fixture {
    int room, face;          // one of its faces, to ask whether it has been shot out
    vector centre, normal;
    float area, r, g, b;
};
uint64_t Revision = ~0ull;
std::vector<Fixture> Fixtures;

float setting(const char* name, float fallback, float low, float high) {
    const int at = FindArg(const_cast<char*>(name));
    return at && at+1 < MAX_ARGS ? std::max(low,std::min(float(std::atof(GameArgs[at+1])),high)) : fallback;
}
// How far a group of faces may stretch and still be one lamp. A long strip
// lights what is near it as a row of lamps does, not as one at its middle.
constexpr float Stretch = 16;
// How far off the wall a lamp's light is taken to start.
constexpr float Lift = .25f;

void build() {
    Revision = GameSceneGeometryRevision();
    Fixtures.clear();
    size_t faces = 0, flagged = 0;
    struct Part { int face; vector centre, low, high; float area; int one; };
    std::vector<Part> parts;
    std::unordered_map<uint64_t,int> edges;
    std::vector<vector> corners;
    for (int number = 0; number <= Highest_room_index; ++number) {
        const room& source = Rooms[number];
        if (!source.used) continue;
        parts.clear(); edges.clear();
        const auto one = [&](int part) {
            while (parts[part].one != part) part = parts[part].one = parts[parts[part].one].one;
            return part;
        };
        for (int i = 0; i < source.num_faces; ++i) {
            const face& face = source.faces[i];
            if (!GameFaceEmits(face) || face.num_verts < 3) continue;
            corners.resize(face.num_verts);
            Part part{i,{},source.verts[face.face_verts[0]],source.verts[face.face_verts[0]],0,int(parts.size())};
            for (int j = 0; j < face.num_verts; ++j) {
                const vector& v = corners[j] = source.verts[face.face_verts[j]];
                part.low = {std::min(part.low.x,v.x),std::min(part.low.y,v.y),std::min(part.low.z,v.z)};
                part.high = {std::max(part.high.x,v.x),std::max(part.high.y,v.y),std::max(part.high.z,v.z)};
            }
            part.area = vm_GetCentroid(&part.centre,corners.data(),face.num_verts);
            if (!(part.area > 0) || !std::isfinite(part.area)) continue;
            ++faces; flagged += (GameTextures[face.tmap].flags & TF_LIGHT) != 0;
            parts.push_back(part);
            // Faces that share an edge, a texture and very nearly a plane are one lamp, while it stays small.
            for (int j = 0; j < face.num_verts; ++j) {
                const uint32_t a = uint32_t(face.face_verts[j]), b = uint32_t(face.face_verts[(j+1)%face.num_verts]);
                const uint64_t key = uint64_t(std::min(a,b))<<32|std::max(a,b);
                const auto found = edges.find(key);
                if (found == edges.end()) { edges.emplace(key,int(parts.size()-1)); continue; }
                const int mine = one(int(parts.size()-1)), other = one(found->second);
                if (mine == other) continue;
                const auto& that = source.faces[parts[found->second].face];
                if (that.tmap != face.tmap || that.light_multiple != face.light_multiple ||
                    that.normal.x*face.normal.x+that.normal.y*face.normal.y+that.normal.z*face.normal.z < .985f) continue;
                const vector low{std::min(parts[mine].low.x,parts[other].low.x),std::min(parts[mine].low.y,parts[other].low.y),
                    std::min(parts[mine].low.z,parts[other].low.z)};
                const vector high{std::max(parts[mine].high.x,parts[other].high.x),std::max(parts[mine].high.y,parts[other].high.y),
                    std::max(parts[mine].high.z,parts[other].high.z)};
                const float dx = high.x-low.x, dy = high.y-low.y, dz = high.z-low.z;
                if (dx*dx+dy*dy+dz*dz > Stretch*Stretch) continue;
                parts[mine].one = other; parts[other].low = low; parts[other].high = high;
            }
        }
        const size_t first = Fixtures.size();
        std::vector<int> index(parts.size(),-1);
        for (int p = 0; p < int(parts.size()); ++p) {
            const int root = one(p);
            if (index[root] < 0) {
                index[root] = int(Fixtures.size());
                Fixtures.push_back({number,parts[root].face,{0,0,0},{0,0,0},0,0,0,0});
            }
            auto& fixture = Fixtures[index[root]];
            const face& face = source.faces[parts[p].face];
            const float area = parts[p].area, strength = area*face.light_multiple*.25f;
            fixture.centre.x += parts[p].centre.x*area; fixture.centre.y += parts[p].centre.y*area; fixture.centre.z += parts[p].centre.z*area;
            fixture.normal.x += face.normal.x*area; fixture.normal.y += face.normal.y*area; fixture.normal.z += face.normal.z*area;
            fixture.r += GameTextures[face.tmap].r*strength; fixture.g += GameTextures[face.tmap].g*strength;
            fixture.b += GameTextures[face.tmap].b*strength;
            fixture.area += area;
        }
        for (size_t i = first; i < Fixtures.size(); ++i) {
            auto& f = Fixtures[i];
            const float length = std::sqrt(f.normal.x*f.normal.x+f.normal.y*f.normal.y+f.normal.z*f.normal.z);
            f.centre.x /= f.area; f.centre.y /= f.area; f.centre.z /= f.area;
            f.r /= f.area; f.g /= f.area; f.b /= f.area;
            if (length > 1.e-6f) { f.normal.x /= length; f.normal.y /= length; f.normal.z /= length; }
            else f.normal = source.faces[f.face].normal;
        }
    }
    float brightest = 0, largest = 0, total = 0;
    std::vector<float> areas, strengths;
    for (const auto& f : Fixtures) {
        brightest = std::max(brightest,std::max(f.r,std::max(f.g,f.b))); largest = std::max(largest,f.area); total += f.area;
        areas.push_back(f.area); strengths.push_back(std::max(f.r,std::max(f.g,f.b)));
    }
    std::sort(areas.begin(),areas.end()); std::sort(strengths.begin(),strengths.end());
    AutomatedCaptureLog("fixtures=%u from faces=%u (texture marked as light=%u) area median=%.2f largest=%.2f total=%.0f strength median=%.3f brightest=%.3f",
        unsigned(Fixtures.size()),unsigned(faces),unsigned(flagged),areas.empty() ? 0.f : areas[areas.size()/2],largest,total,
        strengths.empty() ? 0.f : strengths[strengths.size()/2],brightest);
}
}

bool GameFixtureLightsWanted() {
    // A choice made in the menu may wait for what it needs: until then the lamps still light the world.
    return Render_preferred_state.per_pixel_lighting && ((Render_preferred_state.lamp_lighting && Render_preferred_state.dynamic_shadows) || rend_LampsShown());
}
bool GameFaceEmits(const face& face) {
    if (face.portal_num != -1 || face.tmap < 0 || face.tmap >= MAX_TEXTURES || face.light_multiple == 0) return false;
    const auto& look = GameTextures[face.tmap];
    return look.r > 0 || look.g > 0 || look.b > 0;
}
void AppendGameFixtureLights(d3scene::FrameData& frame) {
    frame.lamps_out.clear();
    if (!GameFixtureLightsWanted()) return;
    if (Revision != GameSceneGeometryRevision()) build();
    // What a lamp's stated strength is multiplied by; the strength below which its light is left out, which
    // sets how far it reaches; and how much farther off than its reach a lamp may be and still be lit.
    // The scale is the one at which a room lit by its lamps comes out about as bright as its baked light had it.
    static const float scale = setting("-fixture-scale",.59f,0,1000), floor = setting("-fixture-floor",.02f,.0005f,1),
        range = setting("-fixture-range",300,0,100000);
    // Inspection: only the lamps whose texture's name holds this.
    static const char* only = FindArg("-fixture-only") && FindArg("-fixture-only")+1 < MAX_ARGS ? GameArgs[FindArg("-fixture-only")+1] : nullptr;
    // Inspection: from a stated frame of a capture on, the stated number of lamps nearest the watcher count as shot out.
    static const int test_out = int(setting("-capture-lamps-out",0,0,100000)), test_from = int(setting("-capture-lamps-out-from",30,0,100000));
    static std::vector<uint8_t> test_gone;
    if (test_out && frame.has_shadow_focus && test_gone.size() != Fixtures.size() && AutomatedCaptureFrameIndex() >= test_from) {
        test_gone.assign(Fixtures.size(),0);
        std::vector<std::pair<float,size_t>> order;
        for (size_t i = 0; i < Fixtures.size(); ++i) {
            const float x = Fixtures[i].centre.x-frame.shadow_focus.x, y = Fixtures[i].centre.y-frame.shadow_focus.y, z = Fixtures[i].centre.z-frame.shadow_focus.z;
            order.push_back({x*x+y*y+z*z,i});
        }
        std::sort(order.begin(),order.end());
        for (size_t i = 0; i < order.size() && i < size_t(test_out); ++i) test_gone[order[i].second] = 1;
    }
    unsigned lit = 0;
    float farthest = 0;
    for (size_t i = 0; i < Fixtures.size(); ++i) {
        const auto& f = Fixtures[i];
        if (!Rooms[f.room].used || f.face >= Rooms[f.room].num_faces || (Rooms[f.room].faces[f.face].flags & FF_DESTROYED) ||
            (i < test_gone.size() && test_gone[i])) { frame.lamps_out.push_back(uint32_t(i)); continue; }
        if (only) {
            std::string name = GameTextures[Rooms[f.room].faces[f.face].tmap].name, wanted = only;
            for (auto& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
            for (auto& c : wanted) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (name.find(wanted) == std::string::npos) continue;
        }
        const float peak = scale*std::max(f.r,std::max(f.g,f.b));
        // Where peak*area/(pi*distance^2+area) comes down to the floor.
        const float reach = std::min(std::sqrt(std::max(peak*f.area/floor-f.area,0.f)/3.14159265f),400.f);
        if (!(reach > 2)) continue;
        if (frame.has_shadow_focus) {
            const float dx = f.centre.x-frame.shadow_focus.x, dy = f.centre.y-frame.shadow_focus.y, dz = f.centre.z-frame.shadow_focus.z;
            if (dx*dx+dy*dy+dz*dz > (reach+range)*(reach+range)) continue;
        }
        d3scene::Light light;
        light.id = {d3scene::LightSource::Fixture,uint64_t(i),0};
        light.room = f.room;
        light.position = {f.centre.x+f.normal.x*Lift,f.centre.y+f.normal.y*Lift,f.centre.z+f.normal.z*Lift};
        light.radius = reach; light.area = f.area;
        light.color = {scale*f.r,scale*f.g,scale*f.b};
        // It shines to the side it faces, most straight ahead and not at all along its own wall.
        light.directional = true; light.direction = {f.normal.x,f.normal.y,f.normal.z}; light.cone = 0;
        light.source_radius = std::max(.15f,std::min(std::sqrt(f.area/3.14159265f),3.f));
        light.specular_strength = Render_per_pixel_dynamic_specular_strength;
        frame.lights.push_back(light);
        ++lit; farthest = std::max(farthest,reach);
    }
    frame.lamp_epoch = uint32_t(Revision)+1;
    if (AutomatedCapturePending() && frame.has_shadow_focus) {
        // The lamps that give the watcher's own place the most, for a look at what the level states.
        struct Rank { float given; size_t fixture; float distance; };
        std::vector<Rank> ranks;
        for (size_t i = 0; i < Fixtures.size(); ++i) {
            const auto& f = Fixtures[i];
            const float dx = f.centre.x-frame.shadow_focus.x, dy = f.centre.y-frame.shadow_focus.y, dz = f.centre.z-frame.shadow_focus.z;
            const float square = dx*dx+dy*dy+dz*dz;
            ranks.push_back({std::max(f.r,std::max(f.g,f.b))*f.area/(3.14159265f*square+f.area),i,std::sqrt(square)});
        }
        std::sort(ranks.begin(),ranks.end(),[](const Rank& a,const Rank& b) { return a.given > b.given; });
        for (size_t i = 0; i < ranks.size() && i < 24; ++i) {
            const auto& f = Fixtures[ranks[i].fixture];
            const face& face = Rooms[f.room].faces[f.face];
            AutomatedCaptureLog("fixture rank=%u gives=%.3f distance=%.1f area=%.1f colour=%.1f,%.1f,%.1f multiple=%u room=%d texture=%s",unsigned(i),
                ranks[i].given,ranks[i].distance,f.area,f.r,f.g,f.b,unsigned(face.light_multiple),f.room,GameTextures[face.tmap].name);
        }
    }
    if (AutomatedCapturePending())
        AutomatedCaptureLog("fixture lights lit=%u of %u scale=%.3f floor=%.4f range=%.0f farthest reach=%.1f",lit,unsigned(Fixtures.size()),
            scale,floor,range,farthest);
}
