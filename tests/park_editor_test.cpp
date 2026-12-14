#include "editor_mouse.hpp"
#include "ramps_store.hpp"
#include <cassert>
#include <cstdio>
int main(){
 editor_mouse::Tools t;
 for(unsigned bit:{0x4000u,0x8000u}){
    assert(!t.update(128|bit,0,0,true));
    assert(t.snap==(bit==0x4000) && t.marker==(bit==0x8000));
    assert(!t.update(128|bit,0,0,true) && !t.snap && !t.marker);
    assert(!t.update(bit,0,0,true) && !t.tap);
    t.update(0,0,0,true);
    assert(t.update(bit,0,0,true)==bit);
    t.update(0,0,0,true);
 }
 assert(t.update(128,0,0,true)==0 && t.down);
 t.update(0,0,0,true);assert(t.tap);
 assert(!t.update(128|1|256,0,0,true) && t.scale==1);
 assert(!t.update(1,0,0,true) && !t.tap && !t.scale);
 t.update(0,0,0,true);
 assert(!t.update(128|2,0,0,true) && t.scale==-1);
 assert(!t.update(128|64,0,0,true) && t.fit);
 assert(!t.update(128|4096,0,0,true) && t.reset);
 assert(!t.update(128|8,0,0,true) && t.depth==1);
 t.update(128,255,0,true);assert(t.zoom==1 && t.waitTriggers);
 t.update(0,255,0,true);assert(!t.tap && t.waitTriggers && !t.zoom);
 t.update(0,0,0,true);assert(!t.waitTriggers);
 t.update(128,0,255,true);assert(t.zoom==-1);
 float d=8;
 for(int i=0;i<120;i++)d=editor_mouse::dolly(d,1.6f/60);
 assert(d>190);
 for(int i=0;i<120;i++)d=editor_mouse::dolly(d,-1.6f/60);
 assert(fabs(d-8)<.001f);
 float lo[]={-1.5f,-2.665f,-.105f},hi[]={1.502f,11.011f,7.499f};
 for(float scale:{1.f,7.9f,20.f,100.f}){
 float radius=ride_surface::reach(lo,hi,scale);
 int draw=ride_surface::draw_distance(radius);
 assert(draw>radius*4);
 printf("Mega %.1fx radius %.1f, requested LOD %d\n",scale,radius,draw);
 }
}
