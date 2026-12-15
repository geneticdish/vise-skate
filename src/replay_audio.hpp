#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
namespace replay_audio {
// The device feeder is the only reader and writer of the PCM. The script
// thread only exchanges sample numbers and transport commands.
constexpr uint64_t hz=48000, frames=hz*33;
constexpr unsigned live=0,hold=1,normal=2,half=3,quarter=4;
inline std::atomic<uint64_t> head{0},command{live};
inline void stop(){command.store(live);}
inline void play(uint64_t sample,float speed,bool silent){
    unsigned mode=silent?hold:speed<.375f?quarter:speed<.75f?half:normal;
    command.store((sample<<3)|mode);
}
struct Deck{
    float pcm[frames*2]{};
    uint64_t end=0,prior=0;
    double position=0;
    float last[2]{},fade[2]{};
    int ramp=0;
    void process(float* out,unsigned n,bool record){
        const auto cmd=command.load();
        const unsigned mode=unsigned(cmd&7),old=unsigned(prior&7);
        const double target=double(cmd>>3);
        bool cut=mode!=old;
        if(mode>=normal && (cut || (cmd!=prior && std::abs(position-target)>hz*.065))){
            position=target;cut=true;
        }
        if(cut){fade[0]=last[0];fade[1]=last[1];ramp=192;}
        const double rate=mode==quarter?.25:mode==half?.5:1.0;
        for(unsigned j=0;j<n;++j){
            auto* dst=out+2*j;
            if(mode==live && record){
                const auto i=(end%frames)*2;
                for(int ch=0;ch<2;++ch)pcm[i+ch]=std::isfinite(dst[ch])?dst[ch]:0.f;
                ++end;
            }else if(mode!=live){
                dst[0]=dst[1]=0;
                if(mode>=normal){
                    const auto i=uint64_t(position);
                    if(i<end && end-i<=frames){
                        const auto a=(i%frames)*2,b=(std::min(i+1,end-1)%frames)*2;
                        float f=float(position-double(i));
                        for(int ch=0;ch<2;++ch)dst[ch]=pcm[a+ch]+f*(pcm[b+ch]-pcm[a+ch]);
                    }
                    position+=rate;
                }
            }
            for(int ch=0;ch<2;++ch){
                if(ramp)dst[ch]+=(fade[ch]-dst[ch])*(float(ramp)/192.f);
                last[ch]=dst[ch];
            }
            if(ramp)--ramp;
        }
        if(mode==live && record)head.store(end);
        prior=cmd;
    }
};
inline Deck deck;
}
