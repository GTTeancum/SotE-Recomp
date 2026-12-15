#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
static int guest_event;
#define MEM_H(offset,address) ((uint32_t)(address)==0x8013ce0eu ? guest_event : 2)
static unsigned movies,loads;
static const char *expected;
static void xb_budget_story(unsigned event) {
    (void)event;
    assert(!expected);
    loads++;
}
#include "../src/story.c"
int xb_movie_play(const char *file) {
    assert(expected && !strcmp(file,expected));
    expected=NULL;
    movies++;
    return 1;
}
static void enter(int from,int to,const char *intro) {
    guest_event=from;
    expected=intro;
    sote_before_story_load(NULL,to,0);
    assert(sote_story_status.loads==loads);
}
int main(void) {
    enter(2,3,"L01INTRO.SAN");
    enter(3,4,"L02INTRO.SAN");
    enter(4,4,NULL);
    enter(4,5,NULL);
    enter(5,6,"L03INTRO.SAN");
    enter(2,4,"L02INTRO.SAN");
    assert(movies==4 && loads==6);
    puts("Echo Base intro precedes scene load and stays off on same-stage reload PASS");
}
