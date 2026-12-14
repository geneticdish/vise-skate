#pragma once
#include <cstdint>
namespace photo_guard {
enum class Event { idle, release, waiting, resume };
struct State {
    bool active=false;
    uint64_t since=0;
    Event tick(bool riding,bool entering,bool paused,bool gameplay,bool manual,uint64_t now){
        if(!riding){active=false; since=0; return Event::idle;}
        if(!active){
            if(!entering)return Event::idle;
            active=true;since=0;return Event::release;
        }
        if(entering || paused){since=0;return Event::waiting;}
        if(!manual){
            if(!gameplay){since=0;return Event::waiting;}
            if(!since)since=now;
            if(now-since<400)return Event::waiting;
        }
        active=false;since=0;return Event::resume;
    }
};
inline State live;
}
