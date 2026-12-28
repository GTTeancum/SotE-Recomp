#include "modern_controls.hpp"
#include "first_person_blaster.hpp"
#include "controls_menu.hpp"
#include "recomp.h"
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

extern "C" uint32_t sote_is_bike_stage_active() { return 0; }
extern "C" void sote_modern_projectile(uint8_t*,void*);
extern "C" void sote_modern_camera_resolve(uint8_t*,void*);
namespace {
struct Vec { float x,y,z; };
template<class T> void put(uint8_t* r,uint32_t a,T v) { std::memcpy(r+((a&0x7fffff)^(sizeof(T)==2?2:0)),&v,sizeof(v)); }
template<class T> T get(uint8_t* r,uint32_t a) { T v;std::memcpy(&v,r+((a&0x7fffff)^(sizeof(T)==2?2:0)),sizeof(v));return v; }
int failures=0, calls=0;
float wall=100;
bool ceiling_test=false;
bool camera_query_test=false, chase_test=false;
float extra_object_distance=-1;
float camera_world_distance=-1;
bool blocked_target=false;
constexpr uint32_t player=0x80200000, collision=0x80201000, camera=0x80202000,
    bolt=0x80203000, pos=bolt+0x50, vel=bolt+0xa0, target=0x80204000, pool=0x80205000, stack=0x80300000;
void check(bool ok,const char* name) { if(!ok){std::cerr<<"FAIL: "<<name<<'\n';++failures;} }
float norm(Vec a) {return std::sqrt(a.x*a.x+a.y*a.y+a.z*a.z);}
}
// Native-trace double: a plane perpendicular to the camera ray. The hook still
// uses the real guest ABI, copied context, source pool, gating and INI parser.
extern "C" void func_800654A0(uint8_t* ram,recomp_context* c) {
    ++calls;
    check(uint32_t(c->r6)==collision,"trace excludes shooter");
    auto to=get<Vec>(ram,uint32_t(c->r4)),from=get<Vec>(ram,uint32_t(c->r5));
    const Vec delta{to.x-from.x,to.y-from.y,to.z-from.z};
    float fraction=delta.y>0 ? (wall-from.y)/delta.y : -1;
    if(blocked_target && to.x>0.1f) fraction=0.5f;
    if(ceiling_test) fraction=delta.z>0 ? (8.0f-from.z)/delta.z : -1;
    c->f0.fl=(fraction>=0 && fraction<=1) ? norm(delta)*fraction : -1;
    const uint32_t extra_objects=get<uint32_t>(ram,uint32_t(c->r29)+0x18);
    check(chase_test || extra_objects==uint32_t(!(ceiling_test||camera_query_test)),
        "camera uses the native camera query, projectiles retain the extra-object pass");
    if(chase_test && extra_objects && from.y < -2)c->f0.fl=5;
    if(extra_objects && extra_object_distance>=0)c->f0.fl=extra_object_distance;
    if(camera_query_test && camera_world_distance>=0)c->f0.fl=camera_world_distance;
    put<uint32_t>(ram,uint32_t(c->r7),chase_test && extra_objects && from.y < -2 ? player : 0);
    // Destroy scratch registers to verify no changes leak into the spawn.
    c->r4=0; c->r16=0; c->f12.fl=999;
    check(c->f_odd == (c->mips3_float_mode ? &c->f1.u32l : &c->f0.u32h),
        "native trace owns its odd floating-point register view");
    if(c->f_odd) c->f_odd[(5-1)*2]=0xDEADBEEF;
}
int main(int argc,char** argv) {
    const auto root=std::filesystem::absolute(argc>1?argv[1]:"aim-test-settings");
    auto configure=[&](float strength,bool convergence=true) {
        std::filesystem::create_directories(root);
        {std::ofstream f(root/"CONTROLS_MODERN.INI"); f<<"on_foot_convergence = "<<convergence
            <<"\non_foot_magnetism_strength = "<<strength<<"\non_foot_magnetism_cone_degrees = 2\n";}
        sote::controls_menu::initialize(root);
        using namespace sote::controls_menu;
        if(current_scheme(SchemeSlot::OnFoot)!=ControlScheme::Modern)cycle_scheme(SchemeSlot::OnFoot,1);
    };
    configure(0);
    std::vector<uint8_t> memory(8*1024*1024); auto* ram=memory.data();
    put(ram,player+0xB4,100.0f);
    put(ram,player+0x70,collision);put(ram,0x800D08A4,camera);put<int16_t>(ram,0x8018DDE8,5);
    put(ram,camera+0x44,Vec{1.2f,-8,1.2f});put(ram,camera+0x24,Vec{0,1,0});
    put(ram,pos,Vec{0,0,0});put(ram,stack+0x68,player);
    sote::modern_controls::publish({{},{},true});sote_modern_begin(ram,player);
    recomp_context c{}; c.r29=(int32_t)stack;c.r17=(int32_t)0x80112e60;put(ram,0x80112e60,bolt);
    c.f_odd=&c.f0.u32h;
    const auto original_context=c;
    for(float distance:{2.0f,100.0f,1400.0f}) {
        wall=distance;put(ram,vel,Vec{0,20,0});calls=0;
        sote_modern_projectile(ram,&c);
        const auto v=get<Vec>(ram,vel);
        check(std::abs(v.x*(distance/v.y)-1.2f)<0.001f && std::abs(v.z*(distance/v.y)-1.2f)<0.001f,"near/far convergence hits camera point");
        check(std::abs(norm(v)-20)<0.0001f,"projectile speed preserved");
        check(calls==2,"camera and muzzle collision traces");
        check(std::memcmp(&c,&original_context,sizeof(c))==0,"spawn registers preserved");
        check(get<Vec>(ram,pos).x==0,"muzzle never teleports to camera");
    }
    put<int16_t>(ram,0x8013CE0E,8);put<int16_t>(ram,0x8018DDE8,0);
    sote_modern_train_begin(ram,player);
    wall=100;put(ram,vel,Vec{0,20,0});calls=0;sote_modern_projectile(ram,&c);
    check(calls==2 && std::abs(get<Vec>(ram,vel).x/get<Vec>(ram,vel).y-1.2f/100)<0.00001f,
        "train native camera converges at reticle");
    put<int16_t>(ram,0x8013CE0E,4);sote_modern_begin(ram,player);
    calls=0;sote_modern_projectile(ram,&c);
    check(calls==2,"native camera reset keeps Modern convergence enabled");
    for (int slot=0; slot<=5; ++slot) {
        put<int16_t>(ram,0x8018DDE8,slot);
        put(ram,camera+0x24,Vec{0.2f,1.0f,0.3f});
        wall=100; put(ram,vel,Vec{0,20,0}); calls=0;
        sote_modern_projectile(ram,&c);
        const auto v=get<Vec>(ram,vel);
        check(calls==2 && std::abs(v.x*100/v.y-22.8f)<0.001f &&
            std::abs(v.z*100/v.y-33.6f)<0.001f,
            "each live camera converges on its tilted center ray on uneven terrain");
    }
    put(ram,camera+0x24,Vec{0,1,0});
    put<int16_t>(ram,0x8018DDE8,5);
    // FR=1 uses a different backing field for odd registers. Exercise it too.
    c.mips3_float_mode=true; c.f_odd=&c.f1.u32l;
    const auto wide_context=c;
    wall=100;put(ram,vel,Vec{0,20,0});sote_modern_projectile(ram,&c);
    check(std::memcmp(&c,&wide_context,sizeof(c))==0,"FR=1 spawn registers preserved");
    c.mips3_float_mode=false; c.f_odd=&c.f0.u32h;
    // Present the same self-hit to both views. Only the third-person
    // camera may retrace beyond Dash, even with the viewmodel hidden.
    chase_test=true;
    wall=12;
    for (int event : {4,8}) {
        put<int16_t>(ram,0x8013CE0E,event);
        put<int16_t>(ram,0x8018DDE8,event==8 ? 5 : 0);
        put<int32_t>(ram,0x800D08A8,4);
        put(ram,vel,Vec{0,20,0});calls=0;
        sote_modern_projectile(ram,&c);
        check(calls==1 && get<Vec>(ram,vel).x==0,
            "first person never retries a chase-camera self-hit");
    }
    put<int16_t>(ram,0x8013CE0E,4);
    put<int16_t>(ram,0x8018DDE8,1);
    put<int32_t>(ram,0x800D08A8,7);
    calls=0;
    wall=12;put(ram,vel,Vec{0,20,0});sote_modern_projectile(ram,&c);
    auto chase=get<Vec>(ram,vel);
    check(calls==4 && std::abs(chase.x*12/chase.y-1.2f)<.001f, "chase view ignores self before muzzle plane");
    wall=-4;put(ram,vel,Vec{0,20,0});sote_modern_projectile(ram,&c);
    chase_test=false;
    check(get<Vec>(ram,vel).x==0,"surface behind muzzle cannot reverse shot");
    // An actual projected muzzle must affect only the first-person shot.
    // Leave the projection live through the switch, before the next render.
    auto& pose=sote::first_person_blaster::animation;
    pose.update(player,1.0/60);
    sote::first_person_blaster::MuzzleView view{};
    view.valid=true;view.player=player;
    view.unproject[2]={.25f,1,0,0};
    view.unproject[3]={.25f,-1,0,1};
    pose.set_view(view);
    put(ram,camera+0x44,Vec{0,-2,0});
    wall=12;
    for (bool first : {true,false,true}) {
        put<int16_t>(ram,0x8018DDE8,first ? 0 : 1);
        put<int32_t>(ram,0x800D08A8,first ? 4 : 7);
        put(ram,pos,Vec{0,0,0});put(ram,vel,Vec{0,20,0});calls=0;
        sote_modern_projectile(ram,&c);
        const Vec start=get<Vec>(ram,pos), shot=get<Vec>(ram,vel);
        check(first ? (calls==3 && start.x>.4f && shot.x<0) :
                      (calls==2 && start.x==0 && shot.x==0),
            "switching cameras isolates both launch origin and angle");
        check(std::abs(start.x+(wall-start.y)*shot.x/shot.y)<.0001f,
            "each view independently hits its own center");
    }
    pose.update(0,0);
    put<int16_t>(ram,0x8018DDE8,5);put<int32_t>(ram,0x800D08A8,6);
    put(ram,camera+0x44,Vec{1.2f,-8,1.2f});put(ram,pos,Vec{0,0,0});
    wall=2000;put(ram,vel,Vec{0,20,0});sote_modern_projectile(ram,&c);
    check(std::abs(get<Vec>(ram,vel).x/get<Vec>(ram,vel).y-1.2f/1492)<0.00001f,"sky uses finite convergence range");
    // Native eligible target in a small cone, at 50 units.
    put<int32_t>(ram,0x80112840,1);put<int32_t>(ram,0x80112844,0xa0);put(ram,0x80112848,pool);
    put<uint32_t>(ram,pool+0x84,1);put<uint16_t>(ram,pool+0x68,2);put(ram,pool+0x98,target);
    put<uint32_t>(ram,target,0x48756d6e);put<uint16_t>(ram,target+6,2);put<float>(ram,target+0x60,100);
    put(ram,target+0x50,Vec{2,50,1.2f});
    configure(1);put(ram,vel,Vec{0,20,0});sote_modern_projectile(ram,&c);
    auto v=get<Vec>(ram,vel);check(std::abs(v.x/v.y-2.0f/50)<0.00001f,"full magnetism reaches visible candidate");
    configure(.5f);put(ram,vel,Vec{0,20,0});sote_modern_projectile(ram,&c);
    v=get<Vec>(ram,vel);check(v.x/v.y>1.2f/1492 && v.x/v.y<2.0f/50,"partial strength bounded between base and target");
    blocked_target=true;put(ram,vel,Vec{0,20,0});sote_modern_projectile(ram,&c);
    v=get<Vec>(ram,vel);check(v.x/v.y<0.003f,"occluded target cannot attract shot");blocked_target=false;
    put(ram,target+0x50,Vec{20,50,1.2f});put(ram,vel,Vec{0,20,0});sote_modern_projectile(ram,&c);
    check(get<Vec>(ram,vel).x/get<Vec>(ram,vel).y<0.003f,"outside-cone target ignored");
    configure(0);put(ram,vel,Vec{0,20,0});calls=0;
    put(ram,stack+0x68,player+0x1000);sote_modern_projectile(ram,&c);
    check(calls==0,"enemy projectiles untouched");put(ram,stack+0x68,player);
    sote::modern_controls::publish({{},{},false});sote_modern_begin(ram,player);sote_modern_projectile(ram,&c);
    check(calls==0,"disconnected controller disables assistance");
    sote::modern_controls::publish({{},{},true});sote_modern_begin(ram,player);
    configure(0,false);put(ram,vel,Vec{0,20,0});calls=0;sote_modern_projectile(ram,&c);
    check(calls==0 && get<Vec>(ram,vel).x==0,"INI disables convergence without traces");
    ceiling_test=true;
    c.r16=player; put(ram,player+0x138,Vec{0,0,5.5f});
    for (float height : {6.7f,7.0f,7.4f,7.67f,9.0f}) {
        put(ram,stack+0x8c,Vec{0,-6,height});
        const auto before=c;
        sote_modern_camera_resolve(ram,&c);
        const Vec eye=get<Vec>(ram,stack+0x8c);
        check(eye.z<=7.001f,"grazing ceiling keeps one-unit eye clearance");
        check(eye.z>=5.5f && eye.y>=-6 && eye.y<=0,"camera retracts along existing arm");
        check(c.r16==before.r16 && c.r29==before.r29,"camera trace preserves caller registers");
        if(height==6.7f)check(eye.y==-6,"clear corridor keeps camera distance");
    }
    ceiling_test=false;
    camera_query_test=true;
    const double camera_dt=1.0/60.0;
    uint64_t camera_dt_bits;std::memcpy(&camera_dt_bits,&camera_dt,sizeof(camera_dt));
    put<uint32_t>(ram,0x8018E998,uint32_t(camera_dt_bits>>32));
    put<uint32_t>(ram,0x8018E99C,uint32_t(camera_dt_bits));
    // Start a fresh camera after the preceding ceiling collision fixture.
    sote::modern_controls::publish({{},{},false});sote_modern_begin(ram,player);
    sote_modern_camera_resolve(ram,&c);
    sote::modern_controls::publish({{},{},true});sote_modern_begin(ram,player);
    auto camera_step=[&](float hit) {
        extra_object_distance=hit;
        put(ram,stack+0x8c,Vec{0,-8,5.5f});
        sote_modern_camera_resolve(ram,&c);
        return -get<Vec>(ram,stack+0x8c).y;
    };
    for(int i=0;i<30;++i) {
        check(camera_step(.3f)==8,"extra-object hit cannot collapse the camera arm");
        check(camera_step(-1)==8,"extra-object change cannot cause camera flicker");
    }
    for(int i=0;i<30;++i) {
        camera_world_distance=.3f;
        check(camera_step(-1)<=.251f,"world obstruction retracts immediately");
        camera_world_distance=-1;
        check(camera_step(-1)<=.451f,"one clear frame cannot jump to full camera distance");
    }
    float previous=camera_step(-1);
    for(int i=0;i<60;++i) {
        const float current=camera_step(-1);
        check(current>=previous && current-previous<=.201f,"clear camera returns smoothly");
        previous=current;
    }
    check(std::abs(previous-8)<.001f,"clear camera regains full distance");
    camera_world_distance=.3f;camera_step(-1);camera_world_distance=-1;
    put(ram,player+0x138,Vec{20,0,5.5f});put(ram,stack+0x8c,Vec{20,-8,5.5f});
    sote_modern_camera_resolve(ram,&c);
    check(get<Vec>(ram,stack+0x8c).y==-8,"teleport discards old camera obstruction");
    camera_query_test=false;extra_object_distance=-1;
    configure(1); sote::controls_menu::cycle_scheme(sote::controls_menu::SchemeSlot::OnFoot,1);
    c.r16 = 0; // Projectile-pool offset, after the camera fixture used r16 for Dash.
    sote_modern_begin(ram,player);calls=0;sote_modern_projectile(ram,&c);
    check(calls==0 && get<Vec>(ram,vel).x==0,"Classic is untouched");
    calls=0; put(ram,stack+0x8c,Vec{0,-6,7.67f});
    sote_modern_camera_resolve(ram,&c);
    check(calls==0 && get<Vec>(ram,stack+0x8c).z==7.67f,"Classic camera is unchanged");
    // Extreme points of the retail glove. A positive lower-plane distance
    // puts a vertex below the image at the viewmodel's 60-degree vertical FOV.
    for (float recoil : {0.0f, 0.5f, 1.0f}) {
        auto wrist = sote::first_person_blaster::wrist_in_view({true, 0, 1, recoil});
        for (Vec point : {Vec{-23, -7, 1}, Vec{-15, -12, 1}}) {
            auto component = [&](int axis) {
                return point.x * wrist[0][axis] + point.y * wrist[1][axis] +
                       point.z * wrist[2][axis] + wrist[3][axis];
            };
            check(-component(1) + 0.5773503f * component(2) > 0,
                  "the glove stays below frame at peak bob throughout recoil");
        }
    }
    auto& blaster = sote::first_person_blaster::animation;
    blaster.update(player, 1.0/60);
    put(ram, stack+0x68, target);
    sote_modern_projectile(ram, &c);
    put(ram, stack+0x68, player);
    check(!blaster.current().flash, "enemy fire cannot animate Dash's blaster");
    put(ram,0x800D08A8,int32_t(9));
    put(ram,0x8018DDE8,int16_t(4));
    sote_modern_projectile(ram, &c);
    check(!blaster.current().flash, "a stale first-person pose cannot fire after a camera switch");
    put(ram,0x800D08A8,int32_t(4));
    put(ram,0x8018DDE8,int16_t(0));
    sote_modern_projectile(ram, &c);
    check(blaster.current().flash && blaster.current().recoil == 1, "the player's native shot animates in Classic");
    for (int i=0; i<30; ++i) blaster.update(player, 1.0/60);
    check(!blaster.current().flash && blaster.current().recoil < .001f, "shot recoil expires");
    blaster.update(0, 0);
    blaster.fire(player);
    check(!blaster.current().visible && !blaster.current().flash, "unequipping clears the view and ignores shots");
    std::cout<<"modern aim failures="<<failures<<'\n';return failures?1:0;
}
