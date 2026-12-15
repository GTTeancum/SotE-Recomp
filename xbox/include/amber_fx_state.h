#pragma once
#include <stdint.h>
#include "wide_fx_state.h"

/* A damage flash uses the same white mask across levels. The current
   geometry mode describes preceding triangles, not this RDP rectangle. */
static inline int xb_tinted_fx_state(unsigned pause,uint32_t rgba,uint32_t ch,uint32_t cl){
    return !pause && (rgba>>8)!=0 && (rgba&255)!=0 &&
           ch==0xfc119623 && cl==0xff2fffff;
}
static inline int xb_amber_fx_white(const uint8_t* tmem){
 for(unsigned i=0;i<32;i++)if(tmem[i]!=255)return 0;
 return 1;
}
