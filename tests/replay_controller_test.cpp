#include "ride_replay.hpp"
#include <cassert>
#include <cstdio>
using namespace rideclip;
struct Pose{float x=0,y=0,z=1,pitch=0,yaw=0,fov=60;};
void tick(unsigned buttons){
 SvPad input{};input.connected=1;input.buttons=buttons;
 bool capture=take_pad(input,true);
 if(capture)assert(input.buttons==0);
 advance_controls(.016f,true,false);
}
int main(){
 SvOutput o{};
 for(int i=0;i<960;i++){o.tick=i;record(o,0,1.f/60);}
 tick(share);assert(playing && index==first());
 tick(share);assert(playing);tick(0);
 tick(cross);assert(paused);tick(0);
 int frame=index;
 tick(r1);assert(index==(frame+1)%capacity);tick(r1);assert(index==(frame+1)%capacity);
 tick(0);tick(l1);assert(index==frame);
 tick(0);tick(triangle);assert(rate==.5f);
 tick(0);tick(8);assert(paused && index==frame);
 auto scrub=[](int v){
    SvPad pad{};pad.connected=1;
    if(v>0)pad.right_trigger=v;else pad.left_trigger=-v;
    take_pad(pad,true);advance_controls(.04f,true,false);
 };
 float t=cursor;scrub(100);float fine=cursor-t;assert(fine>0);
 t=cursor;scrub(255);assert(cursor-t>fine*4 && paused);
 scrub(-255);assert(std::abs(cursor-t)<.001f);
 tick(0);tick(square);assert(freecam);
 Pose p;move_camera(p,.016f);assert(p.z==1);
 SvPad input{};input.connected=1;input.left_y=32767;input.left_x=32767;
 input.right_y=32767;input.right_x=32767;input.right_trigger=255;input.buttons=9;
 assert(take_pad(input,true));assert(!input.left_x && !input.right_trigger && !input.buttons);
 move_camera(p,.04f);assert(p.x>0 && p.y>0 && p.z>1 && p.pitch>0 && p.yaw<0 && p.fov<60);
 float z0=p.z, f0=p.fov;
 tick(2);move_camera(p,.04f);assert(p.z<z0 && p.fov==f0);
 z0=p.z;tick(4);move_camera(p,.04f);assert(p.z==z0 && p.fov>f0);
 tick(9);move_camera(p,.04f);
 assert(stick(3000)==0 && stick(-32768)==-1 && trigger(10)==0);
 tick(0);tick(r3);p=Pose{};move_camera(p,.016f);assert(film.editing && p.x>0 && p.fov<60);
 tick(0);tick(l3);assert(!show);
 tick(0);tick(circle);assert(playing && !film.editing && show && paused);
 tick(0);tick(circle);assert(!playing);
 input={};input.connected=1;input.right_trigger=200;
 assert(take_pad(input,true));assert(!input.right_trigger);
 assert(!take_pad(input,true));
 tick(share);assert(playing);tick(0);tick(share);assert(!playing);
 tick(share);assert(!playing);tick(0);
 input.buttons=share;assert(!take_pad(input,false));assert(!playing);
 puts("Controller entry, held buttons, play, speed, frame steps, scrub, camera, zoom, HUD and release passed");
}
