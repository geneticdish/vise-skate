#pragma once
#include <vector>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <windows.h>
#include <DirectXMath.h>
#include "skatev_runtime.h"
#include "replay_audio.hpp"
#include "editor_mouse.hpp"
namespace rideclip {
// A tap of both shoulders returns to the marker without sending a
// physical D-pad Up to GTA. Wait for release to disambiguate emergency exit.
struct MarkerTap {
    bool held=false,armed=false;
    uint64_t start=0;
    bool tick(uint16_t buttons,bool enabled,uint64_t now){
        constexpr unsigned both=0x0300;
        const bool down=(buttons&both)==both;
        const bool clean=(buttons&~both)==0;
        if(!enabled || !clean)armed=false;
        if(down && !held && enabled && clean){start=now;armed=true;}
        bool fire=held && !down && armed && now-start<=500;
        if(!down)armed=false;
        held=down;
        return fire;
    }
};
struct PhoneRecovery {
    enum Action { none, cancel, reset };
    bool armed=false, manual=false, sent=false;
    uint64_t start=0, due=0;
    void begin(uint64_t now,bool force){
        armed=true;manual=force;sent=false;start=now;due=now+32;
    }
    Action tick(uint64_t now,bool eligible,bool phone){
        if(!armed)return none;
        if(!eligible || now-start>1300){armed=false;return none;}
        if(now<due)return none;
        if(manual){armed=false;return reset;}
        if(!sent){
            if(phone){sent=true;due=now+500;return cancel;}
            if(now-start>=150)armed=false;
            return none;
        }
        armed=false;
        return phone?reset:none;
    }
};
struct PhoneGuard {
    bool latched=false;
    int tail=0;
    bool tick(bool owned,bool up,bool released,bool cancel,bool arm=false){
        // Cancel is a separate action. Never let Circle unblock a held Up.
        (void)cancel;
        if(released){latched=false;tail=0;return false;}
        latched=up && (latched || owned || tail>0);
        if(arm || latched)tail=2;
        if(arm || latched)return true;
        if(tail){--tail;return true;}
        return false;
    }
};
struct Frame {
    SvOutput out{};
    uint64_t audio_frame=0;
    float heading{},time{};
    std::vector<float> bones;
    std::vector<uint32_t> slots;
};
constexpr int capacity=1800;
constexpr float kept_seconds=30.f;
static_assert(capacity>=int(kept_seconds*60),"a frame for every Skate tick kept");
static_assert(replay_audio::frames>=replay_audio::hz*uint64_t(kept_seconds+3),"Skate audio for every second kept");
inline Frame buffer[capacity];
inline int next=0,count=0,index=0;
inline float clock_s=0,cursor=0,rate=1;
inline bool show=true,handed_off=false;
inline std::atomic<bool> smoothing{true};
inline bool visual=false;
inline float draw_time=0;
inline int from=0,to=0;
inline float weight=0;
inline Frame display;

inline bool playing=false,paused=false,capturing=false,freecam=false;
inline std::atomic<bool> request{false};
inline float x,y,z,yaw,pitch;
inline void clear(){
    replay_audio::stop();handed_off=false;
    playing=capturing=paused=freecam=false;
    visual=false; draw_time=0; count=next=0; clock_s=0; request=false;
}
inline int first(){return (next+capacity-count)%capacity;}
inline int last(){return (next+capacity-1)%capacity;}
inline void record(const SvOutput& o,float heading,float dt){
    // Keep float timestamps local even on hour-long sessions. No keys
    // exist while recording, and only active ring entries are observable.
    if(clock_s>=64.f && !playing){
        for(int i=0;i<count;++i)buffer[(first()+i)%capacity].time-=32.f;
        clock_s-=32.f;draw_time-=32.f;
    }
    clock_s+=std::clamp(dt,0.f,.25f);
    capturing=!count || clock_s-buffer[last()].time>=.015f;
    if(!capturing) return;
    Frame& f=buffer[next];
    f.audio_frame=replay_audio::head.load();
    f.out=o; f.heading=heading; f.time=clock_s; f.bones.clear(); f.slots.clear();
    next=(next+1)%capacity;
    if(count<capacity) ++count;
    while(count>1 && clock_s-buffer[first()].time>kept_seconds) --count;
}
inline void seek(float t){
    cursor=std::clamp(t,buffer[first()].time,buffer[last()].time);
    int lo=0, hi=count;
    while(lo+1<hi){
        int mid=(lo+hi)/2;
        if(buffer[(first()+mid)%capacity].time<=cursor) lo=mid; else hi=mid;
    }
    index=(first()+lo)%capacity;
}
#include "ride_interpolate.inl"
inline void soundtrack(bool silent){
    if(!playing || !count){replay_audio::stop();return;}
    const auto a=buffer[from].audio_frame,b=buffer[to].audio_frame;
    const auto at=a+(b>=a?uint64_t(double(b-a)*weight):0);
    replay_audio::play(at,rate,paused || handed_off || silent);
}
inline bool held(int key){return (GetAsyncKeyState(key)&0x8000)!=0;}
inline bool pressed(int key){
    static bool prev[256]{};
    bool now=held(key), edge=now&&!prev[key]; prev[key]=now; return edge;
}
// Input is normalized to XInput masks by the existing SDL / XInput reader.
constexpr unsigned share=0x20, cross=0x1000, circle=0x2000, square=0x4000, triangle=0x8000;
constexpr unsigned l1=0x100,r1=0x200,l3=0x40,r3=0x80;
inline SvPad pad{};
inline unsigned edge=0, previous=0;
inline bool waiting=false, recenter=false;
inline float lens=60;
#include "film.inl"
inline bool focused(){
    DWORD pid=0; GetWindowThreadProcessId(GetForegroundWindow(),&pid);
    return pid==GetCurrentProcessId();
}
inline float stick(int value){
    float t=std::clamp((std::abs(value)-4400)/28367.f,0.f,1.f);
    return std::copysign(t*(.30f+.70f*t),float(value));
}
inline float trigger(int value){return std::max(0,value-20)/235.f;}
// Script-thread flight state. Leave the simulation still until a new spawn is requested.
struct Flight {
    bool on=false, latched=false, leaving=false;
    uint64_t suspended=0;
    float az=0, tilt=0, facing=0;
    SvVec3 origin{}, delta{};
    SvPad input{};
    bool chord(unsigned bits,bool enabled){
        constexpr unsigned pair=0x0280; // RB and right stick
        if(!(bits&pair)) latched=false;
        if((bits&pair)!=pair || latched) return false;
        latched=true;
        return enabled;
    }
    void move(SvOutput& o,float dt){
        dt=std::clamp(dt,0.f,.05f);
        az=std::remainder(az-stick(input.right_x)*2.6f*dt,6.2831853f);
        tilt=std::clamp(tilt+stick(input.right_y)*2.f*dt,-1.35f,1.35f);
        const float speed=dt*((input.buttons&0x1000)?32.f:9.f);
        const float a=stick(input.left_x)*speed,b=stick(input.left_y)*speed;
        const float cs=std::cos(az),sn=std::sin(az);
        const SvVec3 step{cs*a-sn*b,sn*a+cs*b,speed*(trigger(input.right_trigger)-trigger(input.left_trigger))};
        auto shift=[&](SvVec3& v){v.x+=step.x;v.y+=step.y;v.z+=step.z;};
        shift(o.skater_position); shift(o.board_position);
        const auto pos=o.skater_position;
        delta={pos.x-origin.x,pos.y-origin.y,pos.z-origin.z};
        o.velocity={};
        o.camera_valid=1;
        o.camera_rotation={tilt*57.29578f,0,az*57.29578f};
        o.camera_position={pos.x+sn*3.8f*std::cos(tilt),pos.y-cs*3.8f*std::cos(tilt),pos.z+1.f-3.8f*std::sin(tilt)};
    }
};
inline Flight flight;
inline bool take_pad(SvPad& input,bool active){
    const unsigned bits=input.connected ? input.buttons : 0;
    edge=active ? bits & ~previous : 0;
    previous=bits;
    pad=active && input.connected ? input : SvPad{};
    if(!input.connected) waiting=false;
    if(waiting && !bits && !trigger(input.left_trigger) && !trigger(input.right_trigger)
        && !stick(input.left_x) && !stick(input.left_y) && !stick(input.right_x) && !stick(input.right_y))
        waiting=false;
    const bool capture=playing || waiting || (edge&share);
    if(capture){
        auto connected=input.connected;
        input={}; input.connected=connected;
    }
    return capture;
}
inline int jog=0;
inline float repeatIn=0;
inline bool scrubbing=false, keyboardUI=true;
struct MouseDrag {
    POINT last{};
    int button=0;
    editor_mouse::Timeline track{};
    bool absolute=false;
    float dx=0,dy=0;
    void poll(){
        dx=dy=0;
        const int down=held(VK_RBUTTON)?2:held(VK_MBUTTON)?3:held(VK_LBUTTON)?1:0;
        POINT pt{};
        if(!down){button=0;return;}
        const bool cursorOK=GetCursorPos(&pt)!=0;
        if(!cursorOK)pt=last;
        if(down!=button){
            track=editor_mouse::timeline.load();
            absolute=cursorOK && show && down==1 && track.contains(pt.x,pt.y);
        }else{
            dx=editor_mouse::axis(editor_mouse::frame.x,float(pt.x-last.x));
            dy=editor_mouse::axis(editor_mouse::frame.y,float(pt.y-last.y));
            if(absolute && pt.x==last.x && dx!=0)absolute=false;
        }
        button=down;last=pt;
        if(!absolute && cursorOK && !editor_mouse::frame.relative){
            RECT bounds{};
            if(GetWindowRect(GetForegroundWindow(),&bounds) &&
               (pt.x<=bounds.left+2 || pt.x>=bounds.right-3 || pt.y<=bounds.top+2 || pt.y>=bounds.bottom-3)){
                int cx=(bounds.left+bounds.right)/2,cy=(bounds.top+bounds.bottom)/2;
                if(SetCursorPos(cx,cy))last={cx,cy};
            }
        }
    }
};
inline MouseDrag mouse;
inline void step_frame(int direction){
    int offset=(index-first()+capacity)%capacity;
    if(direction<0 && cursor>buffer[index].time+.0001f) ++offset;
    index=(first()+std::clamp(offset+direction,0,count-1))%capacity;
    cursor=buffer[index].time;
    paused=true;
}
inline bool advance_controls(float dt,bool focus,bool toggle){
    visual=false; capturing=false;
    bool key=focus && pressed(VK_F6);
    const bool released=scrubbing;
    scrubbing=false;
    if(playing && film.editing && (edge&circle) && !(edge&share) && !key && !toggle){
        film.editing=false; paused=true; show=true; jog=0;
        return true;
    }
    if(toggle || key || (edge&share) || (playing && (edge&circle))){
        if(playing){
            waiting=pad.connected!=0;
            replay_audio::stop();handed_off=false;
            playing=freecam=recenter=false;
            return false;
        }
        if(count<2) return false;
        film={}; jog=0; mouse={}; keyboardUI=key || !(edge&share); playing=true; show=true; paused=freecam=recenter=false; rate=1;
        seek(buffer[first()].time);
        return true;
    }
    if(!playing || !focus){mouse={};return playing;}
    mouse.poll();
    if(pad.buttons || edge || trigger(pad.right_trigger) || trigger(pad.left_trigger) ||
       stick(pad.left_x) || stick(pad.left_y) || stick(pad.right_x) || stick(pad.right_y)) keyboardUI=false;
    if(mouse.button || editor_mouse::frame.wheel || !pad.connected || held(VK_LEFT) || held(VK_RIGHT) || held(VK_DOWN) || held(VK_UP) || held(VK_SPACE) || held(VK_TAB) || held(VK_BACK)) keyboardUI=true;
    for(char k:"WASDQERFTGYHZXCVBMP123IJKL")if(k && held(k))keyboardUI=true;
    if(pressed(VK_BACK)){
        if(film.editing){film.editing=false;paused=show=true;}
        else {waiting=pad.connected!=0;replay_audio::stop();playing=freecam=recenter=false;return false;}
    }
    if(mouse.button==1){
        paused=scrubbing=true;jog=0;
        if(mouse.absolute)seek(buffer[first()].time+mouse.track.fraction(mouse.last.x)*(buffer[last()].time-buffer[first()].time));
        else seek(cursor+mouse.dx*(held(VK_SHIFT)?.001f:.0125f));
        rate=film.speed(cursor);
        return true;
    }
    if((mouse.button==2 || mouse.button==3 || editor_mouse::frame.wheel) && film.mode!=1){
        recenter=film.mode==0;film.mode=1;freecam=true;
    }
    if(pressed('H') || (edge&l3)) show=!show;
    if(film.editing && !show) edge &= ~15u; // uncluttered framing uses the normal camera D-pad
    if(edit_shot()){jog=0;rate=film.speed(cursor);return true;}
    if(pressed(VK_SPACE) || pressed('P') || (edge&cross)){
        if(paused && cursor>=buffer[last()].time) seek(buffer[first()].time);
        paused=!paused;
    }
    if(pressed('C') || (edge&square)){
        film.mode=(film.mode+1)%(film.n?4:3);
        freecam=film.mode!=0; recenter=film.mode==1;
    }

    // Tap for a single frame, then repeat after a short deliberate hold.
    const int keys=int(held('X'))-int(held('Z'));
    const int dir=keys?keys:film.editing?0:int(bool(pad.buttons&r1))-int(bool(pad.buttons&l1));
    if(!dir) jog=0;
    if(dir && (keys || (edge&(l1|r1)) || jog==dir)){
        if(jog!=dir){
            jog=dir;repeatIn=.32f;step_frame(dir);
        } else {
            repeatIn-=std::min(dt,.08f);
            while(repeatIn<=0){step_frame(dir);repeatIn+=1.f/12;}
        }
        rate=film.speed(cursor);return true;
    }
    float scrub=trigger(pad.right_trigger)-trigger(pad.left_trigger);
    float keyboard=float(held(VK_RIGHT))-float(held(VK_LEFT));
    if(keyboard || scrub){
        paused=true; scrubbing=true;
        // Fine control near rest and fast travel at full pull.
        const float speed=scrub*(.22f+5.78f*scrub*scrub);
        seek(cursor+std::min(dt,.08f)*(keyboard?3.f*keyboard:speed));
    }else if(released && film.editing && paused && film.n){
        int best=-1;float distance=.035f;
        for(int i=0;i<film.n;++i){
            const float d=std::abs(film.keys[i].t-cursor);
            if(d<distance){best=i;distance=d;}
        }
        if(best>=0)seek(film.keys[best].t);
    }else if(!paused)seek(film.advance(cursor,dt));
    if(film.editing && film.mode==3 && film.n>1 && !paused && cursor>=film.keys[film.n-1].t){
        seek(film.keys[film.n-1].t); paused=true;
    }
    rate=film.speed(cursor);
    if(cursor>=buffer[last()].time) paused=true;
    return true;
}
// Return to the editor only after a stable gameplay view. GTA can
// switch from its pause menu to photo mode without keeping pause flags set.
enum class Transfer { none, release, wait, resume };
inline uint64_t gameplay_since=0;
inline Transfer transfer(bool menu,bool resume,bool gameplay=false,uint64_t now=0){
    if(!playing)return Transfer::none;
    if(menu || handed_off)mouse={};
    if(!handed_off && menu){
        gameplay_since=0; handed_off=true; paused=true; capturing=false;
        replay_audio::play(0,rate,true);
        return Transfer::release;
    }
    if(!handed_off)return Transfer::none;
    if(menu || !gameplay)gameplay_since=0;
    else if(!gameplay_since)gameplay_since=now;
    if(!menu && (resume || (gameplay_since && now-gameplay_since>=400))){
        show=true; gameplay_since=0;
        handed_off=false;edge=0;request=false;
        return Transfer::resume;
    }
    return Transfer::wait;
}
inline bool escape_chord(unsigned buttons,uint64_t now,bool focus){
    static uint64_t since=0;
    constexpr unsigned chord=l1|r1|circle;
    if(!focus || (buttons&chord)!=chord){since=0;return false;}
    if(!since)since=now;
    if(now-since<1000)return false;
    since=0;return true;
}
inline bool update(float dt){
    return advance_controls(dt,focused(),request.exchange(false));
}
template<class Pose> void move_camera(Pose& p,float dt){
    if(!playing || !freecam || recenter){
        x=p.x;y=p.y;z=p.z;pitch=p.pitch;yaw=p.yaw;lens=p.fov;recenter=false;
        if(!playing || !freecam) return;
    }
    if(film.mode==3 && film.n) load_shot(film.at(cursor));
    else if(film.mode==1){
    auto axis=[](int a,int b){return float(held(a))-float(held(b));};
    float sensitivity=std::clamp(lens/60.f,.25f,1.2f);
    if(dt>0 && mouse.button==2){
        const float sensitivityMouse=.003f*sensitivity*(held(VK_CONTROL)?.25f:1.f);
        yaw-=mouse.dx*sensitivityMouse; pitch-=mouse.dy*sensitivityMouse;
    }
    if(dt>0)lens=std::clamp(lens+(mouse.button==3?mouse.dy*.15f:0.f)-editor_mouse::frame.wheel*3.f,20.f,100.f);
    mouse.dx=mouse.dy=0;
    const float travel=held(VK_SHIFT)?18.f:held(VK_CONTROL)?1.f:5.f;
    yaw+=dt*(axis('J','L')-stick(pad.right_x)*2.f*sensitivity);
    pitch=std::clamp(pitch+dt*(axis('I','K')+stick(pad.right_y)*1.6f*sensitivity),-1.5f,1.5f);
    float f=dt*(travel*axis('W','S')+8*stick(pad.left_y));
    float r=dt*(travel*axis('D','A')+8*stick(pad.left_x));
    x+=r*std::cos(yaw)-f*std::sin(yaw);
    y+=r*std::sin(yaw)+f*std::cos(yaw);
    z+=dt*(travel*axis('E','Q')+(film.editing && show?0:5*(int(bool(pad.buttons&1))-int(bool(pad.buttons&2)))));
    }
    if(film.mode==2 || (film.mode==3 && film.track)){
        auto v=display.out.skater_position;
        float dx=v.x-x,dy=v.y-y;
        float d=std::hypot(dx,dy);
        if(d>.001f)yaw=std::atan2(-dx,dy);
        pitch=std::clamp(std::atan2(v.z+.65f-z,d),-1.55f,1.55f);
    }
    if(film.mode!=3)
        lens=std::clamp(lens+dt*35*(int(held(VK_DOWN)||((!film.editing || !show) && (pad.buttons&4)))-int(held(VK_UP)||((!film.editing || !show) && (pad.buttons&8)))),20.f,100.f);
    p.x=x;p.y=y;p.z=z;p.pitch=pitch;p.yaw=yaw;p.fov=lens;
}
template<class Pose> void camera(Pose& p,float dt){
    move_camera(p,focused()?std::clamp(dt,0.f,.05f):0.f);
}
}
