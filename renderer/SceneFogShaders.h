// Descent 3MASTERED - GPL-3.0-or-later
#pragma once

static constexpr int SceneFogFieldSlices = 64;
static_assert(SceneFogFieldSlices%2==0,"Each scalar fog record spans two original depth intervals");
// A compact 2D group keeps neighboring optical columns together. Each lane
// owns its event bins. Both vector and curve overflow repair fit in 16 KiB.
static constexpr int SceneFogFieldColumns = 8;
static constexpr int SceneFogFieldRows = 4;

// Shared by the reference surface integrator and the view-field compiler.
static const char* SceneFogIntersectionShader = R"GLSL(
vec2 fogProjectedPoint(vec3 p,int drop) {
    return drop == 0 ? p.yz : (drop == 1 ? p.zx : p.xy);
}
bool fogEdge(vec2 start,vec2 finish,vec2 p,float orientation) {
    vec2 edge = (finish-start)*orientation;
    float side = edge.x*(p.y-start.y)-edge.y*(p.x-start.x);
    return side > 0.0 || (side == 0.0 && (edge.y > 0.0 || (edge.y == 0.0 && edge.x < 0.0)));
}
bool fogHit(vec4 packed_a,vec4 packed_b,vec4 packed_c,vec3 direction,out float distance) {
    vec3 a=packed_a.xyz,b=packed_b.xyz,c=packed_c.xyz;
    vec3 n = vec3(packed_a.w,packed_b.w,packed_c.w);
    float denominator = dot(n,direction);
    if (abs(denominator) < 1.e-12) return false;
    distance = dot(n,a-eye)/denominator;
    if (distance < 0.0) return false;
    vec3 p = eye+direction*distance;
    vec3 magnitude = abs(n);
    int drop = magnitude.x >= magnitude.y && magnitude.x >= magnitude.z ? 0 : (magnitude.y >= magnitude.z ? 1 : 2);
    float component = drop == 0 ? n.x : (drop == 1 ? n.y : n.z);
    float orientation = component < 0.0 ? -1.0 : 1.0;
    vec2 pa = fogProjectedPoint(a,drop), pb = fogProjectedPoint(b,drop), pc = fogProjectedPoint(c,drop);
    vec2 point = fogProjectedPoint(p,drop);
    return fogEdge(pa,pb,point,orientation) && fogEdge(pb,pc,point,orientation) && fogEdge(pc,pa,point,orientation);
}
bool fogBounds(vec3 low,vec3 high,vec3 inverse_direction,bvec3 parallel,float length) {
    if (any(bvec3(parallel.x && (eye.x < low.x || eye.x > high.x),
                  parallel.y && (eye.y < low.y || eye.y > high.y),
                  parallel.z && (eye.z < low.z || eye.z > high.z)))) return false;
    vec3 a = (low-eye)*inverse_direction, b = (high-eye)*inverse_direction;
    vec3 entry = min(a,b), exit = max(a,b);
    entry = vec3(parallel.x ? 0.0 : entry.x,parallel.y ? 0.0 : entry.y,parallel.z ? 0.0 : entry.z);
    exit = vec3(parallel.x ? length : exit.x,parallel.y ? length : exit.y,parallel.z ? length : exit.z);
    return max(0.0,max(entry.x,max(entry.y,entry.z))) <= min(length,min(exit.x,min(exit.y,exit.z)));
}
)GLSL";

// Each tile stores a compact bitset over the view-owned boundary candidates.
// No variable-capacity lists, atomics, CPU tile construction, or GPU readback.
static const char* SceneFogTileComputeShader = R"GLSL(
layout(local_size_x=64) in;
layout(std430,binding=0) writeonly buffer FogTiles {uint fog_tiles[];};
void main() {
    int entry=fog_volume_offset+int(gl_GlobalInvocationID.z)*4;
    int base=texelFetch(scene_influences,entry+1).r*4-SCENE_FOG_HEADER_WORDS;
    int first=texelFetch(scene_influences,base).r;
    int count=texelFetch(scene_influences,base+1).r;
    int destination=texelFetch(scene_influences,base+2).r;
    int stride=texelFetch(scene_influences,base+3).r;
    int tile=int(gl_GlobalInvocationID.x),word=int(gl_GlobalInvocationID.y);
    if (word>=stride || tile>=SCENE_FOG_TILE_SIDE*SCENE_FOG_TILE_SIDE) return;
    vec2 low=vec2(tile%SCENE_FOG_TILE_SIDE,tile/SCENE_FOG_TILE_SIDE)*(2.0/float(SCENE_FOG_TILE_SIDE))-1.0;
    vec2 high=low+2.0/float(SCENE_FOG_TILE_SIDE);
    uint mask=0u;
    for (int bit=0;bit<32 && word*32+bit<count;++bit) {
        int record=(base+first)/4+(word*32+bit)*(SCENE_FOG_TRIANGLE_WORDS/4);
        vec4 bounds=texelFetch(scene_fog_nodes,record);
        bool overlaps=all(lessThanEqual(bounds.xy,high)) && all(greaterThanEqual(bounds.zw,low));
        if (overlaps) for (int edge=1;edge<=3;++edge) {
            vec4 plane=texelFetch(scene_fog_nodes,record+edge);
            vec2 corner=vec2(plane.x>=0.0 ? high.x : low.x,plane.y>=0.0 ? high.y : low.y);
            if (dot(plane.xy,corner)+plane.z < -plane.w) overlaps=false;
        }
        if (overlaps) mask|=1u<<bit;
    }
    fog_tiles[destination+tile*stride+word]=mask;
}
)GLSL";

// Compile centered optical columns in one pass. Boundary crossings are binned
// once per ray, analytically integrated per cell, then accumulated in depth.
static const char* SceneFogFieldComputeShader = R"GLSL(
layout(local_size_x=SCENE_FOG_GROUP_X,local_size_y=SCENE_FOG_GROUP_Y) in;
#if SCENE_FOG_INTERVALS
layout(rgba32f,binding=0) writeonly uniform image2D fog_intervals;
#else
layout(SCENE_FOG_FIELD_FORMAT,binding=0) coherent uniform image3D fog_field_output;
#endif
uniform float fog_field_range;
#if SCENE_FOG_COMPACT || SCENE_FOG_INTERVALS
layout(std430,binding=0) buffer FogTiles {uint fog_tiles[];};
#else
layout(std430,binding=0) readonly buffer FogTiles {uint fog_tiles[];};
#endif
uniform int fog_overflow_offset;
const int FOG_SLICES = SCENE_FOG_SLICES;
#if SCENE_FOG_COMPACT
shared int event_bins[SCENE_FOG_EVENT_CAPACITY*SCENE_FOG_LANES];
shared float slope_events[SCENE_FOG_EVENT_CAPACITY*SCENE_FOG_LANES];
shared float depth_events[SCENE_FOG_EVENT_CAPACITY*SCENE_FOG_LANES];
#if SCENE_FOG_CURVE
shared vec2 event_shape[SCENE_FOG_EVENT_CAPACITY*SCENE_FOG_LANES];
#endif
int event_count;
bool event_overflow;
#else
shared float slope_events[FOG_SLICES*SCENE_FOG_LANES];
shared float depth_events[FOG_SLICES*SCENE_FOG_LANES];
#if SCENE_FOG_CURVE
shared vec2 event_shape[FOG_SLICES*SCENE_FOG_LANES];
#endif
#endif
bool fieldEdge(vec4 plane,vec2 sample_position,int flags,int edge) {
    float side=dot(plane.xy,sample_position)+plane.z;
    return side>0.0 || (side==0.0 && (flags&(1<<edge))!=0);
}
void crossingEvent(float z,float sign,float start) {
    int slice = max(0,int(floor(sqrt(max(0.0,z/fog_field_range))*float(FOG_SLICES))));
    if (slice>=FOG_SLICES) return;
#if SCENE_FOG_CURVE
    float h=(float(slice)+0.5)/float(FOG_SLICES);
    // Count crossings and retain their signed integral at the intervening
    // original knot. We don't need twice as many bins to preserve that knot.
    vec2 change=vec2(1.0,sign*max(0.0,h*h*fog_field_range-max(z,start)));
#endif
#if SCENE_FOG_COMPACT
    int lane=int(gl_LocalInvocationIndex);
    int slot=0;
    while (slot<event_count && event_bins[slot*SCENE_FOG_LANES+lane]<slice) ++slot;
    if (slot<event_count && event_bins[slot*SCENE_FOG_LANES+lane]==slice) {
        int address=slot*SCENE_FOG_LANES+lane;
        slope_events[address]+=sign;
        depth_events[address]+=sign*max(z,start);
#if SCENE_FOG_CURVE
        event_shape[address]+=change;
#endif
        return;
    }
    if (event_count==SCENE_FOG_EVENT_CAPACITY) { event_overflow=true; return; }
    for (int move=event_count;move>slot;--move) {
        int to=move*SCENE_FOG_LANES+lane,from=to-SCENE_FOG_LANES;
        event_bins[to]=event_bins[from]; slope_events[to]=slope_events[from]; depth_events[to]=depth_events[from];
#if SCENE_FOG_CURVE
        event_shape[to]=event_shape[from];
#endif
    }
    int address=slot*SCENE_FOG_LANES+lane;
    event_bins[address]=slice;
    slope_events[address]=0.0+sign;
    depth_events[address]=0.0+sign*max(z,start);
#if SCENE_FOG_CURVE
    event_shape[address]=change;
#endif
    ++event_count;
#else
    int address=slice*SCENE_FOG_LANES+int(gl_LocalInvocationIndex);
    slope_events[address] += sign;
    depth_events[address] += sign*max(z,start);
#if SCENE_FOG_CURVE
    event_shape[address]+=change;
#endif
#endif
}
void main() {
#if SCENE_FOG_INTERVALS
    ivec3 size=ivec3(imageSize(fog_intervals),1);
#else
    ivec3 size = imageSize(fog_field_output);
#endif
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(pixel,size.xy))) return;
#if SCENE_FOG_COMPACT || SCENE_FOG_OVERFLOW_REPAIR
    int overflow_address=fog_overflow_offset+pixel.y*size.x+pixel.x;
#if SCENE_FOG_COMPACT
    fog_tiles[overflow_address]=0u;
#else
    if (fog_tiles[overflow_address]==0u) return;
#endif
#endif
    int lane=int(gl_LocalInvocationIndex);
    bool first_volume=true;
    vec2 ndc = (vec2(pixel)+.5)/vec2(size.xy)*2.0-1.0;
    vec3 direction = normalize(camera_forward+camera_right*((ndc.x-projection.z)/projection.x)+
        camera_up*((ndc.y-projection.w)/projection.y));
    float forward_scale = dot(direction,camera_forward);
    float length = fog_field_range/forward_scale;
    bvec3 parallel = lessThan(abs(direction),vec3(1.e-8));
    vec3 inverse_direction = 1.0/vec3(parallel.x ? 1.0 : direction.x,
        parallel.y ? 1.0 : direction.y,parallel.z ? 1.0 : direction.z);
    float start = 0.0;
#if SCENE_FOG_INTERVALS
    vec4 spans=vec4(0);
    int span_count=0;
    bool valid=true;
#endif
    float origin_side = dot(vec4(eye,1),fog_path_plane);
    if (origin_side < 0.0) {
        float advance = dot(direction,fog_path_plane.xyz);
        start = advance > 0.0 ? min(length,-origin_side/advance) : length;
    }
    for (int candidate=0;candidate<fog_volume_count;++candidate) {
        int entry=fog_volume_offset+candidate*4;
        int volume=texelFetch(scene_influences,entry).r;
        int view_nodes=texelFetch(scene_influences,entry+1).r;
        vec4 appearance=texelFetch(scene_fog,volume*3);
        vec4 low=texelFetch(scene_fog,volume*3+1), high=texelFetch(scene_fog,volume*3+2);
        if (!fogBounds(low.xyz,high.xyz,inverse_direction,parallel,length)) continue;
        // Each invocation owns an entire output column. Commit the preceding
        // volume before reading its prefix sums back for the next contribution.
#if SCENE_FOG_INTERVALS
        // Track enters and leaves separately: tile bit order is not ray
        // order. A ray starting inside has an entry at the eye.
        int inside=texelFetch(scene_influences,entry+3).r;
        vec2 enters=vec2(0),leaves=vec2(0);
        int ne=inside==1 ? 1 : 0,nl=0;
        valid=valid && (inside==0 || inside==1);
#else
        if (!first_volume) memoryBarrierImage();
        vec4 density=vec4(appearance.rgb,1.0)/appearance.w;
#if SCENE_FOG_COMPACT
        event_count=0; event_overflow=false;
#else
        for (int i=0;i<FOG_SLICES;++i) {
            slope_events[i*SCENE_FOG_LANES+lane]=0.0; depth_events[i*SCENE_FOG_LANES+lane]=0.0;
#if SCENE_FOG_CURVE
            event_shape[i*SCENE_FOG_LANES+lane]=vec2(0);
#endif
        }
#endif
#endif
        int field_base=view_nodes*4-SCENE_FOG_HEADER_WORDS;
        int first=field_base+texelFetch(scene_influences,field_base).r;
        int mask_base=texelFetch(scene_influences,field_base+2).r;
        int stride=texelFetch(scene_influences,field_base+3).r;
        ivec2 tile=min(ivec2(SCENE_FOG_TILE_SIDE-1),ivec2((vec2(pixel)+.5)/vec2(size.xy)*float(SCENE_FOG_TILE_SIDE)));
        for (int word=0;word<stride;++word) {
            uint mask=fog_tiles[mask_base+(tile.y*SCENE_FOG_TILE_SIDE+tile.x)*stride+word];
            while (mask!=0u) {
                int triangle=word*32+findLSB(mask);
                mask&=mask-1u;
                int record=(first+triangle*SCENE_FOG_TRIANGLE_WORDS)/4;
                vec4 plane=texelFetch(scene_fog_nodes,record+4);
                float denominator=dot(plane.xyz,direction);
                float crossing=plane.w/denominator;
                vec4 inward=texelFetch(scene_fog_nodes,record+5);
                int flags=int(inward.w);
                if (abs(denominator)>=1.e-12 && crossing>1.e-5 && crossing<length &&
                    fieldEdge(texelFetch(scene_fog_nodes,record+1),ndc,flags,0) &&
                    fieldEdge(texelFetch(scene_fog_nodes,record+2),ndc,flags,1) &&
                    fieldEdge(texelFetch(scene_fog_nodes,record+3),ndc,flags,2)) {
                    float sign=dot(inward.xyz,direction)>0.0 ? 1.0 : -1.0;
#if SCENE_FOG_INTERVALS
                    float t=crossing*forward_scale;
                    if(sign>0.0) { if(ne<2) enters[ne]=t; ++ne; }
                    else { if(nl<2) leaves[nl]=t; ++nl; }
#else
                    crossingEvent(crossing*forward_scale,sign,start*forward_scale);
#endif
                }
            }
        }
#if SCENE_FOG_INTERVALS
        // Sorted events must alternate. More crossings, inconsistent
        // windings, or overlapping sheets use the original depth curve;
        // the second dispatch repairs the entire column before shading.
        if(ne==nl+1 && nl<2) { leaves[nl]=fog_field_range; ++nl; }
        if(ne>2 || ne!=nl) {valid=false; continue;}
        if(ne==2) {
            enters=vec2(min(enters.x,enters.y),max(enters.x,enters.y));
            leaves=vec2(min(leaves.x,leaves.y),max(leaves.x,leaves.y));
            if(leaves.x>enters.y) valid=false;
        }
        for(int j=0;j<ne;++j) {
            if(leaves[j]<enters[j]) valid=false;
            float a=max(start*forward_scale,enters[j]),b=leaves[j];
            if(a<b) {
                vec2 segment=vec2(a,candidate==0 ? b : -b);
                if(span_count==0) spans.xy=segment;
                else if(span_count==1) spans.zw=segment;
                else valid=false;
                ++span_count;
            }
        }
#else
        float winding=float(texelFetch(scene_influences,entry+3).r);
#if SCENE_FOG_COMPACT
        if (event_overflow) { fog_tiles[overflow_address]=1u; return; }
        int event_cursor=0;
        int next_event=event_count>0 ? event_bins[lane] : FOG_SLICES;
#endif
        float integrated_length=0.0;
        if (first_volume) imageStore(fog_field_output,ivec3(pixel,0),vec4(0));
        for (int slice=0;slice<FOG_SLICES;++slice) {
#if SCENE_FOG_CURVE
            vec2 changes=vec2(0);
#endif
#if SCENE_FOG_COMPACT
            float slope=0.0,depth=0.0;
            if (slice==next_event) {
                int address=event_cursor*SCENE_FOG_LANES+lane;
                slope=slope_events[address]; depth=depth_events[address];
#if SCENE_FOG_CURVE
                changes=event_shape[address];
#endif
                ++event_cursor;
                next_event=event_cursor<event_count ? event_bins[event_cursor*SCENE_FOG_LANES+lane] : FOG_SLICES;
            }
#else
            int address=slice*SCENE_FOG_LANES+lane;
            float slope=slope_events[address],depth=depth_events[address];
#if SCENE_FOG_CURVE
            changes=event_shape[address];
#endif
#endif
            float low=float(slice)/float(FOG_SLICES),high=float(slice+1)/float(FOG_SLICES);
            float low_z=low*low*fog_field_range,high_z=high*high*fog_field_range;
            float interval=max(0.0,high_z-max(low_z,start*forward_scale));
            // Integrate the oriented occupancy through the cell instead of
            // accepting/missing the whole interval at one jittered depth.
            // Closed non-overlapping boundaries are exact along this column.
            // Clamp overlapping sheets per cell, never amplify their density.
            float occupied=winding*interval+slope*high_z-depth;
            ivec3 output_cell=ivec3(pixel,slice+1);
#if SCENE_FOG_CURVE
            {
                // Keep the two outside knots. One true crossing gives a pair
                // of straight lines meeting at that crossing. For a complex
                // interval retain the original middle knot instead: two old
                // chords in one record, no per-fragment geometry trace.
                float coarse_start=integrated_length, dz=high_z-low_z;
                float h=(float(slice)+0.5)/float(FOG_SLICES), middle_z=h*h*fog_field_range;
                float mid=(middle_z-low_z)/dz, start_z=start*forward_scale;
                bool clipped=start_z>low_z && start_z<high_z;
                float k=0.0,u=mid;
                if(changes.x==1.0 && !clipped && interval>0.0 &&
                    ((winding==1.0 && slope==-1.0) || (winding==0.0 && slope==1.0))) {
                    k=-slope*dz*density.a; u=clamp((depth/slope-low_z)/dz,0.0,1.0);
                    integrated_length+=clamp(occupied,0.0,dz);
                } else if((changes.x!=0.0 || clipped) && interval>0.0) {
                    float raw_mid=winding*max(0.0,middle_z-max(low_z,start_z))+changes.y;
                    float first=clamp(raw_mid,0.0,middle_z-low_z);
                    float total=first+clamp(occupied-raw_mid,0.0,high_z-middle_z);
                    integrated_length+=total;
                    k=(first-mid*total)*density.a/(mid*(1.0-mid));
                } else {
                    if(interval>0.0) integrated_length+=clamp(occupied,0.0,dz);
                }
                vec4 rec=first_volume ? vec4(0) : imageLoad(fog_field_output,output_cell);
                rec.xy+=density.a*vec2(integrated_length,coarse_start);
                if(k!=0.0) {
                    if(rec.z==0.0) rec.zw=vec2(k,u);
                    else {
                        // Independent media may turn at different distances.
                        // Sum their departures from the chord at the old knot.
                        rec.z=(rec.z*min(mid*(1.0-rec.w),(1.0-mid)*rec.w)+
                            k*min(mid*(1.0-u),(1.0-mid)*u))/(mid*(1.0-mid));
                        rec.w=mid;
                    }
                }
                imageStore(fog_field_output,output_cell,rec);
            }
#else
            if (interval>0.0) integrated_length+=clamp(occupied,0.0,high_z-low_z);
            vec4 prior=first_volume ? vec4(0) : imageLoad(fog_field_output,output_cell);
            imageStore(fog_field_output,output_cell,prior+density*integrated_length);
#endif
            winding+=slope;
        }
        first_volume=false;
#endif
    }
#if SCENE_FOG_INTERVALS
    imageStore(fog_intervals,pixel,valid ? spans : vec4(-1,0,0,0));
    fog_tiles[fog_overflow_offset+pixel.y*size.x+pixel.x]=valid ? 0u : 1u;
#else
    if (first_volume) for (int slice=0;slice<size.z;++slice)
        imageStore(fog_field_output,ivec3(pixel,slice),vec4(0));
#endif
}
)GLSL";
