#ifndef CF_VISIBILITY_H
#define CF_VISIBILITY_H
// Protege std::min / std::max dos macros de windows.h.
#pragma push_macro("min")
#pragma push_macro("max")
#undef min
#undef max
#include <array>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <chrono>
#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include "cf_visibility_catalog.h"
// LZMA is only needed for compressed world lumps. A raw, already-decoded .dat
// (asset->decoded == asset->size) is consumed without the SDK, so the visibility
// backend still links on a bare checkout.
#if __has_include("third_party/lzma/LzmaDec.h")
#include "third_party/lzma/LzmaDec.h"
#define CF_VISIBILITY_LZMA 1
#else
#define CF_VISIBILITY_LZMA 0
#endif
// Static map geometry only. No engine calls, injection, or target writes.
//
// Loader::query(a, b) -> 0 unavailable, 1 clear line of sight, 2 obstructed.
// Callers MUST treat 0 as "no data" and fall back; 0 is not "blocked".
namespace cf_visibility {
struct Point {float x,y,z;};
inline Point sub(Point a,Point b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
inline Point cross(Point a,Point b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
inline float product(Point a,Point b){return a.x*b.x+a.y*b.y+a.z*b.z;}
inline bool valid(Point p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z)&&fabsf(p.x)<1e7f&&fabsf(p.y)<1e7f&&fabsf(p.z)<1e7f;}
inline float axis(Point p,int n){return n==0?p.x:n==1?p.y:p.z;}
struct Box {
    Point low{1e30f,1e30f,1e30f},high{-1e30f,-1e30f,-1e30f};
    void add(Point p){low={std::min(low.x,p.x),std::min(low.y,p.y),std::min(low.z,p.z)};high={std::max(high.x,p.x),std::max(high.y,p.y),std::max(high.z,p.z)};}
    bool intersects(Point a,Point d)const{
        float lo=0,hi=1;
        for(int k=0;k<3;k++){
            float origin=axis(a,k),dir=axis(d,k),mn=axis(low,k),mx=axis(high,k);
            if(fabsf(dir)<1e-9f){if(origin<mn||origin>mx)return false;continue;}
            float t=(mn-origin)/dir,u=(mx-origin)/dir;if(t>u)std::swap(t,u);
            lo=std::max(lo,t);hi=std::min(hi,u);if(lo>hi)return false;
        }return true;
    }
};
struct Triangle {Point a,b,c;};
inline bool hit(const Triangle& t,Point origin,Point direction){
    if(!(product(direction,direction)>1e-12f))return false;
    Point e1=sub(t.b,t.a),e2=sub(t.c,t.a),h=cross(direction,e2);float det=product(e1,h);
    if(fabsf(det)<1e-7f)return false;
    float inv=1/det;Point s=sub(origin,t.a);float u=product(s,h)*inv;
    if(u<-.00001f||u>1.00001f)return false;
    Point q=cross(s,e1);float v=product(direction,q)*inv;if(v<-.00001f||u+v>1.00001f)return false;
    float distance=product(e2,q)*inv,length=sqrtf(product(direction,direction));
    float margin=std::min(.1f,.5f/std::max(length,.001f));return distance>margin&&distance<1-margin;
}
class Bytes {
    const std::vector<unsigned char>& data;
public:
    size_t pos=0;
    explicit Bytes(const std::vector<unsigned char>& b):data(b){}
    const unsigned char* take(size_t n){if(n>data.size()-std::min(pos,data.size()))throw std::runtime_error("truncated geometry");const auto* p=data.data()+pos;pos+=n;return p;}
    template<class T>T get(){T value;memcpy(&value,take(sizeof(T)),sizeof(T));return value;}
    uint32_t count(uint32_t maximum=2000000){uint32_t n=get<uint32_t>();if(n>maximum)throw std::runtime_error("geometry count");return n;}
    Point point(){Point p=get<Point>();if(!valid(p))throw std::runtime_error("geometry coordinate");return p;}
};
class World {
    struct Node {Box bounds;uint32_t start=0,count=0,left=0,right=0;};
    std::vector<Triangle> triangles;
    std::vector<Node> nodes;
    Box extents;
    uint32_t build(uint32_t begin,uint32_t end){
        uint32_t id=(uint32_t)nodes.size();nodes.push_back({});Box box,centers;
        for(uint32_t i=begin;i<end;i++){const auto& t=triangles[i];box.add(t.a);box.add(t.b);box.add(t.c);centers.add({(t.a.x+t.b.x+t.c.x)/3,(t.a.y+t.b.y+t.c.y)/3,(t.a.z+t.b.z+t.c.z)/3});}
        nodes[id].bounds=box;
        if(end-begin<=8){nodes[id].start=begin;nodes[id].count=end-begin;return id;}
        Point span=sub(centers.high,centers.low);int k=span.y>span.x?1:0;if(span.z>axis(span,k))k=2;
        uint32_t middle=begin+(end-begin)/2;
        std::nth_element(triangles.begin()+begin,triangles.begin()+middle,triangles.begin()+end,[k](const Triangle& a,const Triangle& b){return axis(a.a,k)+axis(a.b,k)+axis(a.c,k)<axis(b.a,k)+axis(b.b,k)+axis(b.c,k);});
        uint32_t left=build(begin,middle),right=build(middle,end);nodes[id].left=left;nodes[id].right=right;return id;
    }
public:
    void clear(){triangles.clear();nodes.clear();extents={};}
    size_t size()const{return triangles.size();}
    bool parse(const std::vector<unsigned char>& data){
        clear();try{
            Bytes b(data);uint32_t header[15];for(auto& v:header)v=b.get<uint32_t>();
            if(header[0]!=85)return false;
            uint32_t first=(uint32_t)data.size();for(int k=1;k<=6;k++){if(header[k]<60||header[k]>data.size())return false;first=std::min(first,header[k]);}
            b.take(b.count(1024*1024));Point low=b.point(),high=b.point();b.point();extents.low=low;extents.high=high;
            if(low.x>=high.x||low.y>=high.y||low.z>=high.z)return false;
            b.take(24);uint32_t tree=b.count(10000000);b.take(4);if(!tree)return false;b.take((tree+7)/8);
            uint32_t models=b.count(10000);if(!models)return false;bool main=false;
            for(uint32_t model=0;model<models;model++){
                b.take(4);uint32_t flags=b.get<uint32_t>();uint16_t name_size=b.get<uint16_t>();if(name_size>1024)return false;b.take(name_size);
                uint32_t np=b.count(),planes=b.count(),surfaces=b.count(),portals=b.count(),polys=b.count(),leaves=b.count(),vertices=b.count(8000000);
                b.take(8);uint32_t nnode=b.count();if(portals)return false;
                b.point();b.point();b.point();uint32_t names=b.count(16*1024*1024),textures=b.count();const auto* text=b.take(names);
                if((uint32_t)std::count(text,text+names,(unsigned char)0)!=textures)return false;
                const auto* sizes=b.take(polys);uint64_t total=0;for(uint32_t i=0;i<polys;i++){if(sizes[i]<3||sizes[i]>128)return false;total+=sizes[i];}if(total!=vertices)return false;
                for(uint32_t i=0;i<leaves;i++){uint16_t lists=b.get<uint16_t>();if(lists==65535)b.take(2);else for(uint32_t j=0;j<lists;j++){b.take(2);b.take(b.get<uint16_t>());}}
                b.take((size_t)planes*16);std::vector<uint32_t> sf(surfaces);for(auto& f:sf){f=b.get<uint32_t>();b.take(4);}
                struct Poly {uint32_t surface,start;uint8_t count;};std::vector<Poly> polygons;std::vector<uint32_t> indices;
                bool use=(flags&4)!=0&&(flags&2)==0;if(use&&main)return false;if(use)main=true;
                if(use){polygons.reserve(polys);indices.reserve(vertices);}
                for(uint32_t i=0;i<polys;i++){
                    uint32_t surface=b.get<uint32_t>(),plane=b.get<uint32_t>();if(surface>=surfaces||plane>=planes)return false;
                    if(use)polygons.push_back({surface,(uint32_t)indices.size(),sizes[i]});
                    for(uint32_t j=0;j<sizes[i];j++){uint32_t v=b.get<uint32_t>();if(v>=np)return false;if(use)indices.push_back(v);}
                }
                for(uint32_t i=0;i<nnode;i++){uint32_t poly=b.get<uint32_t>();b.take(2);int32_t a=b.get<int32_t>(),c=b.get<int32_t>();if(poly>=polys||a< -2||c< -2||a>=(int32_t)nnode||c>=(int32_t)nnode)return false;}
                std::vector<Point> points;if(use)points.reserve(np);for(uint32_t i=0;i<np;i++){Point p=b.point();if(use)points.push_back(p);}
                int32_t root=b.get<int32_t>();if(root< -2||root>=(int32_t)nnode||b.get<uint32_t>())return false;
                if(use)for(const auto& p:polygons){
                    uint32_t surface=sf[p.surface];
                    // Ignore non-solid, invisible, transparent, and sky surfaces.
                    if(!(surface&1)||(surface&(2|4|8|16)))continue;
                    Point a=points[indices[p.start]];
                    for(uint32_t k=1;k+1<p.count;k++){
                        Triangle t{a,points[indices[p.start+k]],points[indices[p.start+k+1]]};Point n=cross(sub(t.b,t.a),sub(t.c,t.a));
                        if(product(n,n)<1e-8f)continue;if(triangles.size()>=2000000)return false;triangles.push_back(t);
                    }
                }
            }
            if(b.pos!=first||triangles.empty())return false;
            nodes.reserve(triangles.size()/3);build(0,(uint32_t)triangles.size());return true;
        }catch(...){clear();return false;}
    }
    // 0 = unavailable, 1 = clear static line of sight, 2 = obstructed.
    int query(Point start,Point end)const{
        if(nodes.empty()||!valid(start)||!valid(end))return 0;
        for(int k=0;k<3;k++)if(axis(start,k)<axis(extents.low,k)-1024||axis(start,k)>axis(extents.high,k)+1024||axis(end,k)<axis(extents.low,k)-1024||axis(end,k)>axis(extents.high,k)+1024)return 0;
        Point direction=sub(end,start);if(!(product(direction,direction)>1e-12f))return 0;uint32_t stack[128],top=0;stack[top++]=0;
        while(top){const auto& node=nodes[stack[--top]];if(!node.bounds.intersects(start,direction))continue;
            if(node.count){for(uint32_t i=0;i<node.count;i++)if(hit(triangles[node.start+i],start,direction))return 2;}
            else{if(top+2>128)return 0;stack[top++]=node.left;stack[top++]=node.right;}
        }return 1;
    }
    // Nearest walkable static surface below the actual movement body's feet.
    // Kept separate from line-of-sight margins and endpoint rejection.
    bool floor(Point feet,float reach,float& clearance)const{
        clearance=-1;if(nodes.empty()||!valid(feet)||!std::isfinite(reach)||reach<=0||reach>128)return false;
        Point start{feet.x,feet.y+.5f,feet.z},direction{0,-reach-.5f,0};float nearest=2;
        for(int k=0;k<3;k++)if(axis(start,k)<axis(extents.low,k)-256||axis(start,k)>axis(extents.high,k)+256)return false;
        uint32_t stack[128],top=0;stack[top++]=0;
        while(top){const auto& node=nodes[stack[--top]];if(!node.bounds.intersects(start,direction))continue;
            if(node.count){for(uint32_t i=0;i<node.count;i++){
                const auto& t=triangles[node.start+i];Point e1=sub(t.b,t.a),e2=sub(t.c,t.a),normal=cross(e1,e2);
                if(normal.y*normal.y<product(normal,normal)*.5f)continue;
                Point h=cross(direction,e2);float det=product(e1,h);if(fabsf(det)<1e-7f)continue;
                float inv=1/det;Point s=sub(start,t.a);float u=product(s,h)*inv;if(u<0||u>1)continue;
                Point q=cross(s,e1);float v=product(direction,q)*inv;if(v<0||u+v>1)continue;
                float fraction=product(e2,q)*inv;if(fraction>=0&&fraction<=1&&fraction<nearest)nearest=fraction;
            }}else{if(top+2>128)return false;stack[top++]=node.left;stack[top++]=node.right;}
        }
        if(nearest>1)return false;clearance=nearest*(reach+.5f)-.5f;return clearance>=-.5f;
    }
    void synthetic(const std::vector<Triangle>& input,Point low,Point high){clear();triangles=input;extents.low=low;extents.high=high;if(!triangles.empty())build(0,(uint32_t)triangles.size());}
};
inline uint32_t checksum(const std::vector<unsigned char>& data){
    static const auto table=[](){std::array<uint32_t,256> t{};for(uint32_t i=0;i<256;i++){uint32_t c=i;for(int k=0;k<8;k++)c=(c>>1)^(0xEDB88320u&(~(c&1)+1));t[i]=c;}return t;}();
    uint32_t c=~0u;for(unsigned char b:data)c=table[(c^b)&255]^(c>>8);return ~c;
}
#if CF_VISIBILITY_LZMA
inline void* allocate(ISzAllocPtr,size_t size){return malloc(size);}
inline void release(ISzAllocPtr,void* p){free(p);}
inline bool decode(const std::vector<unsigned char>& input,uint32_t expected,std::vector<unsigned char>& output){
    output.clear();if(input.size()<13||expected<60||expected>128*1024*1024)return false;
    uint64_t declared=0;memcpy(&declared,input.data()+5,8);uint32_t dictionary=0;memcpy(&dictionary,input.data()+1,4);
    if(declared!=expected||dictionary>64*1024*1024)return false;
    try{output.resize(expected);}catch(...){return false;}
    SizeT target=expected,source=input.size()-13;ISzAlloc allocator{allocate,release};ELzmaStatus status;
    SRes result=LzmaDecode(output.data(),&target,input.data()+13,&source,input.data(),5,LZMA_FINISH_END,&status,&allocator);
#ifdef CF_VISIBILITY_DIAGNOSTICS
    if(result!=SZ_OK||target!=expected||source!=input.size()-13||(status!=LZMA_STATUS_FINISHED_WITH_MARK&&status!=LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK))fprintf(stderr,"DECODE result=%d output=%zu/%u input=%zu/%zu status=%d\n",result,target,expected,source,input.size()-13,(int)status);
#endif
    // The installed streams declare their output length and omit an end marker.
    bool complete=status==LZMA_STATUS_FINISHED_WITH_MARK||status==LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK;
    if(result!=SZ_OK||target!=expected||source!=input.size()-13||!complete){output.clear();return false;}return true;
}
#endif // CF_VISIBILITY_LZMA
class Loader {
    std::string current;
    std::filesystem::path directory;
    const char* state="unavailable";
    double retry=0;
    World world;
public:
    void set_directory(const std::wstring& path){
        std::filesystem::path found(path);bool located=false;
        for(int i=0;!found.empty()&&i<3;i++){std::error_code error;
            if(std::filesystem::is_directory(found/L"rez",error)){located=true;break;}
            auto parent=found.parent_path();if(parent==found)break;found=parent;
        }
        if(!located)found.clear();
        if(directory!=found){directory=found;current.clear();world.clear();retry=0;}
    }
    const char* status()const{return state;}
    bool ready()const{return !strcmp(state,"ready");}
    size_t triangles()const{return world.size();}
    int query(Point a,Point b)const{return !strcmp(state,"ready")?world.query(a,b):0;}
    bool floor(Point feet,float reach,float& clearance)const{return !strcmp(state,"ready")&&world.floor(feet,reach,clearance);}
    bool select(std::string map){
        size_t slash=map.find_last_of("/\\");if(slash!=std::string::npos)map=map.substr(slash+1);
        for(char& c:map)c=(char)tolower((unsigned char)c);
        if(map.size()>4&&map.substr(map.size()-4)==".dat")map.resize(map.size()-4);
        if(map.empty()){state="map_unavailable";return false;}
        double now=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if(map==current){if(!strcmp(state,"ready"))return true;if(now<retry)return false;}
        current=map;retry=now+5;world.clear();state="map_unavailable";
        const Asset* asset=nullptr;for(const auto& a:assets)if(map==a.name){asset=&a;break;}
        if(!asset)return false;if(directory.empty()){state="directory_unavailable";return false;}
        try{
            auto path=directory/std::filesystem::path(asset->archive);std::ifstream file(path,std::ios::binary|std::ios::ate);
            if(!file){state="archive_missing";return false;}auto size=file.tellg();if(size<0||(uint64_t)size<(uint64_t)asset->offset+asset->size||asset->size>128*1024*1024){state="archive_bounds";return false;}
            std::vector<unsigned char> compressed(asset->size);file.seekg(asset->offset);if(!file.read((char*)compressed.data(),compressed.size()))return false;
            if(checksum(compressed)!=asset->crc){state="content_mismatch";return false;}
            std::vector<unsigned char> expanded;
            if(asset->decoded==compressed.size()){
                expanded=compressed; // raw, already-decoded world lump
            }else{
#if CF_VISIBILITY_LZMA
                if(!decode(compressed,asset->decoded,expanded)){state="decode_failed";return false;}
#else
                state="decode_unavailable";return false;
#endif
            }
            if(!world.parse(expanded)){world.clear();state="geometry_unsupported";return false;}
            state="ready";return true;
        }catch(...){world.clear();state="load_failed";return false;}
    }
};
}
#pragma pop_macro("max")
#pragma pop_macro("min")
#endif
