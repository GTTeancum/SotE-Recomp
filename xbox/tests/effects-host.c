#include <assert.h>
#include <stdio.h>
#include "audio_queue.h"
#include "../src/effects.c"

static FILE *rom;
volatile unsigned xb_movie_playing;
void xb_media_lock(void) {}
void xb_media_unlock(void) {}
int xb_rom_raw(uint32_t offset, void *dst, uint32_t size) {
    return fseek(rom, offset, SEEK_SET) || fread(dst,1,size,rom)!=size;
}
int main(int argc, char **argv) {
    assert(argc==2 || argc==3);
    rom=fopen(argv[1],"rb");
    assert(rom);
    xb_effects_init();
    fclose(rom);
    printf("%u loaded, %u bytes\n",sote_effect_status[0],sote_effect_status[1]);
    assert(bank[0x68].bytes==2772);
    assert(sote_effect_status[0]==117 && sote_effect_status[1]==646083);
    if (argc==3) {
        /* Optional independent reference, the mono 11.025 kHz PC effect. */
        FILE *wav=fopen(argv[2],"rb");
        assert(wav && !fseek(wav,44,SEEK_SET));
        channel v={.sound=&bank[0x68]};
        double xx=0, yy=0, xy=0;
        for (unsigned n=0;n<4918;++n) {
            if (!(n%16)) decode(&v);
            int16_t y;
            assert(fread(&y,sizeof(y),1,wav)==1);
            int x=v.samples[2+n%16];
            xx+=x*x;
            yy+=y*y;
            xy+=x*y;
        }
        fclose(wav);
        printf("PC PISTOL3 waveform correlation %.5f\n",xy/sqrt(xx*yy));
        assert(xy/sqrt(xx*yy)>0.98);
    }
    assert(!xb_effect_request(XB_EFFECT_LOCAL,4,0x61,0x3e800000,28000,64,1,0));
    assert(!xb_effect_request(XB_EFFECT_LOCAL,4,0x68,0x3e800000,0,64,0,0));
    assert(!xb_effect_request(XB_EFFECT_LOCAL,4,999,0x3e800000,28000,64,0,0));
    assert(xb_effect_request(XB_EFFECT_LOCAL,4,0x68,0x3e800000,28000,64,0,0));
    int16_t out[2*XB_DMA_FRAMES]={0};
    xb_effects_mix_locked(out,XB_DMA_FRAMES);
    unsigned onset=0, peak=0;
    for (unsigned i=0;i<XB_DMA_FRAMES;++i) {
        if (abs(out[i*2])>peak) peak=abs(out[i*2]);
        if (!onset && peak>=8192) onset=i;
    }
    printf("blaster first block: -12 dBFS at frame %u, peak %u\n",onset,peak);
    /* Verify the body of the attack, not just the quiet lead-in. */
    assert(peak>=12000 && onset>0 && onset<192);
    assert(abs(out[0])<2 && abs(out[1])<2);
    unsigned blocks=1;
    while (voices[VOICES-1].sound && blocks<200) {
        memset(out,0,sizeof(out));
        xb_effects_mix_locked(out,XB_DMA_FRAMES);
        ++blocks;
    }
    assert(blocks==82 && sote_effect_status[4]==1);
    assert(xb_block_attacks.local_count==1);
    xb_block_attacks=(xb_effect_attacks){0};
    /* Fill every slot with other effects, including local sounds. A
       subsequent player shot must still start in the next descriptor. */
    for(unsigned i=0;i<WORLD_VOICES;i++)
        assert(xb_effect_request(XB_EFFECT_WORLD,2,0x0f,0x3e800000,32767,0,0,0));
    for(unsigned i=WORLD_VOICES;i<VOICES;i++)
        assert(xb_effect_request(XB_EFFECT_LOCAL,2,0x0f,0x3e800000,32767,0,0,0));
    memset(out,0,sizeof(out));
    xb_effects_mix_locked(out,XB_DMA_FRAMES);
    for(unsigned i=0;i<XB_DMA_FRAMES;++i) assert(!out[2*i+1]);
    assert(sote_effect_status[4]==1+VOICES);
    xb_block_attacks=(xb_effect_attacks){0};
    assert(xb_effect_request(XB_EFFECT_LOCAL,4,0x68,0x3e800000,28000,64,0,0));
    memset(out,0,sizeof(out));
    xb_effects_mix_locked(out,XB_DMA_FRAMES);
    assert(sote_effect_status[3]==1 && xb_block_attacks.local_count==1);
    assert(abs(out[2*onset+1])>=8192);
    assert(xb_effect_request(XB_EFFECT_WORLD,1,0x0f,0x3e800000,32767,0,0,0));
    assert(sote_effect_status[11]==1); /* priority loss, no delayed replay */
    xb_effects_clear_locked();
    unsigned loops=0;
    unsigned fallbacks=sote_effect_status[10];
    for (unsigned id=0;id<SOUNDS;id++) if (bank[id].data) {
        const effect *e=&bank[id];
        for (unsigned local=0;local<=1;++local) {
            channel *v=&voices[(local ? VOICES : WORLD_VOICES)-1];
            unsigned mixed=sote_effect_status[4];
            assert(xb_effect_request(local ? XB_EFFECT_LOCAL : XB_EFFECT_WORLD,
                                     4,id,0x3e800000,28000,64,0,0));
            assert(v->sound==e && !v->pos);
            unsigned count=0;
            while (v->sound && ++count<2000) {
                memset(out,0,sizeof(out));
                xb_effects_mix_locked(out,XB_DMA_FRAMES);
                if (count==1) assert(sote_effect_status[4]==mixed+1);
            }
            assert(!v->sound && sote_effect_status[4]==mixed+1);
        }

        /* Same-frame updates coalesce, a weaker update in the next frame
           must change pan and volume without restarting the sample. */
        assert(xb_effect_request(XB_EFFECT_WORLD,3,id,0x3e800000,27000,0,1,UINT32_MAX));
        channel *v=&voices[WORLD_VOICES-1];
        memset(out,0,sizeof(out));
        xb_effects_mix_locked(out,XB_DMA_FRAMES);
        unsigned pos=v->pos, phase=v->phase;
        assert(pos && v->sound==e);
        assert(xb_effect_request(XB_EFFECT_WORLD,3,id,0x3e800000,10000,127,1,UINT32_MAX));
        assert(v->gain==27000 && !v->right);
        assert(xb_effect_request(XB_EFFECT_WORLD,3,id,0x3f000000,10000,127,1,0));
        assert(v->gain==10000 && !v->left && v->pos==pos && v->phase==phase);
        xb_effects_tick(1,1000);
        assert(v->gain==10000);
        xb_effects_tick(2,1000);
        assert(v->gain==9000);
        xb_effects_tick(3,10000);
        assert(!v->sound);
        memset(out,0,sizeof(out));
        xb_effects_mix_locked(out,XB_DMA_FRAMES);
        for(unsigned j=48;j<2*XB_DMA_FRAMES;++j) assert(out[j]==0);
        if (!e->loop_end) continue;

        /* Compare two wraps against a straight decode, sample by sample,
           including the non-frame-aligned loop and interpolation seam. */
        ++loops;
        int16_t *pcm=malloc(e->bytes/9*16*sizeof(*pcm));
        assert(pcm);
        channel ref={.sound=e};
        for (unsigned i=0;i<e->bytes/9;++i) {
            decode(&ref);
            memcpy(pcm+16*i,ref.samples+2,16*sizeof(*pcm));
        }
        assert(xb_effect_request(XB_EFFECT_WORLD,3,id,0x3f000000,32767,0,1,8));
        uint64_t cursor=e->skip ? ((e->skip+1)<<16)+e->fraction : 0;
        uint64_t end=(uint64_t)e->loop_end<<16;
        unsigned wraps=0;
        int prior=0;
        while (wraps<2) {
            memset(out,0,sizeof(out));
            xb_effects_mix_locked(out,XB_DMA_FRAMES);
            assert(v->sound==e);
            for (unsigned j=0;j<XB_DMA_FRAMES;++j) {
                if (cursor>=end) {
                    cursor-=end-((uint64_t)e->loop_begin<<16);
                    ++wraps;
                }
                unsigned n=cursor>>16;
                int frac=cursor&65535;
                if (n) prior=pcm[n-1];
                if (wraps && n==e->loop_begin) prior=pcm[e->loop_end-1];
                int sample=(prior*(65536-frac)+pcm[n]*frac)>>16;
                assert(out[2*j]==(sample*32767>>15) && !out[2*j+1]);
                cursor+=v->step;
            }
        }
        free(pcm);
        xb_effects_clear_locked();
    }
    assert(loops==22 && fallbacks==sote_effect_status[10]);
    puts("PASS local and positional effects, priority, continuous updates, release and loop seams");
}
