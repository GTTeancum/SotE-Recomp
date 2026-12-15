#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <stdio.h>
#include <string.h>
#include "runtime.h"
#include "recomp_hooks.h"
#include "media_playback.h"

static struct {
    unsigned hash;
    char file[16];
    unsigned first,last,rotate,seen;
} lines[]={
#include "voice_table.inc"
};
static unsigned frame,event,pilot,next_harpoon,current_hash,current_slot=~0u;
static SDL_sem *wake;
static unsigned generation;
static char requested[16];
volatile unsigned sote_speech_status[6]; /* requests, starts, failures, hash, rate, samples */

static unsigned le16(const unsigned char *p){return p[0]|p[1]<<8;}
static unsigned le32(const unsigned char *p){return le16(p)|le16(p+2)<<16;}

/* PC Sdata contains mono PCM, with optional extra fmt and fact chunks. */
static int wave_header(FILE *f,unsigned *rate,unsigned *width,unsigned *left){
    unsigned char h[16];
    if(fread(h,1,12,f)!=12 || memcmp(h,"RIFF",4) || memcmp(h+8,"WAVE",4))return 0;
    for(unsigned i=0;i<32 && fread(h,1,8,f)==8;i++){
        unsigned n=le32(h+4);
        if(n>0x1000000)return 0;
        if(!memcmp(h,"data",4)){
            *left=n;
            return *width && n && n%*width==0;
        }
        if(!memcmp(h,"fmt ",4)){
            if(n<16 || fread(h,1,16,f)!=16 || le16(h)!=1 || le16(h+2)!=1)return 0;
            *rate=le32(h+4);
            unsigned bits=le16(h+14);
            if((*rate!=11025 && *rate!=22050) || (bits!=8 && bits!=16))return 0;
            *width=bits/8;
            n-=16;
        }
        if(n && fseek(f,n+(n&1),SEEK_CUR))return 0;
    }
    return 0;
}

static int stream_wave(FILE *f,unsigned ticket){
    static unsigned char raw[4096];
    static int16_t pcm[2048][2];
    unsigned rate=0,width=0,left=0,started=0;
    if(!wave_header(f,&rate,&width,&left))return 0;
    xb_pcm_voice *v=&xb_speech_voice;
    while(left && ticket==__atomic_load_n(&generation,__ATOMIC_ACQUIRE)){
        unsigned n=left/width;
        if(n>2048)n=2048;
        if(started && xb_pcm_space(v)<n){SDL_Delay(8);continue;}
        if(fread(raw,width,n,f)!=n)return 0;
        for(unsigned i=0;i<n;i++)
            pcm[i][0]=pcm[i][1]=width==1 ? ((int)raw[i]-128)*256 : (int16_t)le16(raw+2*i);
        left-=n*width;
        xb_media_lock();
        if(ticket!=generation){xb_media_unlock();return 1;}
        if(!started){
            v->read=v->write=v->phase=v->pending_gap=0;
            v->gain=32768;
            v->rate=rate;
            sote_speech_status[1]++;
            sote_speech_status[4]=rate;
            started=1;
        }
        xb_pcm_write(v,&pcm[0][0],n);
        v->eof=!left;
        v->active=1;
        sote_speech_status[5]+=n;
        xb_media_unlock();
    }
    return 1;
}

static int speech_worker(void *unused){
    (void)unused;
    unsigned last=0;
    for(;;){
        SDL_SemWait(wake);
        char path[48];
        xb_media_lock();
        unsigned ticket=generation;
        int play=ticket!=last && requested[0];
        last=ticket;
        snprintf(path,sizeof(path),"D:\\Sdata\\%s",requested);
        xb_media_unlock();
        if(!play)continue;
        FILE *f=fopen(path,"rb");
        if(!f || !stream_wave(f,ticket))sote_speech_status[2]++;
        if(f)fclose(f);
    }
    return 0;
}

static void request(const char *file,unsigned slot,unsigned hash){
    if(!wake){
        if(!file)return;
        wake=SDL_CreateSemaphore(0);
        if(!wake || !SDL_CreateThread(speech_worker,"PC speech",NULL)){
            if(wake)SDL_DestroySemaphore(wake);
            wake=NULL;
            sote_speech_status[2]++;
            return;
        }
    }
    current_slot=slot;
    current_hash=hash;
    xb_media_lock();
    xb_speech_voice.active=0;
    strcpy(requested,file?file:"");
    __atomic_add_fetch(&generation,1,__ATOMIC_RELEASE);
    xb_media_unlock();
    if(file){
        sote_speech_status[0]++;
        sote_speech_status[3]=hash;
        SDL_SemPost(wake);
    }
}

void xb_speech_tick(uint8_t *ram){
    uint8_t *rdram=ram;
    unsigned now=MEM_HU(0,(int32_t)0x8013CE0E);
    ++frame;
    if(now==event)return;
    event=now;
    pilot=next_harpoon=0;
    request(NULL,~0u,0);
    for(unsigned i=0;i<sizeof(lines)/sizeof(*lines);i++)lines[i].seen=0;
}

void xb_speech_hide(unsigned slot){
    if(slot!=current_slot)return;
    for(unsigned i=0;i<sizeof(lines)/sizeof(*lines);i++)
        if(lines[i].hash==current_hash)lines[i].seen=0;
    request(NULL,~0u,0);
}

void xb_speech_draw(uint8_t *rdram,uint32_t ptr,unsigned slot){
    unsigned hash=2166136261u,space=0,control=0;
    if(ptr<0x80000000u || ptr>=0x80800000u)return;
    for(unsigned i=0;i<512 && ptr+i<0x80800000u;i++){
        unsigned c=rdram[((ptr+i)&0x7fffff)^3];
        if(!c)break;
        if(c=='~'){control=1;continue;}
        if(c>='A' && c<='Z')c+=32;
        if(control){
            control=0;
            if(c!='n' && c!='r' && c!='t')continue;
            c=' ';
        }
        if(c==' ' || (c>=9 && c<=13)){space=hash!=2166136261u;continue;}
        if(c<32 || c>=127)continue;
        if(space)hash=(hash^32)*16777619u;
        space=0;
        hash=(hash^c)*16777619u;
    }
    if(slot==current_slot && hash!=current_hash)xb_speech_hide(slot);
    if(hash==0x13161b09u && event!=24 && event!=25)return;
    for(unsigned i=0;i<sizeof(lines)/sizeof(*lines);i++){
        if(lines[i].hash!=hash || event<lines[i].first || event>lines[i].last)continue;
        unsigned previous=lines[i].seen;
        lines[i].seen=frame;
        if(previous && frame-previous<=60)return;
        char name[16];
        strcpy(name,lines[i].file);
        if(lines[i].rotate){name[2]='1'+pilot;pilot=(pilot+1)%3;}
        request(name,slot,hash);
        return;
    }
}

void sote_pc_voice_harpoon(uint8_t *rdram,uint32_t source){
    if((event!=2 && event!=3) || frame<next_harpoon)return;
    const char *file=NULL;
    if(source==0x80086FCCu && !MEM_W(0,(int32_t)0x800E1A84))file="ILU32.WAV";
    if(source==0x800870C8u)file="ILU29.WAV";
    if(source==0x800866CCu)file="ILU33.WAV";
    if(!file)return;
    next_harpoon=frame+180;
    request(file,~0u,source);
}
