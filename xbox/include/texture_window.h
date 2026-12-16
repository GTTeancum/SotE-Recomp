#pragma once
#include <math.h>

/* The sprite builder at 0x8001D7EC starts mirrored sprites one mask
   period past the tile. Fold that interval back into the clamped Xbox
   texture before normalizing HD UVs. Endpoints are texel boundaries. */
static inline void xb_rect_mirror_s(unsigned mode,unsigned mask,unsigned width,float* s0,float* s1) {
    if(mode!=1 || !mask || (1u<<mask)!=width)return;
    float end=2.0f*width;
    if(*s0>=width && *s0<=end && *s1>=width && *s1<=end) {
        *s0=end-*s0;
        *s1=end-*s1;
    }
}

/* A single-level unmasked S axis addresses TMEM, not a power-of-two tile
   repeat. Decode only the footprint used by this triangle, with a texel of
   filtering guard on each side. Positive perspective weights keep interior
   coordinates inside the vertex extrema. No repeat period is invented. */
static inline int xb_texture_s_window(const float s[3],int* origin,unsigned* width) {
    float lo=s[0],hi=s[0];
    for(unsigned i=0;i<3;i++) {
        if(!isfinite(s[i]) || s[i]<-65536.0f || s[i]>65536.0f)return 0;
        if(s[i]<lo)lo=s[i];
        if(s[i]>hi)hi=s[i];
    }
    int first=(int)floorf(lo)-1;
    unsigned needed=(unsigned)((int)ceilf(hi)-first+2);
    unsigned backing=1;while(backing<needed && backing<4096)backing<<=1;
    if(backing<needed)return 0;
    *origin=first;*width=backing;return 1;
}
