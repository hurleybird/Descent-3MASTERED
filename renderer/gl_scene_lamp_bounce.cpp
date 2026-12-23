// Descent 3MASTERED - GPL-3.0-or-later
//
// Bounced light: what the mine's surfaces give one another.
//
// A wall lit by a lamp lights what faces it. How much of what one place sees
// is which other place is a matter of where the walls stand, and they stand
// still: it is found once, by following rays, and kept. Every face of the
// mine is set with a coarse grid of points, and each point remembers which
// points its rays came to: its links. The light that arrives at a point by
// way of the walls is then the mean of what its links give back, a sum of a
// few dozen reads with no ray followed, and may be worked out again whenever
// any light changes, for as many bounces as are wanted.
//
//   links     followed once for each room, the nearest first, so many a frame
//   direct    what the lamps give each point: the kept light (see
//             gl_scene_lamp_cache.cpp) averaged over the point's surroundings
//   gather    each point's mean over its links, evened out over its
//             neighbours on the same surface, whichever faces they are of;
//             what it gives back is its surface's own colour times all the
//             light it has
//
// The gathered light lies in one small texture, a patch to a face, that the
// receiving shader reads once a pixel beside the lamps' kept light. It holds
// no edges finer than its points stand apart, and bounced light has none.
//
// What moves is lit by the same light. For each such thing in reach rays are
// followed from its middle every frame, a few dozen spread over all
// directions, and what they come to is kept as the light from everywhere and
// the way it leans, eased from frame to frame.
#include "gl_local.h"
#include "gameloop.h"
#include "args.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

extern int Last_texel_unit_set;

namespace {
using d3scene::Vec3;
float BounceSetting(const char* name,float fallback,float low,float high) {
    const int at = FindArg(const_cast<char*>(name));
    return at && at+1 < MAX_ARGS ? std::max(low,std::min(float(std::atof(GameArgs[at+1])),high)) : fallback;
}
Vec3 Plus(Vec3 a,Vec3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
Vec3 Minus(Vec3 a,Vec3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
Vec3 Times(Vec3 a,float s) { return {a.x*s,a.y*s,a.z*s}; }
float Dot(Vec3 a,Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
Vec3 Cross(Vec3 a,Vec3 b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
Vec3 Unit(Vec3 a,Vec3 fallback) { const float l = std::sqrt(Dot(a,a)); return l > 1.e-12f ? Times(a,1/l) : fallback; }
float Bits(uint32_t value) { float out; std::memcpy(&out,&value,sizeof(out)); return out; }
// Whether light meets a surface at all: glass, water and glows let it by. One
// drawn from a picture with holes stops as much as the picture covers.
bool Met(const d3scene::SurfaceBinding& surface) { return surface.draw_surface && surface.material.writesSolidDepth(); }
// Whether a room and a door in it touch, or all but.
bool Overlap(const d3scene::Bounds& r,const d3scene::Bounds& o) {
    return r.minimum.x < o.maximum.x+1 && r.maximum.x > o.minimum.x-1 && r.minimum.y < o.maximum.y+1 && r.maximum.y > o.minimum.y-1 &&
        r.minimum.z < o.maximum.z+1 && r.maximum.z > o.minimum.z-1;
}

// The mean of a picture's colour as light is given back: a texture says what
// a surface looks like on a screen, which is about the root of what it gives.
struct Look { Vec3 gives; float open; };
Look MeanLook(const d3scene::ImageAsset& image) {
    size_t level = 0;
    while (level+1 < image.mipCount() && image.extent(level).width*image.extent(level).height > 1024) ++level;
    const auto& bytes = image.pixels(level);
    const size_t count = size_t(image.extent(level).width)*image.extent(level).height;
    double r = 0, g = 0, b = 0, weight = 0;
    for (size_t i = 0; i < count; ++i) {
        float red, green, blue, alpha = 1;
        if (image.format() == d3scene::ImageFormat::RGBA8) {
            if (bytes.size() < i*4+4) break;
            red = bytes[i*4]/255.f; green = bytes[i*4+1]/255.f; blue = bytes[i*4+2]/255.f; alpha = bytes[i*4+3]/255.f;
        } else {
            if (bytes.size() < i*2+2) break;
            uint16_t texel; std::memcpy(&texel,bytes.data()+i*2,2);
            if (image.format() == d3scene::ImageFormat::ARGB4444) {
                red = float(texel>>8&15)/15; green = float(texel>>4&15)/15; blue = float(texel&15)/15;
            } else {
                red = float(texel>>10&31)/31; green = float(texel>>5&31)/31; blue = float(texel&31)/31; alpha = texel&0x8000 ? 1.f : 0.f;
            }
        }
        r += red*red*alpha; g += green*green*alpha; b += blue*blue*alpha; weight += alpha;
    }
    if (!(weight > 0)) return {{0,0,0},0};
    return {{float(r/weight),float(g/weight),float(b/weight)},0};
}

// A surface with no picture, by its colour.
Look PlainLook(const d3scene::SurfaceBinding& s) { return {{s.base_color.x*s.base_color.x,s.base_color.y*s.base_color.y,s.base_color.z*s.base_color.z},0}; }

// The mine as rays meet it: a tree of boxes over its solid faces' triangles.
struct Triangle { Vec3 a, b, c; uint32_t face; bool both; float open; };
struct Node { float low_a[3]; int32_t child_a; float high_a[3]; float spare_a; float low_b[3]; int32_t child_b; float high_b[3]; float spare_b; };
static_assert(sizeof(Node) == 64,"Bounce tree node layout");
struct Box {
    Vec3 low{1.e30f,1.e30f,1.e30f}, high{-1.e30f,-1.e30f,-1.e30f};
    void add(Vec3 p) {
        low = {std::min(low.x,p.x),std::min(low.y,p.y),std::min(low.z,p.z)};
        high = {std::max(high.x,p.x),std::max(high.y,p.y),std::max(high.z,p.z)};
    }
    void add(const Box& b) { if (b.low.x <= b.high.x) { add(b.low); add(b.high); } }
    float area() const {
        if (low.x > high.x) return 0;
        const float x = high.x-low.x, y = high.y-low.y, z = high.z-low.z;
        return x*y+y*z+z*x;
    }
};
float Along(Vec3 v,int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }
class Tree {
public:
    std::vector<Node> nodes;
    std::vector<uint32_t> order;
    unsigned depth = 0;
    explicit Tree(const std::vector<Triangle>& triangles) {
        boxes.resize(triangles.size()); order.resize(triangles.size());
        for (size_t i = 0; i < triangles.size(); ++i) {
            boxes[i].add(triangles[i].a); boxes[i].add(triangles[i].b); boxes[i].add(triangles[i].c); order[i] = uint32_t(i);
        }
        nodes.reserve(triangles.size());
        nodes.push_back({});
        Box all; for (const auto& box : boxes) all.add(box);
        split(0,0,uint32_t(order.size()),all,1);
    }
private:
    static constexpr uint32_t Leaf = 4;
    static constexpr int Bins = 16;
    std::vector<Box> boxes;
    // A leaf is told apart by its sign: its first triangle and, in the low three bits, one less than how many.
    static int32_t leaf(uint32_t first,uint32_t count) { return -int32_t((first<<3|(count-1))+1); }
    void split(uint32_t node,uint32_t first,uint32_t count,const Box& bounds,unsigned level) {
        depth = std::max(depth,level);
        uint32_t half = count/2;
        Box low, high;
        if (count >= 2) {
            Box middles;
            for (uint32_t i = first; i < first+count; ++i) middles.add(middle(order[i]));
            float best = 1.e30f; int best_axis = -1, best_bin = 0;
            for (int axis = 0; axis < 3 && level < 40; ++axis) {
                const float from = Along(middles.low,axis), extent = Along(middles.high,axis)-from;
                if (!(extent > 1.e-5f)) continue;
                Box bin[Bins]; uint32_t held[Bins]{};
                for (uint32_t i = first; i < first+count; ++i) {
                    const int at = std::min(Bins-1,int((Along(middle(order[i]),axis)-from)/extent*Bins));
                    bin[at].add(boxes[order[i]]); ++held[at];
                }
                float right[Bins]; Box sum; uint32_t number = 0;
                for (int b = Bins-1; b > 0; --b) { sum.add(bin[b]); number += held[b]; right[b] = sum.area()*number; }
                sum = {}; number = 0;
                for (int b = 0; b+1 < Bins; ++b) {
                    sum.add(bin[b]); number += held[b];
                    if (!number || number == count) continue;
                    const float cost = sum.area()*number+right[b+1];
                    if (cost < best) { best = cost; best_axis = axis; best_bin = b; }
                }
            }
            if (best_axis >= 0) {
                const float from = Along(middles.low,best_axis), extent = Along(middles.high,best_axis)-from;
                const auto cut = std::partition(order.begin()+first,order.begin()+first+count,[&](uint32_t t) {
                    return std::min(Bins-1,int((Along(middle(t),best_axis)-from)/extent*Bins)) <= best_bin;
                });
                half = uint32_t(cut-(order.begin()+first));
            }
        }
        for (uint32_t i = first; i < first+half; ++i) low.add(boxes[order[i]]);
        for (uint32_t i = first+half; i < first+count; ++i) high.add(boxes[order[i]]);
        const auto child = [&](uint32_t from,uint32_t number,const Box& box) -> int32_t {
            if (!number) return leaf(0,1);  // its box is empty and never met
            if (number <= Leaf) return leaf(from,number);
            const uint32_t next = uint32_t(nodes.size());
            nodes.push_back({});
            split(next,from,number,box,level+1);
            return int32_t(next);
        };
        const int32_t a = child(first,half,low), b = child(first+half,count-half,high);
        auto& out = nodes[node];
        out = {{low.low.x,low.low.y,low.low.z},a,{low.high.x,low.high.y,low.high.z},0,
            {high.low.x,high.low.y,high.low.z},b,{high.high.x,high.high.y,high.high.z},0};
        (void)bounds;
    }
    Vec3 middle(uint32_t t) const { return Times(Plus(boxes[t].low,boxes[t].high),.5f); }
};

// What every program here shares: the records, light packed small, and a ray's way through the tree.
const char* const BounceSource = R"GLSL(
layout(local_size_x=64) in;
const uint Nothing = 0xffffffffu;
struct Patch {
    vec4 origin;    // a corner of the face, and the first of its points
    vec4 across, up;    // from there to a point's place in the face's grid
    vec4 sheet;     // where the kept light of the grid's first point lies in its sheet, and a step's length there
    vec4 look;      // the share of light its surface gives back, and which sheet
    vec4 plane;     // the way it faces
    uvec4 size;     // points across and up, and where they lie in the gathered light
};
struct Point { vec4 place; vec4 facing; };  // with each: the face's patch; its place in the grid, across and up
layout(std430,binding=1) readonly buffer Patches { Patch patches[]; };
layout(std430,binding=2) readonly buffer Points { Point points[]; };
vec3 unpackLight(uint v) {
    return vec3(uvec3(v,v>>9,v>>18)&511u)*exp2(float(v>>27)-24.0);
}
// How far each door stands open, by the number a link names it by; nothing's is one.
uniform vec4 doors[DOORS];
float doorway(uint door) { return doors[door>>2][door&3u]; }
uint packLight(vec3 c) {
    c = clamp(c,vec3(0),vec3(65408.0));
    float most = max(c.r,max(c.g,c.b));
    float power = max(-16.0,floor(log2(max(most,1.e-20))))+16.0;
    float unit = exp2(power-24.0);
    if (floor(most/unit+.5) == 512.0) { unit *= 2.0; power += 1.0; }
    uvec3 n = uvec3(floor(c/unit+.5));
    return n.r|n.g<<9|n.b<<18|uint(power)<<27;
}
)GLSL";
const char* const BounceRays = R"GLSL(
struct Node { vec3 low_a; int child_a; vec3 high_a; float spare_a; vec3 low_b; int child_b; vec3 high_b; float spare_b; };
layout(std430,binding=3) readonly buffer Nodes { Node nodes[]; };
layout(std430,binding=4) readonly buffer Triangles { vec4 triangles[]; };  // a corner and its face; two edges, whether it is met from both sides, and how much of it is holes
int bounce_stack[40];
uint scramble(uint v) { v = (v^61u)^(v>>16); v *= 9u; v ^= v>>4; v *= 0x27d4eb2du; return v^(v>>15); }
float share(uint v) { return float(v>>8)*(1.0/16777216.0); }
uint ray_door;  // the first door the last ray went through on its way, or nothing
// The first solid face a ray meets, fronts alone unless a face has two: its number, or nothing.
uint followRay(vec3 from,vec3 way,out float reached) {
    vec3 over = 1.0/mix(way,vec3(1.e-9),lessThan(abs(way),vec3(1.e-9)));
    reached = 1.e30;
    uint face = Nothing;
    float door_at = 1.e30;
    ray_door = 0u;
    int held = 0, at = 0;
    for (;;) {
        if (at >= 0) {
            vec3 a0 = (nodes[at].low_a-from)*over, a1 = (nodes[at].high_a-from)*over;
            vec3 b0 = (nodes[at].low_b-from)*over, b1 = (nodes[at].high_b-from)*over;
            vec3 an = min(a0,a1), af = max(a0,a1), bn = min(b0,b1), bf = max(b0,b1);
            float a_near = max(max(an.x,an.y),max(an.z,0.0)), a_far = min(min(af.x,af.y),min(af.z,reached));
            float b_near = max(max(bn.x,bn.y),max(bn.z,0.0)), b_far = min(min(bf.x,bf.y),min(bf.z,reached));
            bool a = a_near <= a_far, b = b_near <= b_far;
            int child_a = nodes[at].child_a, child_b = nodes[at].child_b;
            if (a && b) {
                bool first = a_near <= b_near;
                if (held < 40) bounce_stack[held++] = first ? child_b : child_a;
                at = first ? child_a : child_b;
                continue;
            }
            if (a) { at = child_a; continue; }
            if (b) { at = child_b; continue; }
        } else {
            uint leaf = uint(-at)-1u, first = leaf>>3, last = first+(leaf&7u);
            for (uint t = first; t <= last; ++t) {
                vec4 corner = triangles[t*3u], ab = triangles[t*3u+1u], ac = triangles[t*3u+2u];
                vec3 p = cross(way,ac.xyz);
                float turned = dot(ab.xyz,p);
                if (ab.w != 0.0 ? abs(turned) < 1.e-12 : turned < 1.e-12) continue;
                float one = 1.0/turned;
                vec3 s = from-corner.xyz;
                float u = dot(s,p)*one;
                if (u < 0.0 || u > 1.0) continue;
                vec3 q = cross(s,ab.xyz);
                float v = dot(way,q)*one;
                if (v < 0.0 || u+v > 1.0) continue;
                float t_hit = dot(ac.xyz,q)*one;
                if (t_hit <= 0.0 || t_hit >= reached) continue;
                // Of the rays that come to a grating, as many go by as it has holes.
                if (ac.w > 0.0 && share(scramble(floatBitsToUint(way.x)^floatBitsToUint(from.y)*0x9e3779b9u^floatBitsToUint(way.z)*0x85ebca6bu^t)) < ac.w) continue;
                uint of = floatBitsToUint(corner.w);
                if (of >= 0x80000000u && of != Nothing) { if (t_hit < door_at) { door_at = t_hit; ray_door = of&255u; } }
                else { reached = t_hit; face = of; }
            }
        }
        if (held == 0) { if (door_at >= reached) ray_door = 0u; return face; }
        at = bounce_stack[--held];
    }
}
// The point of a face's grid nearest a place on it.
uint nearestPoint(uint face,vec3 place) {
    if (face == Nothing) return Nothing;
    vec3 from = place-patches[face].origin.xyz;
    vec2 grid = vec2(dot(from,patches[face].across.xyz)+patches[face].across.w,dot(from,patches[face].up.xyz)+patches[face].up.w);
    uvec2 size = patches[face].size.xy;
    uvec2 cell = uvec2(clamp(ivec2(floor(grid+.5)),ivec2(0),ivec2(size)-1));
    return floatBitsToUint(patches[face].origin.w)+cell.y*size.x+cell.x;
}
)GLSL";
const char* const BounceLink = R"GLSL(
layout(std430,binding=5) writeonly buffer Links { uint links[]; };
uniform uint first, count;
uniform float apart;    // how far apart the points stand
// The point standing about so far off along the surface, reached over open
// ground and facing much the same way; or this one, where there is none.
uint neighbour(uint n,vec3 place,vec3 facing,vec3 plane,vec3 along,float far) {
    float lift = .25*far, reached;
    vec3 way = along*far+plane*lift;
    float whole = length(way);
    followRay(place,way/whole,reached);
    if (reached < whole) return n;
    vec3 over = place+way;
    uint met = followRay(over,-plane,reached);
    if (met == Nothing || reached > lift*2.5) return n;
    uint other = nearestPoint(met,over-plane*reached);
    if (other == Nothing || dot(points[other].facing.xyz,facing) < .8) return n;
    vec3 off = points[other].place.xyz-place;
    return dot(off,off) < 4.0*far*far ? other : n;
}
void main() {
    if (gl_GlobalInvocationID.x >= count) return;
    uint n = first+gl_GlobalInvocationID.x;
    vec4 place = points[n].place;
    vec3 facing = points[n].facing.xyz;
    Patch face = patches[floatBitsToUint(place.w)];
    // The face's own plane: a ray let go along a direction the surface only
    // seems to have must not start into the wall.
    vec3 plane = face.plane.xyz;
    float side = facing.z < 0.0 ? -1.0 : 1.0, a = -1.0/(side+facing.z), b = facing.x*facing.y*a;
    vec3 right = vec3(1.0+side*facing.x*facing.x*a,side*b,-side*facing.x), up = vec3(b,side+facing.y*facing.y*a,-facing.y);
    uint seed = scramble(n*0x9e3779b9u+uint(SEED));
    float turn = share(seed);
    // Eight of a point's rays to an invocation: one that followed them all would keep the rest of the card waiting for it.
    uint slice = gl_GlobalInvocationID.y;
    for (uint k = 0u; k < uint(LINKS); ++k) {
        // As matte light arrives: as many rays to a direction as its cosine says, one from each of so many equal shares.
        seed = scramble(seed+k);
        if (k>>3 != slice) continue;
        float r = (float(k)+share(seed))/float(LINKS);
        float angle = 6.2831853*(turn+float(k)*.61803399+.35*share(scramble(seed^0x5bd1e995u))/sqrt(float(k)+1.0));
        float out_by = sqrt(r);
        vec3 way = normalize(right*(cos(angle)*out_by)+up*(sin(angle)*out_by)+facing*sqrt(max(1.0-r,1.e-6)));
        float below = dot(way,plane);
        if (below < .01) way = normalize(way+plane*(2.0*abs(below)+.02));
        float reached;
        uint met = followRay(place.xyz,way,reached);
        // A doorway the ray went through is named beside the point it came to.
        uint point = nearestPoint(met,place.xyz+way*reached);
        links[n*uint(LINKS+NEAR)+k] = point == Nothing ? Nothing : point|ray_door<<20;
    }
    if (slice == uint(LINKS+7)>>3) for (uint k = 0u; k < uint(NEAR); ++k) {
        float angle = 6.2831853*(turn+(float(k)+(k >= 4u ? .5 : 0.0))*.25);
        links[n*uint(LINKS+NEAR)+uint(LINKS)+k] = neighbour(n,place.xyz,facing,plane,right*cos(angle)+up*sin(angle),apart*(k < 4u ? NEAR_ONE : NEAR_TWO));
    }
}
)GLSL";
// The kept light about each point, averaged over the share of its face the point stands for.
const char* const BounceDirect = R"GLSL(
layout(std430,binding=6) writeonly buffer Direct { uint direct[]; };
layout(std430,binding=7) buffer Given { uint given[]; };
uniform sampler2DArray sheets;
uniform uint first, count;
void main() {
    if (gl_GlobalInvocationID.x >= count) return;
    uint n = first+gl_GlobalInvocationID.x;
    Patch face = patches[floatBitsToUint(points[n].place.w)];
    uint cell = floatBitsToUint(points[n].facing.w);
    vec2 grid = vec2(cell&65535u,cell>>16);
    vec2 stride = face.sheet.zw*vec2(textureSize(sheets,0).xy);
    ivec2 reads = clamp(ivec2(ceil(abs(stride)*.5)),ivec2(1),ivec2(8));
    vec4 sum = vec4(0);
    for (int y = 0; y < reads.y; ++y) for (int x = 0; x < reads.x; ++x) {
        vec2 at = grid+(vec2(x,y)+.5)/vec2(reads)-.5;
        if ((face.size.x > 1u && (at.x < 0.0 || at.x > float(face.size.x-1u))) ||
            (face.size.y > 1u && (at.y < 0.0 || at.y > float(face.size.y-1u)))) continue;
        sum += textureLod(sheets,vec3(face.sheet.xy+at*face.sheet.zw,face.look.w),0.0);
    }
    if (sum.a <= 0.0) sum = textureLod(sheets,vec3(face.sheet.xy+grid*face.sheet.zw,face.look.w),0.0);
    vec3 light = sum.a > 0.0 ? sum.rgb/sum.a : vec3(0);
    direct[n] = packLight(light);
}
)GLSL";
const char* const BounceGather = R"GLSL(
layout(std430,binding=5) readonly buffer Links { uint links[]; };
layout(std430,binding=6) readonly buffer Direct { uint direct[]; };
layout(std430,binding=7) buffer Given { uint given[]; };
layout(std430,binding=3) buffer Raw { uint raw[]; };  // each point's own mean, before it is evened out
layout(std430,binding=4) readonly buffer Emitted { uint emitted[]; };  // what moving emitters give each point
layout(rgba16f) uniform writeonly image2D gathered;
uniform uint first, count;
uniform int linked;     // not yet: only what the point has of the lamps is given back
void main() {
    if (gl_GlobalInvocationID.x >= count) return;
    uint n = first+gl_GlobalInvocationID.x;
    Patch face = patches[floatBitsToUint(points[n].place.w)];
    vec3 sum = vec3(0);
    if (linked != 0) {
        for (uint k = 0u; k < uint(LINKS); ++k) {
            uint other = links[n*uint(LINKS+NEAR)+k];
            if (other != Nothing) sum += unpackLight(given[other&0xfffffu])*doorway(other>>20);
        }
        sum /= float(LINKS);
        raw[n] = packLight(sum);
        // The neighbours' as the last pass left them.
        float whole = 1.0;
        for (uint k = 0u; k < uint(NEAR); ++k) {
            uint other = links[n*uint(LINKS+NEAR)+uint(LINKS)+k];
            float part = k < 4u ? .8 : .5;
            sum += unpackLight(raw[other])*part; whole += part;
        }
        sum /= whole;
        uint cell = floatBitsToUint(points[n].facing.w);
        imageStore(gathered,ivec2(face.size.zw+uvec2(cell&65535u,cell>>16)),vec4(sum,1));
    }
    given[n] = packLight(face.look.rgb*(unpackLight(direct[n])+unpackLight(emitted[n])+sum));
}
)GLSL";
// What moving emitters give each point: the same sum, by the same text and
// out of the same maps, as the receiving shader makes for a pixel. They are
// made to show as they are; in the lamps' terms, light is the square of that.
const char* const BounceEmit = R"GLSL(
layout(std430,binding=4) writeonly buffer Emitted { uint emitted[]; };
uniform uint first, count;
uniform int emitters[EMITTERS];
uniform int emitter_count;
uniform float squared;  // what the square is multiplied by; at nothing, light is taken as it shows
void main() {
    if (gl_GlobalInvocationID.x >= count) return;
    uint n = first+gl_GlobalInvocationID.x;
    if (emitter_count == 0) { emitted[n] = 0u; return; }
    vec4 place = points[n].place;
    Patch face = patches[floatBitsToUint(place.w)];
    scene_shadow_normal = face.plane.xyz;
    scene_shading_normal = points[n].facing.xyz;
    scene_shadow_position = place.xyz;
    scene_shadow_side = float(textureSize(scene_shadow_maps,0).x);
    float turn = 6.2831853*fract(float(n)*.61803399);
    scene_shadow_spin = vec4(cos(turn),sin(turn),-sin(turn),cos(turn));
    // The part of the face the point stands for: asked at four places of it.
    vec2 reach = vec2(dot(face.across.xyz,face.across.xyz),dot(face.up.xyz,face.up.xyz));
    vec3 aside = reach.x > 0.0 ? face.across.xyz*(.25/reach.x) : vec3(0), upward = reach.y > 0.0 ? face.up.xyz*(.25/reach.y) : vec3(0);
    vec3 sum = vec3(0);
    for (int e = 0; e < emitter_count; ++e) {
        vec3 light = vec3(0), incident;
        vec4 position_radius, color_falloff, traits;
        for (int i = 0; i < 4; ++i) {
            scene_shadow_position = place.xyz+aside*((i&1) != 0 ? 1.0 : -1.0)+upward*((i&2) != 0 ? 1.0 : -1.0);
            float attenuation = sceneEmitterAttenuation(emitters[e]*4,scene_shadow_position,incident,position_radius,color_falloff,traits);
            if (attenuation == 0.0) continue;
            vec3 shown = max(color_falloff.rgb,vec3(0))*(attenuation*sceneEmitterFacing(position_radius,traits));
            light += squared > 0.0 ? shown*shown*squared : shown;
        }
        scene_shadow_position = place.xyz;
        light *= .25;
        float most = max(light.r,max(light.g,light.b));
        if (most > 1.e-5) sum += light*sceneEmitterVisibility(position_radius,traits,.05);
    }
    emitted[n] = packLight(sum);
}
)GLSL";
// What moves: the light about its middle, as its mean and the way it leans.
const char* const BounceBodies = R"GLSL(
layout(std430,binding=7) readonly buffer Given { uint given[]; };
layout(std430,binding=6) buffer Table { vec4 table[]; };
uniform vec4 bodies[BODIES];    // place, and the share of this frame's light: less than nothing where nothing is held yet
uniform int body_slots[BODIES];     // where its record stands; and past the twentieth bit, the door it is, if it is one
uniform uint first, count, turn;
shared vec3 part_mean[64], part_x[64], part_y[64], part_z[64];
void main() {
    // One thing to a group; each of its sixty-four follows its own rays.
    uint body = gl_WorkGroupID.x, me = gl_LocalInvocationID.x;
    if (body >= count) return;
    vec4 place = bodies[body];
    uint rays = place.w < 0.0 ? 8u : uint(BODY_RAYS);
    vec3 mean = vec3(0), x = vec3(0), y = vec3(0), z = vec3(0);
    uint seed = scramble(turn*64u+body*0x9e3779b9u);
    float spin = share(seed), lift = share(scramble(seed+11u));
    // A door does not stand in its own light: its rays start in the middle of it.
    uint own = uint(body_slots[body])>>20;
    for (uint k = 0u; k < rays; ++k) {
        float i = float(me*rays+k), total = float(64u*rays);
        float h = 1.0-2.0*fract((i+lift)/total), angle = 6.2831853*fract(i*.61803399+spin);
        vec3 way = vec3(cos(angle)*sqrt(max(0.0,1.0-h*h)),sin(angle)*sqrt(max(0.0,1.0-h*h)),h);
        float reached;
        uint met = followRay(place.xyz,way,reached);
        uint point = nearestPoint(met,place.xyz+way*reached);
        vec3 light = point == Nothing ? vec3(0) : unpackLight(given[point])*(ray_door == own ? 1.0 : doorway(ray_door));
        mean += light; x += light*way.x; y += light*way.y; z += light*way.z;
    }
    part_mean[me] = mean; part_x[me] = x; part_y[me] = y; part_z[me] = z;
    memoryBarrierShared(); barrier();
    if (me != 0u) return;
    mean = x = y = z = vec3(0);
    for (int i = 0; i < 64; ++i) { mean += part_mean[i]; x += part_x[i]; y += part_y[i]; z += part_z[i]; }
    float one = 1.0/float(64u*rays);
    mean *= one; x *= 2.0*one; y *= 2.0*one; z *= 2.0*one;
    // A record to a colour: the way its light leans, then its mean.
    int at = body_slots[body]&0xfffff;
    float part = abs(place.w);
    for (int c = 0; c < 3; ++c) table[at+c] = mix(place.w < 0.0 ? vec4(0) : table[at+c],vec4(x[c],y[c],z[c],mean[c]),part);
}
)GLSL";
}

// Bounced light among the mine's own surfaces needs the lamps' light kept on
// them, and a card that runs programs of its own.
bool GL4Renderer::SceneLampBounceRequested() const {
    static const bool able = (RendererOpenGLMajorVersion > 4 || (RendererOpenGLMajorVersion == 4 && RendererOpenGLMinorVersion >= 3)) &&
        glDispatchCompute && glBindImageTexture && glMemoryBarrier;
    return able && OpenGL_preferred_state.dynamic_bounce && SceneLampCacheRequested();
}

void GL4Renderer::DestroySceneLampBounce() {
    auto& b = scene_lamp_bounce;
    for (auto* program : {&b.link,&b.direct,&b.gather,&b.bodies,&b.emit}) program->Destroy();
    for (GLuint* buffer : {&b.patch_buffer,&b.point_buffer,&b.node_buffer,&b.triangle_buffer,&b.link_buffer,&b.direct_buffer,&b.given_buffer,&b.raw_buffer,&b.emitted_buffer})
        if (*buffer) { glDeleteBuffers(1,buffer); *buffer = 0; }
    if (b.texture) glDeleteTextures(1,&b.texture);
    if (b.drafting.valid()) b.drafting.wait();
    b.drafting = {}; b.draft.reset(); b.walls.reset();
    b.texture = 0; b.programs_made = 0; b.rooms.clear(); b.body_slots.clear(); b.body_of_instance.clear();
    b.laid = b.tried = b.ready = false; b.sequence = UINT64_MAX;
}

void GL4Renderer::BindSceneLampBounce() {
    glActiveTexture(GL_TEXTURE0+SceneLampBounceUnit);
    glBindSampler(SceneLampBounceUnit,0);
    glBindTexture(GL_TEXTURE_2D,scene_lamp_bounce.texture);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
}

// Where a moving thing's record stands in the table of faces, as its draw names it; nothing for one that has none.
float GL4Renderer::SceneLampBounceBody(size_t instance) const {
    const auto& b = scene_lamp_bounce;
    if (!b.ready || instance >= b.body_of_instance.size() || b.body_of_instance[instance] < 0) return 0;
    return -float(b.body_first+uint32_t(b.body_of_instance[instance])*3+2);
}

// Sets every face that has a patch of the kept light with its grid of points,
// lays out the texture their gathered light goes in, and builds the tree the
// rays go through. The kept light's table is told where each face's lies.
//
// It takes a tenth of a second, so it is done aside, from a frame that is held
// for it and that nothing changes, while the game goes on.
struct GL4Renderer::SceneLampBounce::Draft {
    // Given to it.
    d3scene::PresentationRef frame;
    bool doors_alone = false;   // the faces stand as they did: only the tree is made again, with doors that are new
    std::vector<SceneLampPatch> patches;
    std::vector<float> table;   // the faces' records in the kept light's table
    std::vector<uint32_t> room_first;   // where each room's start there, by number
    std::vector<Triangle> doors;
    std::vector<Door> door_states;
    std::shared_ptr<const std::vector<float>> standing;  // with the doors alone: the triangles there were
    float stated = 4, most = 400000, strength = 1, limit = .9f;
    bool says_looks = false;
    int sheet_side = 0;
    // Made by it.
    struct Record { float origin[3]; uint32_t first; float across[4], up[4], sheet[4], look[4], plane[4]; uint32_t size[4]; };
    static_assert(sizeof(Record) == 112,"Bounce patch layout");
    std::vector<Record> records;
    std::vector<float> points;
    std::vector<float> places;  // four to a patch: where its gathered light lies, for the kept light's table
    std::vector<Room> rooms;
    std::vector<Node> nodes;
    std::shared_ptr<std::vector<float>> corners;
    unsigned depth = 0, grated = 0, triangles = 0;
    float spacing = 0, gives = 0;
    int wide = 0, tall = 0;
    double milliseconds = 0;
    std::string said;
    void work();
    void plant(std::vector<Triangle>& triangles);
};

// The tree over all of these, and the triangles in the order of its leaves.
void GL4Renderer::SceneLampBounce::Draft::plant(std::vector<Triangle>& all) {
    triangles = unsigned(all.size());
    if (all.empty()) return;
    Tree tree(all);
    corners = std::make_shared<std::vector<float>>(); corners->reserve(all.size()*12);
    for (const uint32_t t : tree.order) {
        const auto& s = all[t];
        const Vec3 ab = Minus(s.b,s.a), ac = Minus(s.c,s.a);
        const float record[12] = {s.a.x,s.a.y,s.a.z,Bits(s.face),ab.x,ab.y,ab.z,s.both ? 1.f : 0.f,ac.x,ac.y,ac.z,s.open};
        corners->insert(corners->end(),record,record+12);
    }
    nodes = std::move(tree.nodes); depth = tree.depth;
}

void GL4Renderer::SceneLampBounce::Draft::work() {
    const auto began = std::chrono::steady_clock::now();
    const auto done = [&] { milliseconds = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count(); };
    if (doors_alone) {
        std::vector<Triangle> all;
        all.reserve(standing->size()/12+doors.size());
        for (size_t i = 0; i+12 <= standing->size(); i += 12) {
            const float* const t = standing->data()+i;
            const Vec3 a{t[0],t[1],t[2]};
            uint32_t face; std::memcpy(&face,t+3,sizeof(face));
            all.push_back({a,Plus(a,{t[4],t[5],t[6]}),Plus(a,{t[8],t[9],t[10]}),face,t[7] != 0,t[11]});
        }
        all.insert(all.end(),doors.begin(),doors.end());
        plant(all); done();
        return;
    }
    const auto& data = frame->data();
    rooms.assign(room_first.size(),{});
    // How far apart the points stand: as stated, or as far as keeps their number to what is allowed.
    const auto along = [](float extent,float spacing) { return extent < spacing*.5f ? 1 : std::max(2,int(std::ceil(extent/spacing))+1); };
    spacing = stated;
    size_t total = 0;
    for (int attempt = 0; attempt < 24; ++attempt) {
        total = 0;
        for (const auto& p : patches) total += size_t(along(p.wide,spacing))*size_t(along(p.tall,spacing));
        if (double(total) <= most) break;
        spacing *= std::max(1.06f,float(std::sqrt(double(total)/most))*.98f);
    }
    if (!total) { done(); return; }

    records.resize(patches.size()); points.reserve(total*8); places.reserve(patches.size()*4);
    // Each picture's mean, by the number a surface knows it by.
    std::unordered_map<uint32_t,Look> looks;
    std::unordered_map<uint32_t,float> opens;
    std::unordered_map<uint32_t,const d3scene::ImageAsset*> pictures;
    for (const auto& image : data.images) if (image.asset) pictures[image.binding] = image.asset.get();
    const auto look_of = [&](const d3scene::SurfaceBinding& surface) -> Look {
        const auto picture = surface.color_image ? pictures.find(surface.color_image) : pictures.end();
        if (picture == pictures.end()) return PlainLook(surface);
        const auto known = looks.find(surface.color_image);
        Look look = known != looks.end() ? known->second : looks[surface.color_image] = MeanLook(*picture->second);
        // A picture's alpha means holes only to a surface that is drawn by it.
        if (surface.material.texture_alpha != d3scene::TextureAlpha::Ignore) {
            const auto measured = opens.find(surface.color_image);
            look.open = measured != opens.end() ? measured->second : opens[surface.color_image] = GL4Renderer::SceneImageOpen(*picture->second);
            if (look.open <= .02f) look.open = 0;
        }
        return look;
    };
    // Where each face's points lie in the gathered light: rows, tallest first.
    wide = 1024;
    std::vector<uint32_t> by_height(patches.size());
    std::vector<int> counts(patches.size()*2);
    for (size_t i = 0; i < patches.size(); ++i) {
        by_height[i] = uint32_t(i);
        counts[i*2] = std::min(wide,along(patches[i].wide,spacing)); counts[i*2+1] = std::min(wide,along(patches[i].tall,spacing));
    }
    std::stable_sort(by_height.begin(),by_height.end(),[&](uint32_t a,uint32_t c) { return counts[a*2+1] > counts[c*2+1]; });
    int x = 0, y = 0, shelf = 0;
    for (const uint32_t i : by_height) {
        if (x+counts[i*2] > wide) { x = 0; y += shelf; shelf = 0; }
        records[i].size[0] = uint32_t(counts[i*2]); records[i].size[1] = uint32_t(counts[i*2+1]);
        records[i].size[2] = uint32_t(x); records[i].size[3] = uint32_t(y);
        x += counts[i*2]; shelf = std::max(shelf,counts[i*2+1]);
    }
    tall = y+shelf;

    std::vector<std::vector<uint32_t>> patch_of(data.rooms.size());
    std::unordered_map<int32_t,uint32_t> room_at;
    for (size_t r = 0; r < data.rooms.size(); ++r)
        if (data.rooms[r].asset && data.rooms[r].number >= 0) {
            room_at[data.rooms[r].number] = uint32_t(r);
            patch_of[r].assign(data.rooms[r].asset->geometry().polygons.size(),UINT32_MAX);
        }
    const float side = float(sheet_side);
    std::vector<uint32_t> corner_at;
    uint32_t corners_of = UINT32_MAX;
    double given_back = 0, covered = 0;
    for (size_t i = 0; i < patches.size(); ++i) {
        const auto& p = patches[i];
        auto& out = records[i];
        const uint32_t r = room_at[int32_t(p.room)];
        const auto& room = data.rooms[r];
        const auto& geometry = room.asset->geometry();
        const auto& polygon = geometry.polygons[p.polygon];
        patch_of[r][p.polygon] = uint32_t(i);
        if (corners_of != r) {
            corner_at.assign(1,0); corners_of = r;
            for (const auto& each : geometry.polygons) corner_at.push_back(corner_at.back()+uint32_t(each.corners.size()));
        }
        const int across = counts[i*2], up = counts[i*2+1];
        const uint32_t first = uint32_t(points.size()/8);
        auto& held = rooms[p.room];
        if (!held.count) held.first = first;
        held.count += uint32_t(across*up);
        const float step_u = across > 1 ? p.wide/float(across-1) : p.wide, step_v = up > 1 ? p.tall/float(up-1) : p.tall;
        const float start_u = across > 1 ? p.low_u : p.low_u+p.wide*.5f, start_v = up > 1 ? p.low_v : p.low_v+p.tall*.5f;
        out.origin[0] = p.origin.x; out.origin[1] = p.origin.y; out.origin[2] = p.origin.z; out.first = first;
        const float inverse_u = across > 1 ? 1/step_u : 0, inverse_v = up > 1 ? 1/step_v : 0;
        const auto row = [](float* to,Vec3 v,float scale,float w) { to[0] = v.x*scale; to[1] = v.y*scale; to[2] = v.z*scale; to[3] = w; };
        row(out.across,p.across,inverse_u,-start_u*inverse_u);
        row(out.up,p.up,inverse_v,-start_v*inverse_v);
        // The kept light's sheet: where the table puts a place of the face, for the grid's first point and a step from it.
        const float* const kept = table.data()+(size_t(room_first[p.room])+size_t(p.polygon)*SceneLampFaceRecords)*4;
        const float per_u = p.scale_u/side, per_v = p.scale_v/side;
        out.sheet[0] = start_u*per_u+kept[7]; out.sheet[1] = start_v*per_v+kept[11]; out.sheet[2] = step_u*per_u; out.sheet[3] = step_v*per_v;
        out.look[3] = kept[3];
        // And from a place in the sheet to one in the gathered light, for the receiving shader.
        float to[4];
        to[0] = inverse_u/per_u/float(wide); to[1] = inverse_v/per_v/float(tall);
        to[2] = (float(out.size[2])+.5f-(start_u*per_u+kept[7])*inverse_u/per_u)/float(wide);
        to[3] = (float(out.size[3])+.5f-(start_v*per_v+kept[11])*inverse_v/per_v)/float(tall);
        places.insert(places.end(),to,to+4);
        // What its surface gives back.
        const auto& surface = room.surfaces[p.polygon];
        const Look whole = look_of(surface);
        Vec3 look = whole.gives;
        const auto tint = surface.color_modulation;
        look = {look.x*tint.x*tint.x*strength,look.y*tint.y*tint.y*strength,look.z*tint.z*tint.z*strength};
        const float brightest = std::max(look.x,std::max(look.y,look.z));
        if (brightest > limit) look = Times(look,limit/brightest);
        out.look[0] = look.x; out.look[1] = look.y; out.look[2] = look.z;
        // For a reference made elsewhere: what each face of the watcher's own room gives back.
        if (says_looks && p.room == 0) {
            char line[160];
            std::snprintf(line,sizeof(line),"bounce look polygon=%u gives=%.5f,%.5f,%.5f open=%.3f",p.polygon,look.x,look.y,look.z,whole.open);
            said += line; said += '\n';
        }
        given_back += double(look.x+look.y+look.z)/3*p.wide*p.tall; covered += double(p.wide)*p.tall;

        // The points themselves. One off the face, past a slanting edge, is brought to the nearest place on it, and all
        // stand a little in from the edge and a little off the plane.
        const Vec3 normal = Unit(polygon.normal,{0,1,0});
        row(out.plane,normal,1,0);
        const size_t n = polygon.corners.size();
        static thread_local std::vector<float> flat; flat.resize(n*2);
        float centre_u = 0, centre_v = 0;
        for (size_t c = 0; c < n; ++c) {
            const Vec3 from = Minus(geometry.vertices[polygon.corners[c].vertex],p.origin);
            flat[c*2] = Dot(from,p.across); flat[c*2+1] = Dot(from,p.up);
            centre_u += flat[c*2]/float(n); centre_v += flat[c*2+1]/float(n);
        }
        const bool smooth = geometry.shading_normals.size() == corner_at.back();
        for (int iy = 0; iy < up; ++iy) for (int ix = 0; ix < across; ++ix) {
            float u = start_u+step_u*float(ix), v = start_v+step_v*float(iy);
            bool inside = true;
            float nearest = 1.e30f, near_u = u, near_v = v, turning = 0;
            for (size_t c = 0; c < n; ++c) {
                const float au = flat[c*2], av = flat[c*2+1], bu = flat[(c+1)%n*2]-au, bv = flat[(c+1)%n*2+1]-av;
                const float cross = bu*(v-av)-bv*(u-au);
                if (cross*turning < 0) inside = false;
                if (std::fabs(cross) > 1.e-6f && turning == 0) turning = cross;
                const float t = std::max(0.f,std::min(1.f,((u-au)*bu+(v-av)*bv)/std::max(bu*bu+bv*bv,1.e-12f)));
                const float du = au+bu*t-u, dv = av+bv*t-v, apart = du*du+dv*dv;
                if (apart < nearest) { nearest = apart; near_u = au+bu*t; near_v = av+bv*t; }
            }
            if (!inside) { u = near_u; v = near_v; }
            constexpr float In = .3f, Off = .06f;
            if (!inside || nearest < In*In) {
                const float du = centre_u-u, dv = centre_v-v, apart = std::sqrt(du*du+dv*dv), by = std::min(.5f,In/std::max(apart,1.e-6f));
                u += du*by; v += dv*by;
            }
            Vec3 facing = normal;
            if (smooth) {
                // As the card turns it across the face: within the triangle of the fan it falls in.
                float closest = -1.e30f;
                for (size_t c = 1; c+1 < n; ++c) {
                    const float au = flat[0], av = flat[1], bu = flat[c*2]-au, bv = flat[c*2+1]-av, cu = flat[c*2+2]-au, cv = flat[c*2+3]-av;
                    const float whole = bu*cv-bv*cu;
                    if (std::fabs(whole) < 1.e-8f) continue;
                    const float s = ((u-au)*cv-(v-av)*cu)/whole, t = (bu*(v-av)-bv*(u-au))/whole, least = std::min(1-s-t,std::min(s,t));
                    if (least <= closest) continue;
                    closest = least;
                    const uint32_t at = corner_at[p.polygon];
                    const Vec3 turned = Plus(Plus(Times(geometry.shading_normals[at],1-s-t),Times(geometry.shading_normals[at+c],s)),
                        Times(geometry.shading_normals[at+c+1],t));
                    facing = Unit(turned,normal);
                }
                if (Dot(facing,normal) < 0) facing = Times(facing,-1);
            }
            const Vec3 place = Plus(Plus(p.origin,Plus(Times(p.across,u),Times(p.up,v))),Times(normal,Off));
            const float record[8] = {place.x,place.y,place.z,Bits(uint32_t(i)),facing.x,facing.y,facing.z,Bits(uint32_t(ix)|uint32_t(iy)<<16)};
            points.insert(points.end(),record,record+8);
        }
    }

    // The solid faces, each turned so that its front is the side it is seen from.
    std::vector<Triangle> all;
    for (size_t r = 0; r < data.rooms.size(); ++r) {
        const auto& room = data.rooms[r];
        if (!room.asset || room.number < 0 || room.exterior) continue;
        const auto& geometry = room.asset->geometry();
        for (size_t f = 0; f < geometry.polygons.size() && f < room.surfaces.size(); ++f) {
            const auto& polygon = geometry.polygons[f];
            if (polygon.corners.size() < 3) continue;
            if (!Met(room.surfaces[f])) continue;
            const float open = look_of(room.surfaces[f]).open;
            if (open > .98f) continue;
            if (open > 0) ++grated;
            const auto corner = [&](size_t c) { return geometry.vertices[polygon.corners[c].vertex]; };
            for (size_t c = 1; c+1 < polygon.corners.size(); ++c) {
                Triangle t{corner(0),corner(c),corner(c+1),patch_of[r][f],room.surfaces[f].two_sided,open};
                const Vec3 facing = Cross(Minus(t.b,t.a),Minus(t.c,t.a));
                if (!(Dot(facing,facing) > 1.e-12f)) continue;
                if (Dot(facing,polygon.normal) < 0) std::swap(t.b,t.c);
                all.push_back(t);
            }
        }
    }
    gives = covered > 0 ? float(given_back/covered) : 0;
    // And the doors, as they stand shut: a ray goes on through one, and remembers which.
    all.insert(all.end(),doors.begin(),doors.end());
    plant(all); done();
}

// Sets a draft going: of everything, or of the tree alone where doors have come
// to be known since. A door is known from the first time it is seen shut.
void GL4Renderer::DraftSceneLampBounce(const d3scene::Presentation& frame,bool doors_alone) {
    const auto& data = frame.data();
    auto& b = scene_lamp_bounce;
    b.tried = true;
    static const float stated = BounceSetting("-bounce-spacing",4,.5f,64), most = BounceSetting("-bounce-points-most",400000,1000,1000000);
    static const float strength = BounceSetting("-bounce-strength",1,0,20), limit = BounceSetting("-bounce-limit",.9f,0,1);
    static const bool says_looks = FindArg("-bounce-looks") != 0;
    auto draft = std::make_shared<SceneLampBounce::Draft>();
    draft->frame = frame.shared_from_this(); draft->doors_alone = doors_alone; draft->says_looks = says_looks;
    draft->stated = stated; draft->most = most; draft->strength = strength; draft->limit = limit; draft->sheet_side = scene_lamp_cache_side;
    if (doors_alone) { draft->standing = b.walls; draft->door_states = b.doors; }
    else {
        draft->patches = scene_lamp_patches; draft->table = scene_lamp_face_records;
        for (const auto& room : scene_lamp_cache_rooms) draft->room_first.push_back(room.first);
        draft->door_states.assign(1,{0,1.f,1.f});
    }
    for (const auto& rest : scene_door_rests) {
        if (rest.instance == UINT32_MAX || rest.poses.empty() || draft->door_states.size() >= size_t(SceneLampBounceDoors)) continue;
        bool known = false;
        for (const auto& door : draft->door_states) known |= door.identity == rest.identity;
        if (known) continue;
        const auto& instance = data.model_instances[rest.instance];
        const auto& model = frame.resolvedModel(rest.instance,instance.lod_models[0]);
        // One that has no part to stop light is known all the same, and is not asked about again.
        const uint32_t door = uint32_t(draft->door_states.size());
        draft->door_states.push_back({rest.identity,rest.shut ? 0.f : 1.f,rest.shut ? 0.f : 1.f});
        if (!model.asset) continue;
        for (size_t j = 0; j < model.parts.size() && j < rest.cast.size(); ++j) {
            if (!rest.cast[j]) continue;
            const auto& asset = model.asset->geometry().parts[j];
            const auto& geometry = asset.geometry;
            for (size_t f = 0; f < geometry.polygons.size(); ++f) {
                const auto& polygon = geometry.polygons[f];
                const auto& surface = model.parts[j].surface(asset,f);
                if (polygon.corners.size() < 3 || !Met(surface)) continue;
                float open = 0;
                if (surface.material.texture_alpha != d3scene::TextureAlpha::Ignore)
                    for (const auto& image : data.images) if (image.asset && image.binding == surface.color_image) { open = SceneImageOpen(*image.asset); break; }
                const auto corner = [&](size_t c) { return d3scene::transformPoint(rest.poses[j],geometry.vertices[polygon.corners[c].vertex]); };
                for (size_t c = 1; c+1 < polygon.corners.size(); ++c)
                    draft->doors.push_back({corner(0),corner(c),corner(c+1),0x80000000u|door,true,open});
            }
        }
    }
    b.draft = draft;
    b.drafting = std::async(std::launch::async,[draft] { draft->work(); });
}

// Takes up what was laid out aside, once it is done. False while there is nothing to go by.
bool GL4Renderer::TakeUpSceneLampBounce(const d3scene::Presentation& frame) {
    auto& b = scene_lamp_bounce;
    if (!b.draft) return b.laid;
    static const bool at_once = FindArg("-bounce-at-once") != 0;
    if (!at_once && b.drafting.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return b.laid;
    b.drafting.get();
    const auto taken = std::move(b.draft); b.draft.reset();
    auto& draft = *taken;
    const auto began = std::chrono::steady_clock::now();
    const auto since = [&] { return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count(); };
    const auto upload = [](GLuint& buffer,size_t bytes,const void* contents,GLenum use) {
        if (!buffer) glGenBuffers(1,&buffer);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER,buffer);
        glBufferData(GL_SHADER_STORAGE_BUFFER,GLsizeiptr(bytes),contents,use);
    };
    if (!draft.corners) return b.laid;
    GLint previous = 0; glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING,&previous);
    upload(b.node_buffer,draft.nodes.size()*sizeof(Node),draft.nodes.data(),GL_STATIC_DRAW);
    upload(b.triangle_buffer,draft.corners->size()*sizeof(float),draft.corners->data(),GL_STATIC_DRAW);
    b.walls = draft.corners;
    if (draft.doors_alone) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER,GLuint(previous));
        // What could see through the new doors looks again: the rooms they stand in, and three doorways on.
        const auto& data = frame.data();
        std::vector<int32_t> reached;
        const auto reach = [&](int32_t number) {
            if (number < 0 || size_t(number) >= b.rooms.size() || std::find(reached.begin(),reached.end(),number) != reached.end()) return;
            reached.push_back(number);
        };
        for (size_t d = b.doors.size(); d < draft.door_states.size(); ++d) for (const auto& rest : scene_door_rests)
            if (rest.identity == draft.door_states[d].identity) for (const auto& room : data.rooms) if (Overlap(room.bounds,rest.bounds)) reach(room.number);
        for (int ring = 0; ring < 3; ++ring) for (size_t i = 0, n = reached.size(); i < n; ++i)
            if (const auto* at = frame.roomIndices().find(reached[i])) for (const auto& portal : data.rooms[at->second].portals) reach(portal.destination_room);
        for (const int32_t number : reached) b.rooms[size_t(number)].linked = 0;
        for (size_t d = 1; d < b.doors.size(); ++d) draft.door_states[d] = b.doors[d];
        const size_t before = b.doors.size();
        b.doors = std::move(draft.door_states); b.link_wait = 1000;
        AutomatedCaptureLog("bounced light doors more=%u triangles=%u rooms to look again=%u aside=%.1f ms here=%.2f ms",
            unsigned(b.doors.size()-before),draft.triangles,unsigned(reached.size()),draft.milliseconds,since());
        return true;
    }
    b.rooms = std::move(draft.rooms); b.doors = std::move(draft.door_states); b.order.clear();
    b.body_slots.clear(); b.body_of_instance.clear(); b.sweep_at = 0;
    b.points = uint32_t(draft.points.size()/8); b.apart = draft.spacing;
    upload(b.patch_buffer,draft.records.size()*sizeof(draft.records[0]),draft.records.data(),GL_STATIC_DRAW);
    upload(b.point_buffer,draft.points.size()*sizeof(float),draft.points.data(),GL_STATIC_DRAW);
    upload(b.link_buffer,size_t(b.points)*size_t(SceneLampBounceLinks()+SceneLampBounceNear)*4,nullptr,GL_DYNAMIC_COPY);
    const uint32_t zero = 0;
    for (GLuint* buffer : {&b.direct_buffer,&b.given_buffer,&b.raw_buffer,&b.emitted_buffer}) {
        upload(*buffer,size_t(b.points)*4,nullptr,GL_DYNAMIC_COPY);
        glClearBufferData(GL_SHADER_STORAGE_BUFFER,GL_R32UI,GL_RED_INTEGER,GL_UNSIGNED_INT,&zero);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,GLuint(previous));
    if (b.texture) glDeleteTextures(1,&b.texture);
    glGenTextures(1,&b.texture);
    glActiveTexture(GL_TEXTURE0+SceneLampBounceUnit); glBindSampler(SceneLampBounceUnit,0);
    glBindTexture(GL_TEXTURE_2D,b.texture);
    const std::vector<uint16_t> dark(size_t(draft.wide)*size_t(draft.tall)*4,0);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA16F,draft.wide,draft.tall,0,GL_RGBA,GL_HALF_FLOAT,dark.data());
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    // The kept light's table is told where each face's gathered light lies, and has room for what moves past the last face's record.
    auto& table = scene_lamp_face_records;
    for (size_t i = 0; i < draft.patches.size(); ++i) {
        const auto& p = draft.patches[i];
        std::copy_n(draft.places.data()+i*4,4,table.data()+(size_t(draft.room_first[p.room])+size_t(p.polygon)*SceneLampFaceRecords+3)*4);
    }
    b.body_first = uint32_t(table.size()/4);
    table.resize(table.size()+SceneLampBounceBodies*3*4,0.f);
    glBindBuffer(GL_TEXTURE_BUFFER,scene_lamp_faces_buffer);
    glBufferData(GL_TEXTURE_BUFFER,table.size()*sizeof(float),table.data(),GL_DYNAMIC_COPY);
    glBindBuffer(GL_TEXTURE_BUFFER,0);
    table.resize(size_t(b.body_first)*4);
    for (auto& room : b.rooms) { room.linked = 0; room.dirty = room.count != 0; room.settle = 0; }
    b.fresh = b.laid = true;
    for (size_t at = 0, end; (end = draft.said.find('\n',at)) != std::string::npos; at = end+1) AutomatedCaptureLog("%s",draft.said.substr(at,end-at).c_str());
    AutomatedCaptureLog("bounced light layout faces=%u points=%u apart=%.2f (asked %.2f) texture=%dx%d triangles=%u with holes=%u doors=%u nodes=%u deep=%u given back=%.3f "
        "megabytes=%.0f aside=%.1f ms here=%.2f ms",unsigned(draft.patches.size()),b.points,draft.spacing,draft.stated,draft.wide,draft.tall,draft.triangles,draft.grated,
        unsigned(b.doors.size()-1),unsigned(draft.nodes.size()),draft.depth,draft.gives,
        (double(b.points)*(32+16+4.*(SceneLampBounceLinks()+SceneLampBounceNear))+double(draft.wide)*draft.tall*8+double(draft.records.size())*112+
            double(draft.corners->size())*4+double(draft.nodes.size())*64)/1048576.,draft.milliseconds,since());
    return true;
}

int GL4Renderer::SceneLampBounceLinks() const {
    static const int links = int(BounceSetting("-bounce-links",64,8,512));
    return links;
}

int GL4Renderer::SceneLampBounceBodyRays() const {
    static const int rays = int(BounceSetting("-bounce-body-rays",1,1,16));
    return rays;
}

// The programs, one to a call: they are made while the draft is, a frame
// apart, so that no frame waits for them all. True once there is none to make.
bool GL4Renderer::ReadySceneLampBouncePrograms() {
    auto& b = scene_lamp_bounce;
    // One that could not be made is not tried again: there is then no bounced light.
    if (b.programs_made >= SceneLampBouncePrograms) return b.link.Handle() && b.direct.Handle() && b.gather.Handle() && b.bodies.Handle() && b.emit.Handle();
    ShaderProgram* const previous = ShaderProgram::Current();
    PrepareSceneLampBounceProgram(b.programs_made++);
    if (previous) previous->Use(); else ShaderProgram::ClearBinding();
    return false;
}

void GL4Renderer::PrepareSceneLampBounceProgram(int which) {
    auto& b = scene_lamp_bounce;
    ShaderProgram* const all[SceneLampBouncePrograms] = {&b.link,&b.direct,&b.gather,&b.bodies,&b.emit};
    if (all[which]->Settled()) return;
    const std::string head = "#version 430 core\n#define SEED "+std::to_string(int(BounceSetting("-bounce-seed",7,0,1.e6f)))+"\n#define DOORS "+std::to_string(SceneLampBounceDoors/4)+"\n#define LINKS "+std::to_string(SceneLampBounceLinks())+"\n#define NEAR "+std::to_string(SceneLampBounceNear)+
        "\n#define NEAR_ONE "+std::to_string(BounceSetting("-bounce-near",.8f,0,8))+"\n#define NEAR_TWO "+std::to_string(BounceSetting("-bounce-near-two",1.4f,0,8))+"\n#define BODIES "+
        std::to_string(SceneLampBounceBatch)+"\n#define BODY_RAYS "+std::to_string(SceneLampBounceBodyRays())+"\n"+BounceSource;
    if (which == 0) {
        if (!b.link.AttachComputeSource((head+BounceRays+BounceLink).c_str())) return;
        b.link_uniforms = {b.link.FindUniform("first"),b.link.FindUniform("count")};
        b.link_apart = b.link.FindUniform("apart");
    } else if (which == 1) {
        if (!b.direct.AttachComputeSource((head+BounceDirect).c_str())) return;
        b.direct_uniforms = {b.direct.FindUniform("first"),b.direct.FindUniform("count")};
        b.direct.Use(); glUniform1i(b.direct.FindUniform("sheets"),SceneLampCacheUnit);
    } else if (which == 2) {
        if (!b.gather.AttachComputeSource((head+BounceGather).c_str())) return;
        b.gather_doors = b.gather.FindUniform("doors[0]");
        b.gather_uniforms = {b.gather.FindUniform("first"),b.gather.FindUniform("count"),b.gather.FindUniform("linked")};
        b.gather.Use(); glUniform1i(b.gather.FindUniform("gathered"),SceneLampBounceImage);
    } else if (which == 3) {
        if (!b.bodies.AttachComputeSource((head+BounceRays+BounceBodies).c_str())) return;
        b.body_doors = b.bodies.FindUniform("doors[0]");
        b.body_uniforms = {b.bodies.FindUniform("bodies[0]"),b.bodies.FindUniform("count"),b.bodies.FindUniform("turn"),b.bodies.FindUniform("body_slots[0]")};
    } else {
        // The text every program that works light out starts with, for a program that draws nothing.
        std::string text = SceneLightingSource();
        for (size_t at; (at = text.find("gl_FragCoord")) != std::string::npos;) text.replace(at,12,"vec4(0.0)");
        text.erase(0,text.find('\n')+1);
        text = "#version 430 core\n#define SCENE_SHADOW_RECEIVER 1\n#define SCENE_SHADOW_NEAR "+
            std::to_string(SceneShadowNear)+"\n#define SCENE_SHADOW_SPREAD "+std::to_string(SceneShadowSpread)+
            "\n#define SCENE_SHADOW_EMBEDDED 0.1\n#define SCENE_SHADOW_BIAS_TEXELS 4.0\n#define SCENE_SHADOW_SOFT_BIAS_TEXELS 2.0\n"
            "#define SCENE_SHADOW_CONE "+std::to_string(SceneShadowCone)+"\n#define SCENE_SHADOW_SLACK "+std::to_string(SceneShadowSlack)+"\n#define SCENE_MOVER_TRIAL 0\n#define SCENE_MOVER_COVER 0\n#define SCENE_MOVER_GRID_X "+
            std::to_string(SceneMoverGridX)+"\n#define SCENE_MOVER_GRID_Y "+std::to_string(SceneMoverGridY)+"\n#define SCENE_MOVER_GRID_Z "+
            std::to_string(SceneMoverGridZ)+"\n"+SceneShadowDisc("SCENE_SHADOW_SEARCH",4,true)+SceneShadowDisc("SCENE_SHADOW_TAPS",8,false)+
            SceneShadowDisc("SCENE_SHADOW_SEARCH_FEW",4,true)+SceneShadowDisc("SCENE_SHADOW_TAPS_FEW",4,false)+SceneLightResponseDefinitions()+
            "#define SCENE_SHADOW_UNSEEN .00005\n#define SCENE_LAMP_UNSEEN .00005\n#define SCENE_SHADOW_DIM 0.0\n#define SCENE_SHADOW_MID 0.0\n"
            "#define SCENE_SHADOW_DEBUG 0\n#define SCENE_SHADING_DEBUG 0\n#define SCENE_BOUNCE 0\n#define SCENE_HIGHLIGHTS 0\n#define SCENE_UNLIT_PASS 0\n"
            "#define EMITTERS "+std::to_string(SceneLampBounceEmitters)+"\n"+text;
        if (!b.emit.AttachComputeSource((text+head.substr(head.find('\n')+1)+BounceEmit).c_str())) return;
        const GLuint handle = b.emit.Handle();
        const GLuint draw = glGetUniformBlockIndex(handle,"SceneDrawBlock"), view = glGetUniformBlockIndex(handle,"SceneViewBlock");
        if (draw != GL_INVALID_INDEX) glUniformBlockBinding(handle,draw,SceneLampDrawBinding);
        if (view != GL_INVALID_INDEX) glUniformBlockBinding(handle,view,8);
        b.emit_uniforms = {b.emit.FindUniform("first"),b.emit.FindUniform("count"),b.emit.FindUniform("emitters[0]"),b.emit.FindUniform("emitter_count"),
            b.emit.FindUniform("squared"),b.emit.FindUniform("scene_shadow_softness"),b.emit.FindUniform("scene_light_facing")};
        b.emit.Use();
        // Each kind of texture it names has a place of its own, whether or not it is read.
        glUniform1i(b.emit.FindUniform("scene_lights"),SceneLampCacheUnit+2);
        glUniform1i(b.emit.FindUniform("scene_shadow_maps"),15);
        glUniform1i(b.emit.FindUniform("scene_shadow_depths"),SceneShadowDepthUnit);
        glUniform1i(b.emit.FindUniform("scene_lamp_cache"),SceneLampCacheUnit);
        glUniform1i(b.emit.FindUniform("scene_lamp_faces"),SceneLampCacheUnit+1);
        glUniform1i(b.emit.FindUniform("scene_lamp_bounce"),SceneLampBounceUnit);
        glUniform1f(b.emit.FindUniform("scene_lamps_off"),0); glUniform1f(b.emit.FindUniform("scene_lamps_kept"),0);
        glUniform1f(b.emit.FindUniform("scene_light_faceted"),0);
    }
}

// Once a frame, after the lamps' kept light is brought up to date: follows
// the links of the next rooms, and works the bounced light out again where
// any light has changed.
void GL4Renderer::UpdateSceneLampBounce(const d3scene::Presentation& frame) {
    auto& b = scene_lamp_bounce;
    const auto& data = frame.data();
    if (b.sequence == data.sequence) return;
    b.sequence = data.sequence;
    b.ready = false;
    if (!SceneLampBounceRequested() || !scene_lamp_cache_ready) return;
    if (!b.laid && !b.tried) DraftSceneLampBounce(frame,false);
    else if (b.laid && !b.draft && b.walls && b.doors.size() < size_t(SceneLampBounceDoors)) {
        for (const auto& rest : scene_door_rests) {
            if (rest.poses.empty() || rest.instance == UINT32_MAX) continue;
            bool known = false;
            for (const auto& door : b.doors) known |= door.identity == rest.identity;
            if (!known) { DraftSceneLampBounce(frame,true); break; }
        }
    }
    static const bool at_once = FindArg("-bounce-at-once") != 0;  // for a still picture: all that is spread over frames, in the first
    while (at_once && b.programs_made < SceneLampBouncePrograms) ReadySceneLampBouncePrograms();
    if (!ReadySceneLampBouncePrograms() || !TakeUpSceneLampBounce(frame)) return;
    PERF_MARKER_SCOPE("Scene.LampBounce");
    ShaderProgram* const previous_program = ShaderProgram::Current();
    static const bool timed = FindArg("-bounce-timing") != 0 && AutomatedCaptureFrameIndex() >= 0;
    static const int ray_share = int(BounceSetting("-bounce-links-a-frame",3000,64,4.e6f));
    static const int gather_share = int(BounceSetting("-bounce-gather-a-frame",60000,64,4.e6f)), bounces = int(BounceSetting("-bounce-sweeps",5,1,64));
    GLint previous_buffer = 0; glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING,&previous_buffer);
    const GLuint bound[7] = {b.patch_buffer,b.point_buffer,b.node_buffer,b.triangle_buffer,b.link_buffer,b.direct_buffer,b.given_buffer};
    for (int i = 0; i < 7; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER,GLuint(i+1),bound[i]);
    double spent[4]{};
    auto mark = std::chrono::steady_clock::now();
    const auto lap = [&](int part) {
        if (!timed) return;
        glFinish();
        const auto now = std::chrono::steady_clock::now();
        spent[part] += std::chrono::duration<double,std::milli>(now-mark).count(); mark = now;
    };
    if (timed) { glFinish(); mark = std::chrono::steady_clock::now(); }
    const auto dispatch = [](GLint first_at,GLint count_at,uint32_t first,uint32_t count) {
        glUniform1ui(first_at,first); glUniform1ui(count_at,count);
        glDispatchCompute((count+63)/64,1,1);
    };

    // The rooms, nearest the watcher first; set again whenever what is to be done over them changes.
    const auto rank = [&] {
        static thread_local std::vector<std::pair<float,int32_t>> ranked;
        ranked.clear();
        for (const auto& room : data.rooms) {
            if (!room.asset || room.number < 0 || size_t(room.number) >= b.rooms.size() || !b.rooms[size_t(room.number)].count) continue;
            const float at[3] = {data.shadow_focus.x,data.shadow_focus.y,data.shadow_focus.z};
            const float low[3] = {room.bounds.minimum.x,room.bounds.minimum.y,room.bounds.minimum.z};
            const float high[3] = {room.bounds.maximum.x,room.bounds.maximum.y,room.bounds.maximum.z};
            float apart = 0;
            for (int axis = 0; axis < 3; ++axis) {
                const float off = at[axis] < low[axis] ? low[axis]-at[axis] : at[axis] > high[axis] ? at[axis]-high[axis] : 0;
                apart += off*off;
            }
            ranked.emplace_back(apart,room.number);
        }
        std::sort(ranked.begin(),ranked.end());
        b.order.clear();
        for (const auto& each : ranked) b.order.push_back(each.second);
        b.sweep_at = 0;
    };
    if (b.order.empty()) rank();
    // Rooms whose light is on the move are gone over every frame, and so are those they open on.
    for (auto& room : b.rooms) room.active = false;
    static thread_local std::vector<int32_t> stirred, onward;
    stirred.clear();
    const auto stir = [&](int32_t number) {
        if (number < 0 || size_t(number) >= b.rooms.size() || !b.rooms[size_t(number)].count || b.rooms[size_t(number)].active) return;
        b.rooms[size_t(number)].active = true; stirred.push_back(number);
    };

    // What the lamps give, wherever it has changed.
    std::unique_ptr<SceneGpuTimer> step(new SceneGpuTimer(*this,"bounced: lamps read"));
    unsigned rooms_read = 0;
    for (size_t r = 0; r < b.rooms.size(); ++r) if (b.rooms[r].dirty) {
        if (!rooms_read++) {
            glMemoryBarrier(GL_FRAMEBUFFER_BARRIER_BIT|GL_TEXTURE_FETCH_BARRIER_BIT);
            glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit); glBindSampler(SceneLampCacheUnit,0);
            glBindTexture(GL_TEXTURE_2D_ARRAY,scene_lamp_cache_texture);
            b.direct.Use();
        }
        dispatch(b.direct_uniforms.first,b.direct_uniforms.count,b.rooms[r].first,b.rooms[r].count);
        b.rooms[r].dirty = false;
    }
    if (rooms_read) {
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        for (auto& room : b.rooms) if (room.count) room.settle = bounces;
        rank();
    }

    step.reset(); step.reset(new SceneGpuTimer(*this,"bounced: emitters"));
    // What moving emitters give, in every room whose list names one; and nothing, where the last has gone.
    static const bool still = FindArg("-bounce-lamps-only") != 0;
    unsigned emitters_seen = 0;
    size_t first_lamp = data.lights.size();
    while (first_lamp > 0 && data.lights[first_lamp-1].area > 0) --first_lamp;
    {
        bool begun = false;
        static thread_local std::vector<GLint> named;
        for (const auto& room : data.rooms) {
            if (!room.asset || room.number < 0 || size_t(room.number) >= b.rooms.size() || !b.rooms[size_t(room.number)].count) continue;
            auto& held = b.rooms[size_t(room.number)];
            named.clear();
            if (room.light_influences_prepared && !still)
                for (const uint32_t light : data.lightCandidates(room.light_candidates))
                    if (light < first_lamp && named.size() < size_t(SceneLampBounceEmitters)) named.push_back(GLint(light));
            if (named.empty() && !held.lit) continue;
            if (!begun) {
                begun = true;
                b.emit.Use();
                glActiveTexture(GL_TEXTURE0+SceneLampCacheUnit+2); glBindSampler(SceneLampCacheUnit+2,0);
                glBindTexture(GL_TEXTURE_BUFFER,scene_light_texture);
                BindSceneShadows();
                glBindBufferRange(GL_UNIFORM_BUFFER,SceneLampDrawBinding,scene_lamp_draw_buffer,0,100*sizeof(float));
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER,4,b.emitted_buffer);
                // As the lamps are shown by the root of their light, what is made to show so bright is that much light, squared.
                static const float exposure = BounceSetting("-lamp-exposure",1.1f,.01f,100);
                glUniform1f(b.emit_uniforms.squared,OpenGL_preferred_state.lamp_response ? 1/(exposure*exposure) : 0);
                glUniform1f(b.emit_uniforms.softness,SceneShadowSoftness());
                glUniform1f(b.emit_uniforms.facing,SceneLightFacing());
            }
            if (!named.empty()) glUniform1iv(b.emit_uniforms.emitters,GLsizei(named.size()),named.data());
            glUniform1i(b.emit_uniforms.emitter_count,GLint(named.size()));
            dispatch(b.emit_uniforms.first,b.emit_uniforms.count,held.first,held.count);
            held.lit = !named.empty(); emitters_seen = std::max(emitters_seen,unsigned(named.size()));
            stir(room.number);
        }
        if (begun) {
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER,4,b.triangle_buffer);
        }
    }

    // How far each door stands open: it lets bounced light through over as long as it takes to move.
    bool doors_moved = false;
    for (size_t d = 1; d < b.doors.size(); ++d) {
        auto& door = b.doors[d];
        const auto found = std::lower_bound(scene_door_rests.begin(),scene_door_rests.end(),door.identity,
            [](const SceneDoorRest& rest,uint64_t identity) { return rest.identity < identity; });
        const bool known = found != scene_door_rests.end() && found->identity == door.identity;
        static const bool all_open = FindArg("-bounce-doors-open") != 0;  // to see what a shut door keeps back
        door.wanted = known && found->shut && !all_open ? 0.f : 1.f;
        if (door.open == door.wanted) continue;
        const float by = data.delta_time/.5f;
        door.open = door.wanted > door.open ? std::min(door.wanted,door.open+by) : std::max(door.wanted,door.open-by);
        doors_moved = true;
        if (known) for (const auto& room : data.rooms) if (Overlap(room.bounds,found->bounds)) stir(room.number);
    }
    const auto send_doors = [&](GLint where) {
        static thread_local std::vector<float> open;
        open.assign(size_t(SceneLampBounceDoors),1.f);
        for (size_t d = 1; d < b.doors.size(); ++d) open[d] = b.doors[d].open;
        glUniform4fv(where,SceneLampBounceDoors/4,open.data());
    };
    const size_t stirred_first = stirred.size();
    // Two doorways on from where the light moves, it is still felt.
    for (int ring = 0; ring < 2 && !stirred.empty(); ++ring) {
        onward.clear();
        for (const int32_t number : stirred) {
            const auto* at = frame.roomIndices().find(number);
            if (at) for (const auto& portal : data.rooms[at->second].portals) onward.push_back(portal.destination_room);
        }
        for (const int32_t number : onward) stir(number);
    }
    lap(0);

    step.reset(); step.reset(new SceneGpuTimer(*this,"bounced: links"));
    // Links: the nearest rooms that want them, so many points a frame.
    int64_t left = at_once ? INT64_MAX : ray_share;
    unsigned followed = 0;
    if (b.unlinked()) {
        bool started = false, finished = false;
        if (b.fresh || ++b.link_wait >= 30) { rank(); b.link_wait = 0; }
        for (const int32_t number : b.order) {
            auto& room = b.rooms[size_t(number)];
            if (room.linked >= room.count) continue;
            if (left <= 0) break;
            if (!started) { b.link.Use(); glUniform1f(b.link_apart,b.apart); started = true; }
            const uint32_t part = uint32_t(std::min<int64_t>(left,int64_t(room.count-room.linked)));
            // In parts: no one piece of work may hold the card for long.
            for (uint32_t at = 0; at < part; at += 4096) {
                const uint32_t count = std::min<uint32_t>(4096,part-at);
                glUniform1ui(b.link_uniforms.first,room.first+room.linked+at); glUniform1ui(b.link_uniforms.count,count);
                glDispatchCompute((count+63)/64,GLuint(SceneLampBounceLinks()+7)/8+1,1);
            }
            room.linked += part; left -= part; followed += part;
            if (room.linked >= room.count) finished = room.whole = true;
        }
        if (started) glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        if (finished) for (auto& room : b.rooms) if (room.count) room.settle = std::max(room.settle,3);
    }
    lap(1);

    step.reset(); step.reset(new SceneGpuTimer(*this,"bounced: gathering"));
    // The gathering: where light moves, now; elsewhere in turn, until it has gone as far as it goes.
    unsigned gathered = 0;
    bool wanted = false;
    for (auto& room : b.rooms) {
        if (room.active) room.settle = std::max(room.settle,bounces);
        wanted |= room.settle > 0;
    }
    if (wanted) {
        b.gather.Use();
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,3,b.raw_buffer); glBindBufferBase(GL_SHADER_STORAGE_BUFFER,4,b.emitted_buffer);
        glBindImageTexture(SceneLampBounceImage,b.texture,0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA16F);
        send_doors(b.gather_doors);
        const auto gather = [&](SceneLampBounce::Room& room) {
            glUniform1i(b.gather_uniforms.linked,room.whole ? 1 : 0);
            dispatch(b.gather_uniforms.first,b.gather_uniforms.count,room.first,room.count);
            --room.settle; gathered += room.count;
        };
        // Where it moves, and on from there. More points than a share go over by turns, a room at a time: some frames
        // later is soon enough for light that comes by way of the walls, the more so the farther it has come.
        static const int stir_share = int(BounceSetting("-bounce-stir-a-frame",20000,64,4.e6f));
        const auto by_turns = [&](size_t from,size_t to) {
            uint32_t held = 0;
            for (size_t i = from; i < to; ++i) held += b.rooms[size_t(stirred[i])].count;
            const uint32_t turns = at_once && b.fresh ? 1 : std::max(1u,std::min(8u,(held+uint32_t(stir_share)-1)/uint32_t(stir_share)));
            for (size_t i = from; i < to; ++i) if (uint32_t(stirred[i])%turns == uint32_t(b.sequence%turns)) gather(b.rooms[size_t(stirred[i])]);
        };
        by_turns(0,stirred_first); by_turns(stirred_first,stirred.size());
        const bool whole = at_once && (b.fresh || followed);
        int64_t share = whole ? int64_t(b.points)*bounces : gather_share;
        for (int pass = 0; pass < (whole ? bounces : 1); ++pass) {
            if (pass) glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            for (size_t seen = 0; seen < b.order.size() && share > 0; ++seen, b.sweep_at = (b.sweep_at+1)%b.order.size()) {
                auto& room = b.rooms[size_t(b.order[b.sweep_at])];
                if (room.settle <= 0 || (room.active && !whole)) continue;
                gather(room); share -= room.count;
            }
        }
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT|GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,3,b.node_buffer); glBindBufferBase(GL_SHADER_STORAGE_BUFFER,4,b.triangle_buffer);
    }
    (void)doors_moved;
    lap(2);

    step.reset(); step.reset(new SceneGpuTimer(*this,"bounced: bodies"));
    // What moves, and what stands about: the nearest, as many as there is room for.
    static const bool no_bodies = FindArg("-bounce-no-bodies") != 0;
    b.body_of_instance.assign(data.model_instances.size(),-1);
    static thread_local std::vector<std::pair<float,uint32_t>> near_bodies;
    near_bodies.clear();
    for (size_t i = 0; i < data.model_instances.size() && !no_bodies; ++i) {
        const auto& instance = data.model_instances[i];
        if (!instance.visible || !instance.model_count || !instance.has_render_bounds) continue;
        const Vec3 middle = Times(Plus(instance.render_bounds.minimum,instance.render_bounds.maximum),.5f);
        const Vec3 from = Minus(middle,data.shadow_focus);
        near_bodies.emplace_back(Dot(from,from),uint32_t(i));
    }
    const size_t kept = std::min(near_bodies.size(),size_t(SceneLampBounceBodies));
    std::partial_sort(near_bodies.begin(),near_bodies.begin()+ptrdiff_t(kept),near_bodies.end());
    near_bodies.resize(kept);
    // A thing keeps its place from frame to frame, and so what its light was.
    for (auto& slot : b.body_slots) slot.seen = false;
    b.body_slots.resize(SceneLampBounceBodies);
    static thread_local std::unordered_map<uint64_t,uint32_t> slot_of;
    slot_of.clear();
    for (uint32_t s = 0; s < b.body_slots.size(); ++s) if (b.body_slots[s].identity) slot_of[b.body_slots[s].identity] = s;
    static thread_local std::vector<uint32_t> newcomers;
    newcomers.clear();
    for (const auto& each : near_bodies) {
        const auto found = slot_of.find(data.model_instances[each.second].identity);
        if (found == slot_of.end() || b.body_slots[found->second].seen) { newcomers.push_back(each.second); continue; }
        b.body_slots[found->second].seen = true; b.body_of_instance[each.second] = int32_t(found->second);
    }
    uint32_t open = 0;
    for (const uint32_t i : newcomers) {
        while (open < b.body_slots.size() && b.body_slots[open].seen) ++open;
        if (open >= b.body_slots.size()) break;
        b.body_slots[open] = {data.model_instances[i].identity,true,false};
        b.body_of_instance[i] = int32_t(open);
    }
    unsigned bodies = 0;
    if (kept) {
        b.bodies.Use(); send_doors(b.body_doors);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,6,scene_lamp_faces_buffer);
        glUniform1ui(b.body_uniforms.turn,GLuint(b.turn++));
        static thread_local std::vector<float> places;
        static thread_local std::vector<GLint> slots;
        places.clear(); slots.clear();
        const auto send = [&] {
            if (slots.empty()) return;
            glUniform4fv(b.body_uniforms.places,GLsizei(slots.size()),places.data());
            glUniform1iv(b.body_uniforms.slots,GLsizei(slots.size()),slots.data());
            glUniform1ui(b.body_uniforms.count,GLuint(slots.size()));
            glDispatchCompute(GLuint(slots.size()),1,1);
            places.clear(); slots.clear();
        };
        // A tenth of a second to come over to new light, whatever the frame rate.
        const float eased = std::max(.04f,std::min(1.f,1-std::exp(-data.delta_time/.12f)));
        for (const auto& each : near_bodies) {
            const int32_t slot = b.body_of_instance[each.second];
            if (slot < 0) continue;
            const auto& bounds = data.model_instances[each.second].render_bounds;
            const Vec3 middle = Times(Plus(bounds.minimum,bounds.maximum),.5f);
            const float part = b.body_slots[size_t(slot)].lit && !b.fresh ? eased : -1.f;
            places.insert(places.end(),{middle.x,middle.y,middle.z,part});
            uint32_t door = 0;
            for (size_t d = 1; d < b.doors.size() && !door; ++d) if (b.doors[d].identity == data.model_instances[each.second].identity) door = uint32_t(d);
            slots.push_back(GLint((b.body_first+uint32_t(slot)*3)|door<<20));
            b.body_slots[size_t(slot)].lit = true; ++bodies;
            if (slots.size() == size_t(SceneLampBounceBatch)) send();
        }
        send();
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_STORAGE_BARRIER_BIT);
    }
    step.reset();
    for (auto& slot : b.body_slots) if (!slot.seen) slot = {};
    lap(3);
    if (timed || b.fresh)
        AutomatedCaptureLog("bounced light frame=%d rooms read=%u links followed=%u gathered=%u rooms stirred=%u emitters=%u bodies=%u ms: read=%.2f links=%.2f gather=%.2f bodies=%.2f",
            AutomatedCaptureFrameIndex(),rooms_read,followed,gathered,unsigned(stirred.size()),emitters_seen,bodies,spent[0],spent[1],spent[2],spent[3]);
    b.fresh = false;
    for (int i = 0; i < 7; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER,GLuint(i+1),0);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,GLuint(previous_buffer));
    if (previous_program) previous_program->Use(); else ShaderProgram::ClearBinding();
    glActiveTexture(GL_TEXTURE0); Last_texel_unit_set = 0;
    b.ready = true;
}
