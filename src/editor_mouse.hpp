#pragma once
#include <atomic>
#include <windows.h>
#include <cstring>
#include <cmath>
#include <cstdint>
#include <algorithm>
namespace editor_mouse {
// SDL3 event watch observes motion without draining the game's event queue.
// Event producers may run on another thread. Only the script tick consumes deltas.
struct Motion { float x=0,y=0,wheel=0; bool relative=false; };
inline Motion frame;
inline std::atomic<bool> listening{false};
inline std::atomic<float> mx{0},my{0},mw{0};
inline std::atomic<unsigned> samples{0};
inline bool __cdecl on_event(void*,void* event){
    if(!listening.load(std::memory_order_relaxed) || !event)return true;
    auto bytes=static_cast<const unsigned char*>(event);
    uint32_t type;std::memcpy(&type,bytes,4);
    auto number=[&](int offset){
        float v;std::memcpy(&v,bytes+offset,4);
        return std::isfinite(v)?v:0.f;
    };
    if(type==0x400){ // SDL_EVENT_MOUSE_MOTION, xrel/yrel
        const float x=number(36),y=number(40);
        if(x || y){mx.fetch_add(x);my.fetch_add(y);samples.fetch_add(1);}
    }else if(type==0x403){ // SDL_EVENT_MOUSE_WHEEL
        uint32_t flipped;std::memcpy(&flipped,bytes+32,4);
        mw.fetch_add(number(28)*(flipped?-1.f:1.f));
    }
    return true;
}
using Watch=bool(__cdecl*)(void*,void*);
using Add=bool(__cdecl*)(Watch,void*);
using Remove=void(__cdecl*)(Watch,void*);
inline HMODULE module=nullptr;
inline Remove remove_watch=nullptr;
inline void stop(){
    listening=false;
    if(remove_watch && GetModuleHandleW(L"SDL3.dll")==module)remove_watch(on_event,nullptr);
    module=nullptr;remove_watch=nullptr;frame={};
}
inline void drain(){
    const auto n=samples.exchange(0);
    frame={mx.exchange(0),my.exchange(0),mw.exchange(0),n!=0};
    frame.relative=frame.relative || frame.x || frame.y;
}
inline void begin_frame(bool active){
    if(!active){listening=false;frame={};return;}
    if(!listening){
        drain();frame={};
        if(!remove_watch){
            module=GetModuleHandleW(L"SDL3.dll");
            if(module){
                auto add=reinterpret_cast<Add>(GetProcAddress(module,"SDL_AddEventWatch"));
                auto remove=reinterpret_cast<Remove>(GetProcAddress(module,"SDL_RemoveEventWatch"));
                if(add && remove && add(on_event,nullptr))remove_watch=remove;
            }
        }
        listening=true;
    }else drain();
}
inline float axis(float raw,float cursor){
    if(frame.relative)return std::clamp(raw,-500.f,500.f);
    return std::abs(cursor)<200?cursor:0.f;
}
// The overlay thread publishes screen coordinates after layout. Drag bounds
// are frozen on press so changing from gamepad to keyboard cannot shift a seek.
struct Timeline {
    int left=0, right=0, y=0, radius=0;
    bool contains(int x,int py) const {
        return right>left && x>=left-radius && x<=right+radius && py>=y-radius && py<=y+radius;
    }
    float fraction(int x)const {
        return std::clamp(float(x-left)/std::max(1,right-left),0.f,1.f);
    }
};
inline std::atomic<Timeline> timeline{};
struct Tools {
    bool down=false, used=false, tap=false, fit=false, reset=false, snap=false, marker=false;
    unsigned previous=0,blocked=0;
    float zoom=0;
    int scale=0,depth=0;
    bool waitTriggers=false;
    unsigned update(unsigned bits,int left,int right,bool enabled){
        const unsigned rise=bits&~previous;
        previous=bits;
        const bool active=enabled && (bits&0x80);
        tap=down && !active && enabled && !used;
        if(!active)used=false;
        down=active;
        scale=active?int(bool(bits&1))-int(bool(bits&2)):0;
        depth=active?int(bool(bits&8))-int(bool(bits&4)):0;
        fit=active && (rise&0x40);
        snap=active && (rise&0x4000);
        marker=active && (rise&0x8000);
        reset=active && (rise&0x1000);
        zoom=active?(std::max(0,left-25)-std::max(0,right-25))/230.f:0;
        if(left<25 && right<25)waitTriggers=false;
        if(active && (left>25 || right>25))waitTriggers=used=true;
        blocked&=bits;
        if(active){
            blocked|=bits&0xd34f;
            if(blocked)used=true;
        }
        return bits&~(blocked|0x80u);
    }
};
inline float dolly(float distance,float amount){
    return std::clamp(distance*std::exp(std::clamp(amount,-.45f,.45f)),.65f,5000.f);
}
}
