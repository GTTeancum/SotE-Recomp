#include "runtime.h"
#include "recomp_hooks.h"
#include "console_budget.h"
#include "media_playback.h"
volatile struct {uint32_t event,caller,loads;} sote_story_status;
void sote_before_story_load(uint8_t* rdram,uint32_t event,uint32_t caller) {
    int previous=MEM_H(0,(int32_t)0x8013CE0E);
    if(previous==2 && event==3) {
        int mode=MEM_H(0,(int32_t)0x800DD744);
        if(mode<0)mode=MEM_H(0,(int32_t)0x800DD748);
        if(mode==2)xb_movie_play("L01INTRO.SAN");
    } else if(event==4 && previous!=4) {
        /* The caller starts the destination music at 80019458. Block here,
           before loading the scene or publishing its first audio command. */
        xb_movie_play("L02INTRO.SAN");
    } else if(event==6 && previous!=6)xb_movie_play("L03INTRO.SAN");
    xb_budget_story(event);
    (void)rdram;sote_story_status.event=event;sote_story_status.caller=caller;sote_story_status.loads++;
}
