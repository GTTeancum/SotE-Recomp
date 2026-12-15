#include <assert.h>
#include <stdio.h>
#include "../src/media_mix.c"
xb_pcm_voice xb_music_voices[2];
unsigned xb_audio_witness;

int main(void) {
    int16_t pcm[8][2], input[12], out[32]={0};
    xb_pcm_voice *v=&xb_music_voices[0];
    *v=(xb_pcm_voice){.pcm=pcm,.capacity=8,.rate=48000,.gain=32768,.active=1,
                       .write=UINT32_MAX-2,.read=UINT32_MAX-2};
    for (unsigned i=0;i<12;i++) input[i]=i*100-600;
    assert(xb_pcm_space(v)==8);
    xb_pcm_write(v,input,6);
    assert(xb_pcm_space(v)==2);
    xb_media_mix(out,6);
    assert(!memcmp(input,out,sizeof(input)) && xb_pcm_space(v)==8);
    xb_media_mix(out,5);
    assert(sote_mix_status[3]==0);
    xb_pcm_write(v,input,6);
    memset(out,0,sizeof(out));
    out[0]=-32768;
    out[11]=32767;
    xb_media_mix(out,6);
    assert(sote_mix_status[3]==5 && out[0]==-32768 && out[11]==32767);
    /* A movie replaces the mix but leaves the music cursor intact. */
    xb_pcm_write(v,input,6);
    v->gain=16384;
    unsigned paused=v->read;
    xb_movie_playing=1;
    xb_movie_voice.rate=24000;
    xb_movie_voice.gain=32768;
    xb_movie_voice.active=1;
    xb_pcm_write(&xb_movie_voice,input,6);
    xb_media_mix(out,16);
    assert(out[0]==-600 && out[1]==-500 && out[2]==-500 && out[3]==-400);
    assert(out[22]==400 && out[23]==500 && out[24]==0 && out[31]==0);
    xb_movie_voice.eof=1;
    xb_media_mix(out,16);
    assert(sote_mix_status[5]==0);
    assert(paused==v->read);
    xb_movie_playing=0;
    memset(out,0,sizeof(out));
    xb_media_mix(out,6);
    for(unsigned i=0;i<12;i++)assert(out[i]==input[i]/2);
    puts("PCM ring rollover, gain, clipping, interpolation, starvation and SAN tail PASS");
}
