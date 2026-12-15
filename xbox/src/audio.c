#include "rdram_guard.h"
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <string.h>
#include "runtime.h"
#include "audio_queue.h"
#include "hardware_test.h"
#include "performance.h"
#include "console_budget.h"
void xb_unsupported(uint32_t id) __attribute__((noreturn));
void xb_post_event(unsigned event);
static SDL_AudioDeviceID device;
void xb_pause_for_reset(void){if(device)SDL_PauseAudioDevice(device,1);}
/* This subsystem and its single DMA worker live for the XBE lifetime.
 * Frequency changes reopen a device, not another subsystem reference. */
static int audio_initialized;
static SDL_Thread* dma_worker;
static int service_dma(void* unused) {
    extern void xb_audio_dma_service(void);
    (void)unused;
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    for(;;){
        xb_audio_dma_service();
        if(xb_perf_enabled==XB_PROFILE_RETAIL)xb_perf_audio_thread(1);
        SDL_Delay(1); /* service the staged block within one 5.33 ms descriptor */
    }
    return 0;
}
static struct {uint8_t pcm[65536];unsigned length,position;} buffers[2];
static unsigned head,count;
volatile struct {uint32_t frequency,submissions,completed,callbacks,bytes,nonzero;} sote_audio_status;
/* Track silence inserted by SDL's source callback separately from AC97 halts.
 * Counts are stereo sample frames at the 48 kHz device rate. */
volatile struct {
    uint32_t requested_frames, missing_frames, gaps, longest_gap, rejected_buffers, priming_frames;
} sote_audio_supply;
static unsigned current_gap;
/* A scene load can stop guest AI submissions in the middle of a sound.
   Ease the last sample to zero in the empty space, then ease the new
   sound in. Never shorten the stream or touch uninterrupted playback. */
static int16_t last_frame[2];
static void smooth_edge(Uint8 *pcm,unsigned bytes,int fading_out) {
    unsigned frames=bytes/4;
    if(frames>64)frames=64;
    for(unsigned i=0;i<frames;i++) {
        int16_t pair[2];
        if(fading_out)memcpy(pair,last_frame,4);
        else memcpy(pair,pcm+4*i,4);
        int gain=(int)(fading_out?frames-i-1:i+1);
        for(int ch=0;ch<2;ch++)pair[ch]=(int16_t)(pair[ch]*gain/(int)frames);
        memcpy(pcm+4*i,pair,4);
    }
}
/* In a hardware run, distinguish a silent loading interval from a cut
   through live native audio. Sample the edges before adding the HD track. */
volatile uint32_t sote_audio_edges[32][4]; /* poll, movie, peak before, peak after */
static unsigned last_peak;
static unsigned edge_peak(const Uint8 *data,unsigned bytes) {
    unsigned peak=0;
    for(unsigned i=0;i+1<bytes;i+=2) {
        int16_t sample;
        memcpy(&sample,data+i,sizeof(sample));
        unsigned magnitude=sample<0?-(int)sample:sample;
        if(magnitude>peak)peak=magnitude;
    }
    return peak;
}
static void record_edge(const Uint8 *pcm,unsigned bytes,int exhausted) {
    extern volatile uint32_t sote_input_status[8];
    extern volatile unsigned xb_movie_playing;
    unsigned gaps=sote_audio_supply.gaps;
    if(bytes){
        unsigned n=bytes<256?bytes:256;
        if(current_gap)sote_audio_edges[(gaps-1)%32][3]=edge_peak(pcm,n);
        last_peak=edge_peak(pcm+bytes-n,n);
    }
    if(exhausted && (!current_gap || bytes)) {
        volatile uint32_t *edge=sote_audio_edges[gaps%32];
        edge[0]=sote_input_status[0];
        edge[1]=xb_movie_playing;
        edge[2]=last_peak;
        edge[3]=UINT32_MAX;
    }
}
/* Mix directly at the device rate. Phase spans callbacks and AI transfers.
   Retire guest buffers only as their samples are consumed. */
static unsigned phase,started;
static unsigned render_ai(Uint8 *out,unsigned frames) {
    unsigned written=0;
    while(written<frames && count){
        unsigned pos=buffers[head].position;
        const Uint8 *a=buffers[head].pcm+pos;
        const Uint8 *b=pos+4<buffers[head].length ? a+4 :
            count==2 ? buffers[head^1].pcm : a;
        int16_t first[2],second[2];
        memcpy(first,a,4);
        memcpy(second,b,4);
        for(unsigned ch=0;ch<2;ch++){
            int diff=second[ch]-first[ch];
            first[ch]+=(diff*(int)(phase>>1))/24000;
        }
        memcpy(out+4*written,first,4);
        ++written;
        phase+=sote_audio_status.frequency;
        if(phase<48000)continue;
        phase-=48000;
        buffers[head].position+=4;
        sote_audio_status.bytes+=4;
        if(buffers[head].position==buffers[head].length){
            head^=1;
            count--;
            sote_audio_status.completed++;
            xb_post_event(6);
        }
    }
    return written;
}

static void consume(void* unused,Uint8* output,int length) {
    if(xb_perf_enabled==XB_PROFILE_RETAIL)xb_perf_audio_thread(0);
    (void)unused;
    unsigned frames=(unsigned)length/4;
    sote_audio_supply.requested_frames+=frames;
    sote_audio_status.callbacks++;
    unsigned written=render_ai(output,frames);
    if(!written && !started){
        memset(output,0,length);
        sote_audio_supply.priming_frames+=frames;
        return;
    }
    if(xb_hardware_test)record_edge(output,written*4,written<frames);
    if(written){
        started=1;
        if(current_gap)smooth_edge(output,written*4,0);
        memcpy(last_frame,output+4*(written-1),4);
        current_gap=0;
    }
    if(written<frames){
        unsigned missing=frames-written;
        Uint8 *tail=output+written*4;
        memset(tail,0,missing*4);
        if(!current_gap){
            smooth_edge(tail,missing*4,1);
            sote_audio_supply.gaps++;
        }
        phase=0;
        current_gap+=missing;
        sote_audio_supply.missing_frames+=missing;
        if(current_gap>sote_audio_supply.longest_gap)sote_audio_supply.longest_gap=current_gap;
    }
}
void osAiSetFrequency_recomp(uint8_t* rdram,recomp_context* ctx) {
    (void)rdram;unsigned frequency=(uint32_t)ctx->r4;
    if(frequency<8000 || frequency>48000){ctx->r2=-1;return;}
    if(device && frequency==sote_audio_status.frequency){ctx->r2=frequency;return;}
    if(device){SDL_CloseAudioDevice(device);device=0;xb_budget_mark(XB_BUDGET_AUDIO_CLOSE,sote_audio_status.frequency);}
    xb_hardware_note("audio-open",frequency);
    if(!audio_initialized) {
        if(SDL_InitSubSystem(SDL_INIT_AUDIO)<0)xb_unsupported(0xE3000001);
        audio_initialized=1;
    }
    SDL_AudioSpec desired={0},obtained={0};
    desired.freq=48000;desired.format=AUDIO_S16LSB;desired.channels=2;
    desired.samples=XB_DMA_FRAMES;desired.callback=consume;
    head=count=current_gap=phase=started=0;
    memset(last_frame,0,sizeof(last_frame));
    device=SDL_OpenAudioDevice(NULL,0,&desired,&obtained,0);
    if(!device)xb_unsupported(0xE3000002);
    if(!dma_worker)dma_worker=SDL_CreateThread(service_dma,"SotE AC97 service",NULL);
    if(!dma_worker)xb_unsupported(0xE3000004);
    xb_budget_mark(XB_BUDGET_AUDIO_OPEN,frequency);
    if(obtained.freq!=48000 || obtained.samples!=XB_DMA_FRAMES || obtained.format!=AUDIO_S16LSB || obtained.channels!=2)
        xb_unsupported(0xE3000003);
    sote_audio_status.frequency=frequency;ctx->r2=frequency;
    SDL_PauseAudioDevice(device,0);
    xb_hardware_note("audio-started",frequency);
}
void osAiSetNextBuffer_recomp(uint8_t* rdram,recomp_context* ctx) {
    uint32_t address=(uint32_t)ctx->r4&0x1fffffff,size=(uint32_t)ctx->r5;
    if(!device || (address&7) || (size&7) || !size || size>65536 || address>0x800000-size) {
        ctx->r2=-1;return;
    }
    xb_rdram_offset(address,size,XB_RDRAM_AI);
    uint64_t timer=xb_perf_begin();
    SDL_LockAudioDevice(device);
    if(count==2){sote_audio_supply.rejected_buffers++;SDL_UnlockAudioDevice(device);xb_perf_end(XB_PERF_PCM_QUEUE,timer);ctx->r2=-1;return;}
    unsigned index=(head+count)%2;
    /* RDRAM is word-swapped. Rotate each already bounds-checked stereo
       word to put left then right into SDL's little-endian buffer. */
    unsigned nonzero=0;
    for(unsigned i=0;i<size;i+=4) {
        uint32_t pair;
        __builtin_memcpy(&pair,rdram+address+i,4);
        nonzero+=(pair>>16)!=0;nonzero+=(pair&65535)!=0;
        pair=(pair<<16)|(pair>>16);
        __builtin_memcpy(buffers[index].pcm+i,&pair,4);
    }
    sote_audio_status.nonzero+=nonzero;
    buffers[index].length=size;buffers[index].position=0;count++;
    sote_audio_status.submissions++;SDL_UnlockAudioDevice(device);ctx->r2=0;
    xb_perf_end(XB_PERF_PCM_QUEUE,timer);
}
void osAiGetLength_recomp(uint8_t* rdram,recomp_context* ctx) {
    (void)rdram;if(!device){ctx->r2=0;return;}
    SDL_LockAudioDevice(device);
    ctx->r2=count?buffers[head].length-buffers[head].position:0;
    SDL_UnlockAudioDevice(device);
}
void osAiGetStatus_recomp(uint8_t* rdram,recomp_context* ctx) {
    (void)rdram;if(!device){ctx->r2=0;return;}
    SDL_LockAudioDevice(device);ctx->r2=(int32_t)(count==2?0x80000000:count?0x40000000:0);
    SDL_UnlockAudioDevice(device);
}
