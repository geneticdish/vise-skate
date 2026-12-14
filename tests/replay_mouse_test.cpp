#include <windows.h>
#include <cassert>
#include <cstdio>
bool keys[256]{};
POINT pt{};
#define GetAsyncKeyState(k) (keys[k]?0x8000:0)
#define GetCursorPos(p) (*(p)=::pt,1)
#define GetWindowRect(h,r) 0
#include "ride_replay.hpp"
using namespace rideclip;
struct Pose{float x=0,y=0,z=1,pitch=0,yaw=0,fov=60;} pose;
void tick(int k=0,int u=0,int v=0){
 pt={u,v};keys[k]=true;
 SvPad a{};a.connected=1;
 take_pad(a,true);advance_controls(.016f,true,false);
 move_camera(pose,.016f);
 keys[k]=false;
}
int main(){
 SvOutput o{};
 for(int i=0;i<601;i++) record(o,1,1.f/60);
 tick(VK_F6);assert(playing && keyboardUI);
 tick();tick(VK_SPACE);assert(paused);
 editor_mouse::timeline.store({100,500,900,12});
 tick(VK_LBUTTON,300,900);assert(fabs(cursor-(buffer[first()].time+buffer[last()].time)/2)<.001);
 tick(VK_LBUTTON,501,900);assert(cursor==buffer[last()].time);
 tick();tick(VK_LBUTTON,300,200);tick(VK_LBUTTON,250,200);
 assert(cursor<buffer[last()].time-.6f);
 tick();tick(VK_RBUTTON,300,200);tick(VK_RBUTTON,320,210);
 assert(freecam && pose.yaw<0 && pose.pitch<0);
 tick(VK_MBUTTON,300,200);tick(VK_MBUTTON,300,170);assert(pose.fov<60);
 tick();tick('W');assert(pose.y>0);
 struct Event {unsigned type,reserved; unsigned long long time; unsigned window,id,state;float x,y,dx,dy;};
 Event ev{0x400,0,0,1,1,0,0,0,8,-4};
 editor_mouse::listening=true;
 tick(VK_RBUTTON,500,500);
 editor_mouse::on_event(nullptr,&ev);editor_mouse::on_event(nullptr,&ev);
 editor_mouse::drain();
 assert(editor_mouse::axis(editor_mouse::frame.x,0)==16);
 float y0=pose.yaw,p0=pose.pitch;
 tick(VK_RBUTTON,500,500);
 assert(pose.yaw<y0 && pose.pitch>p0);
 editor_mouse::drain();
 y0=pose.yaw;tick(VK_RBUTTON,500,500);assert(pose.yaw==y0);
 Event wheel{};wheel.type=0x403;wheel.x=1;
 editor_mouse::on_event(nullptr,&wheel);editor_mouse::drain();
 float f0=pose.fov;tick(0,500,500);assert(pose.fov<f0);
 editor_mouse::stop();editor_mouse::on_event(nullptr,&ev);editor_mouse::drain();
 assert(!editor_mouse::frame.relative && editor_mouse::axis(0,11)==11);
 puts("Locked cursor, relative motion, wheel and idle passed");
 tick(VK_TAB);tick();tick('R');assert(film.editing && film.n==1);
 tick();tick('F');assert(!film.n);tick();tick('F');assert(film.n==1);
 tick();tick(VK_BACK);assert(!film.editing && playing);tick();tick(VK_BACK);assert(!playing);
 puts("Mouse timeline, jog drag, orbit, zoom, keyboard and key editing passed");
}
