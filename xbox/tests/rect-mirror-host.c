#include <assert.h>
#include "texture_window.h"

int main(void) {
    for(unsigned mask=3;mask<=8;mask++) {
        unsigned width=1u<<mask;
        float a=width,b=2*width;
        xb_rect_mirror_s(1,mask,width,&a,&b);
        for(unsigned i=0;i<width;i++) {
            float u=a+(b-a)*(i+0.5f)/width;
            assert((unsigned)u==width-1-i);
            assert((unsigned)(u/width*(width*4))==(width-1-i)*4+2);
        }
    }
    float a=69.25f,b=112;
    xb_rect_mirror_s(1,6,64,&a,&b);
    assert(a==58.75f && b==16);
    xb_rect_mirror_s(1,6,64,&a,&b);
    assert(a==58.75f && b==16);
    a=64;b=128;
    xb_rect_mirror_s(2,6,64,&a,&b);
    xb_rect_mirror_s(0,6,64,&a,&b);
    xb_rect_mirror_s(1,0,64,&a,&b);
    assert(a==64 && b==128);
}
