#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include "../../src/audio.c"
static unsigned init_calls,open_calls,close_calls,worker_calls;
static int fail_init,expect_fatal; static jmp_buf fatal_env;
unsigned xb_rdram_committed_limit=XB_RDRAM_LIVE;
void xb_rdram_bounds_fault(uint32_t kind,uint64_t offset,uint32_t bytes){(void)kind;(void)offset;(void)bytes;abort();}
int xb_perf_enabled;
int xb_hardware_test;
volatile uint32_t sote_input_status[8];
volatile unsigned xb_movie_playing;
uint64_t xb_perf_clock(void){return 0;}
void xb_perf_finish(unsigned category,uint64_t start){(void)category;(void)start;}
void xb_perf_audio_thread(int worker){(void)worker;}
void xb_hardware_note(const char* name,unsigned value){(void)name;(void)value;}
int SDL_InitSubSystem(unsigned f){assert(f==SDL_INIT_AUDIO);init_calls++;return fail_init?-1:0;}
void SDL_CloseAudioDevice(unsigned d){assert(d);close_calls++;}
unsigned SDL_OpenAudioDevice(const char*n,int c,const SDL_AudioSpec*d,SDL_AudioSpec*o,int f){(void)n;(void)c;(void)f;assert(d->freq==48000 && d->samples==XB_DMA_FRAMES);*o=*d;return ++open_calls;}
SDL_Thread* SDL_CreateThread(int(*f)(void*),const char*n,void*a){static SDL_Thread t;(void)f;(void)n;(void)a;worker_calls++;return &t;}
void SDL_Delay(unsigned x){(void)x;}
void SDL_PauseAudioDevice(unsigned d,int p){assert(d);(void)p;}
void SDL_LockAudioDevice(unsigned d){assert(d);}
void SDL_UnlockAudioDevice(unsigned d){assert(d);}
void xb_audio_dma_service(void){}
void xb_post_event(unsigned e){(void)e;}
void xb_unsupported(uint32_t id){if(expect_fatal){assert(id==0xE3000001);longjmp(fatal_env,1);}
 fprintf(stderr,"unexpected fatal %x\n",id);abort();}
int main(void){
 recomp_context c={0};
 c.r4=1;osAiSetFrequency_recomp(NULL,&c);assert(c.r2==-1&&init_calls==0);
 fail_init=expect_fatal=1;c.r4=32000;
 if(!setjmp(fatal_env)){osAiSetFrequency_recomp(NULL,&c);assert(0);}
 assert(!audio_initialized&&open_calls==0&&worker_calls==0);
 fail_init=expect_fatal=0;
 for(unsigned i=0;i<1000;i++){
  c.r4=(i&1)?22050:32000;osAiSetFrequency_recomp(NULL,&c);assert(c.r2==c.r4);
  unsigned opened=open_calls;osAiSetFrequency_recomp(NULL,&c);assert(open_calls==opened);
 }
 assert(init_calls==2&&worker_calls==1&&open_calls==1000&&close_calls==999);
 xb_hardware_test=1;
 uint8_t samples[4096],output[2048],expected[2048];
 for(unsigned i=0;i<sizeof(samples);i+=4){
  samples[i]=0x34;samples[i+1]=0x12;samples[i+2]=0xcd;samples[i+3]=0xab;
 }
 for(unsigned i=0;i<sizeof(expected);i+=4){
  expected[i]=0xcd;expected[i+1]=0xab;expected[i+2]=0x34;expected[i+3]=0x12;
 }
 /* Device always runs at its real rate, including when AI changes rate. */
 c.r4=48000;osAiSetFrequency_recomp(NULL,&c);
 consume(NULL,output,sizeof(output));
 assert(!sote_audio_supply.gaps && sote_audio_supply.priming_frames==512);
 c.r4=0;c.r5=sizeof(samples);
 osAiSetNextBuffer_recomp(samples,&c);assert(c.r2==0);
 osAiSetNextBuffer_recomp(samples,&c);assert(c.r2==0);
 osAiGetStatus_recomp(NULL,&c);assert((uint32_t)c.r2==0x80000000u);
 for(int i=0;i<4;i++){
  consume(NULL,output,sizeof(output));
  assert(!memcmp(output,expected,sizeof(output)) && !sote_audio_supply.missing_frames);
  assert(sote_audio_status.completed==(unsigned)(i+1)/2);
 }
 consume(NULL,output,sizeof(output));assert(sote_audio_supply.missing_frames==512&&sote_audio_supply.gaps==1);
 for(int i=0;i<64;i++){
  int16_t pair[2];memcpy(pair,output+4*i,4);
  assert(pair[0]==-0x5433*(63-i)/64&&pair[1]==0x1234*(63-i)/64);
 }
 for(unsigned i=256;i<sizeof(output);i++)assert(output[i]==0);
 osAiSetNextBuffer_recomp(samples,&c);consume(NULL,output,sizeof(output));
 assert(!memcmp(output+256,expected+256,sizeof(output)-256));
 assert(sote_audio_edges[0][2]==0x5433&&sote_audio_edges[0][3]==0x5433);
 /* Split a ramp across two AI transfers and irregular device blocks.
    147 source frames produce exactly 320 output frames at 22050 Hz. */
 c.r4=22050;osAiSetFrequency_recomp(NULL,&c);
 for(int i=0;i<148;i++){
  int16_t pair[2]={-100-i*100,100+i*100};
  memcpy(samples+4*i,pair,4);
 }
 c.r4=0;c.r5=64*4;osAiSetNextBuffer_recomp(samples,&c);
 c.r4=64*4;c.r5=84*4;osAiSetNextBuffer_recomp(samples,&c);
 consume(NULL,output,4*137);
 consume(NULL,output+4*137,4*183);
 for(int i=0;i<320;i++){
  int16_t pair[2];memcpy(pair,output+4*i,4);
  assert(pair[0]==100+i*147*100/320 && pair[1]==-pair[0]);
 }
 osAiGetLength_recomp(NULL,&c);assert(c.r2==4);
 /* The translated manager pads the target by one callback, rounds down
    to a multiple of 16 and enforces the lower bound. Exercise that
    calculation against real consumption at the Xbox callback cadence. */
 assert(XB_SOUND_PERIOD_US==16274 && XB_SOUND_RETRY_US*2==XB_SOUND_PERIOD_US);
 unsigned target=xb_sound_target(1104);
 assert(target==368);
 c.r4=32000;osAiSetFrequency_recomp(NULL,&c);
 c.r4=22050;osAiSetFrequency_recomp(NULL,&c);
 memset(samples,0,sizeof(samples));
 unsigned deadline=0,missing=sote_audio_supply.missing_frames;
 for(unsigned block=0;block<1875;block++){
  unsigned now=(unsigned)((uint64_t)block*XB_DMA_FRAMES*1000000/48000);
  if(now>=deadline){
   osAiGetStatus_recomp(NULL,&c);
   if((uint32_t)c.r2==0x80000000u)deadline+=XB_SOUND_RETRY_US;
   else{
    osAiGetLength_recomp(NULL,&c);
    assert((unsigned)c.r2/4<=target+XB_SOUND_MARGIN);
    unsigned n=(target+XB_SOUND_MARGIN-(unsigned)c.r2/4)&~15u;
    if(n<target-16)n=target-16;
    assert(n*4<=sizeof(samples));
    c.r4=0;c.r5=n*4;osAiSetNextBuffer_recomp(samples,&c);
    assert(c.r2==0);
    deadline+=XB_SOUND_PERIOD_US;
   }
  }
  consume(NULL,output,XB_DMA_FRAMES*4);
 }
 assert(sote_audio_supply.missing_frames==missing);
 puts("Audio lifecycle, immediate onset, AI completion order, gap fades and continuous 22050 Hz conversion PASS");
}
