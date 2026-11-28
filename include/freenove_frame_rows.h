#pragma once
#include <stdint.h>
#include <string.h>
namespace FreenoveRows {
struct Row { int offset; int step; };
// Physical panel 320x480; source is logical portrait or landscape.
inline Row row(unsigned rotation,int y){
    switch(rotation&3u){
        case 1:return {319*480+y,-480};
        case 2:return {(479-y)*320+319,-1};
        case 3:return {479-y,480};
        default:return {y*320,1};
    }
}
inline uint32_t hash(const uint16_t* src,Row r){
    uint32_t h=2166136261u;
    // Address arithmetic stays in signed indices; no out-of-range pointer.
    for(int x=0,at=r.offset;x<320;++x,at+=r.step)
        h=(h^src[at])*16777619u;
    return h;
}
inline void copy(const uint16_t* src,Row r,uint16_t* dst){
    if(r.step==1){memcpy(dst,src+r.offset,320*sizeof(uint16_t));return;}
    for(int x=0,at=r.offset;x<320;++x,at+=r.step)dst[x]=src[at];
}
}
