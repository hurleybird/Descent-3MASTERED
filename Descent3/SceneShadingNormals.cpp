// Descent 3MASTERED - GPL-3.0-or-later
#include "SceneShadingNormals.h"
#include "SceneExtraction.h"
#include "room.h"
#include "args.h"
#include "gameloop.h"
#include "gametexture.h"
#include "SceneFixtureLights.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <unordered_map>
#include <vector>

// Which way each corner of each room face is taken to face for the angle a
// dynamic light meets it at. A rounded wall is built of flat faces, and lit
// by its faces' own normals the light steps at every edge between them. So
// where two faces share an edge and are turned from one another by no more
// than the crease, their corners at each end of it are one: and a corner
// takes the normals of all the faces it is made one with, each weighed by
// the angle it fills there. Both faces then carry the same direction all
// along the edge, and the light does not step across it; across a sharper
// edge nothing is shared, and a real corner stays sharp. Faces share an edge
// whether they are in one room or two, since rounded walls run on from room
// to room; an opening into the next room is not a surface, and neither lends
// a direction nor borrows one.
namespace {
float crease() {
    static const float degrees = [] {
        const int at = FindArg("-light-crease");
        return at && at+1 < MAX_ARGS ? std::max(0.f,std::min(float(std::atof(GameArgs[at+1])),89.f)) : 60.f;
    }();
    return degrees;
}
uint64_t Revision = 0;
std::vector<std::vector<d3scene::Vec3>> Normals;

void build() {
    const auto began = std::chrono::steady_clock::now();
    Revision = GameSceneGeometryRevision();
    Normals.assign(MAX_ROOMS,{});
    if (crease() <= 0) return;
    const float limit = std::cos(crease()*3.14159265f/180);
    // Rooms repeat the corners they share around an opening, and not always
    // to the last bit: corners nearer than half a cell are one place.
    constexpr float cell = .0625f;
    std::unordered_map<uint64_t,std::vector<uint32_t>> cells;
    std::vector<vector> places;
    const auto key = [](int x,int y,int z) {
        return uint64_t(uint32_t(x))*0x9e3779b97f4a7c15ull ^ uint64_t(uint32_t(y))*0xc2b2ae3d27d4eb4full ^
            uint64_t(uint32_t(z))*0x165667b19e3779f9ull;
    };
    const auto place = [&](const vector& p) {
        const float x = p.x/cell, y = p.y/cell, z = p.z/cell;
        const int bx = int(std::floor(x-.5f)), by = int(std::floor(y-.5f)), bz = int(std::floor(z-.5f));
        for (int corner = 0; corner < 8; ++corner) {
            const auto found = cells.find(key(bx+(corner&1),by+(corner>>1&1),bz+(corner>>2&1)));
            if (found == cells.end()) continue;
            for (const auto index : found->second) {
                const float dx = places[index].x-p.x, dy = places[index].y-p.y, dz = places[index].z-p.z;
                if (dx*dx+dy*dy+dz*dz <= cell*cell*.25f) return index;
            }
        }
        cells[key(int(std::floor(x)),int(std::floor(y)),int(std::floor(z)))].push_back(uint32_t(places.size()));
        places.push_back(p);
        return uint32_t(places.size()-1);
    };
    // Every corner of every face in the level, room after room and face after face.
    struct Corner { vector normal; float angle; uint32_t one; };
    struct Edge { uint64_t ends; uint32_t low, high; };
    std::vector<Corner> corners;
    std::vector<Edge> edges;
    std::vector<uint32_t> placed;
    // Diagnostic: the faces the level's own baked light was cast from.
    std::vector<uint32_t> owner, group, home; std::vector<uint8_t> emits; size_t coronas = 0, used_rooms = 0;
    for (int number = 0; number <= Highest_room_index; ++number) {
        const room& source = Rooms[number];
        if (!source.used) continue;
        placed.resize(source.num_verts); ++used_rooms;
        for (int i = 0; i < source.num_verts; ++i) placed[i] = place(source.verts[i]);
        for (int i = 0; i < source.num_faces; ++i) {
            const face& face = source.faces[i];
            const uint32_t first = uint32_t(corners.size());
            const uint32_t index = uint32_t(emits.size());
            const bool known = face.tmap >= 0 && face.tmap < MAX_TEXTURES;
            emits.push_back(known && GameFaceEmits(face));
            group.push_back(index); home.push_back(uint32_t(number)); coronas += (face.flags & FF_CORONA) != 0;
            for (int j = 0; j < face.num_verts; ++j) {
                const int next = (j+1)%face.num_verts;
                const vector& at = source.verts[face.face_verts[j]];
                const vector& before = source.verts[face.face_verts[(j+face.num_verts-1)%face.num_verts]];
                const vector& after = source.verts[face.face_verts[next]];
                const float ax = before.x-at.x, ay = before.y-at.y, az = before.z-at.z;
                const float bx = after.x-at.x, by = after.y-at.y, bz = after.z-at.z;
                const float cx = ay*bz-az*by, cy = az*bx-ax*bz, cz = ax*by-ay*bx;
                const float angle = std::atan2(std::sqrt(cx*cx+cy*cy+cz*cz),ax*bx+ay*by+az*bz);
                owner.push_back(index);
                corners.push_back({face.normal,face.portal_num == -1 && angle > 0 && std::isfinite(angle) ? angle : 0,first+j});
                const uint32_t a = placed[face.face_verts[j]], b = placed[face.face_verts[next]];
                if (face.portal_num != -1 || a == b) continue;
                if (a < b) edges.push_back({uint64_t(a)<<32|b,first+j,first+next});
                else edges.push_back({uint64_t(b)<<32|a,first+next,first+j});
            }
        }
    }
    const auto one = [&](uint32_t corner) {
        while (corners[corner].one != corner) corner = corners[corner].one = corners[corners[corner].one].one;
        return corner;
    };
    std::sort(edges.begin(),edges.end(),[](const Edge& a,const Edge& b) { return a.ends < b.ends; });
    // Edges no other face shares; and those shared, by how far their faces are turned from one another,
    // in steps of fifteen degrees up to ninety and then whatever is beyond.
    size_t alone = 0, steps[7] = {};
    for (size_t first = 0, last; first < edges.size(); first = last) {
        for (last = first+1; last < edges.size() && edges[last].ends == edges[first].ends; ++last) {}
        alone += last-first == 1;
        for (size_t a = first; a < last; ++a)
            for (size_t b = a+1; b < last; ++b) {
                const vector& m = corners[edges[a].low].normal; const vector& n = corners[edges[b].low].normal;
                const float facing = m.x*n.x+m.y*n.y+m.z*n.z;
                {
                    auto top = [&](uint32_t f) { while (group[f] != f) f = group[f] = group[group[f]]; return f; };
                    const uint32_t fa = owner[edges[a].low], fb = owner[edges[b].low];
                    if (emits[fa] && emits[fb]) group[top(fa)] = top(fb);
                }
                ++steps[std::min(6,int(std::acos(std::max(-1.f,std::min(facing,1.f)))*(12/3.14159265f)))];
                if (facing < limit) continue;
                corners[one(edges[a].low)].one = one(edges[b].low);
                corners[one(edges[a].high)].one = one(edges[b].high);
            }
    }
    {
        size_t faces = 0, fixtures = 0, rooms = 0, most = 0;
        std::vector<uint32_t> per(MAX_ROOMS,0);
        for (uint32_t f = 0; f < emits.size(); ++f) {
            if (!emits[f]) continue;
            ++faces;
            if (group[f] == f) { ++fixtures; ++per[home[f]]; }
        }
        std::vector<uint32_t> counts;
        for (const auto count : per) if (count) { ++rooms; most = std::max(most,size_t(count)); counts.push_back(count); }
        std::sort(counts.begin(),counts.end());
        AutomatedCaptureLog("emitting faces=%u of %u fixtures=%u rooms with any=%u of %u median per such room=%u most=%u coronas=%u",
            unsigned(faces),unsigned(emits.size()),unsigned(fixtures),unsigned(rooms),unsigned(used_rooms),
            unsigned(counts.empty() ? 0 : counts[counts.size()/2]),unsigned(most),unsigned(coronas));
    }
    std::vector<vector> sums(corners.size(),vector{0,0,0});
    for (uint32_t corner = 0; corner < corners.size(); ++corner) {
        auto& sum = sums[one(corner)];
        sum.x += corners[corner].normal.x*corners[corner].angle; sum.y += corners[corner].normal.y*corners[corner].angle;
        sum.z += corners[corner].normal.z*corners[corner].angle;
    }
    size_t turned = 0;
    uint32_t corner = 0;
    for (int number = 0; number <= Highest_room_index; ++number) {
        const room& source = Rooms[number];
        if (!source.used) continue;
        auto& normals = Normals[number];
        for (int i = 0; i < source.num_faces; ++i) {
            const face& face = source.faces[i];
            for (int j = 0; j < face.num_verts; ++j, ++corner) {
                const vector& sum = sums[one(corner)];
                const float length = std::sqrt(sum.x*sum.x+sum.y*sum.y+sum.z*sum.z);
                if (face.portal_num == -1 && length > 1.e-6f) normals.push_back({sum.x/length,sum.y/length,sum.z/length});
                else normals.push_back({face.normal.x,face.normal.y,face.normal.z});
                turned += normals.back().x*face.normal.x+normals.back().y*face.normal.y+normals.back().z*face.normal.z < .99985f;
                // A face that is itself a lamp carries its direction at twice the length, and where the
                // lamps light the rooms it is drawn lit.
                if (GameFaceEmits(face)) {
                    normals.back().x *= 2; normals.back().y *= 2; normals.back().z *= 2;
                }
            }
        }
    }
    AutomatedCaptureLog("shading normals crease=%.1f corners=%u places=%u turned=%u edges=%u alone=%u shared by fifteen degrees=%u,%u,%u,%u,%u,%u,%u ms=%.2f",
        crease(),unsigned(corners.size()),unsigned(places.size()),unsigned(turned),unsigned(edges.size()),unsigned(alone),
        unsigned(steps[0]),unsigned(steps[1]),unsigned(steps[2]),unsigned(steps[3]),unsigned(steps[4]),unsigned(steps[5]),unsigned(steps[6]),
        std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count());
}
const std::vector<d3scene::Vec3>& shading(int room) {
    if (Revision != GameSceneGeometryRevision()) build();
    return Normals[room];
}
}

void InstallGameRoomShadingNormals() { SetGameRoomShading(&shading); }
