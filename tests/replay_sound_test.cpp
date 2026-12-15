#include "replay_audio.hpp"
#ifdef _WIN32
#include "ride_replay.hpp"
#endif
#include <cassert>
#include <cstdio>
using namespace replay_audio;
int main(){
 constexpr int n=480;
 float x[2*n]{};
 // Record past the ring's length so the oldest samples have wrapped away.
 constexpr int blocks=int(frames/n)+200;
 constexpr uint64_t recorded=uint64_t(blocks)*n;
 for(int b=0;b<blocks;b++){
   for(int i=0;i<n;i++){x[2*i]=std::sin(2*3.141592653589793*400*i/hz);x[2*i+1]=-x[2*i];}
   deck.process(x,n,true);
 }
 assert(head==recorded);
 auto start=head.load()-hz*10;
 for(float speed:{1.f,.5f,.25f}){
   int peaks=0;
   for(int b=0;b<100;b++){
     if(b%2==0)play(start+uint64_t(b*n*speed),speed,false);
     deck.process(x,n,false);
     for(int i=1;i<n;i++){
       assert(std::abs(x[2*i]+x[2*i+1])<.0001);
       if(x[2*i-2]<=0 && x[2*i]>0)peaks++;
     }
   }
   printf("Rate %.2f: %d Hz, source frames %.0f\n",speed,peaks,deck.position-start);
   assert(std::abs(peaks-400*speed)<=2 && std::abs(deck.position-start-hz*speed)<1);
 }
 play(start,.5f,true);deck.process(x,n,false);
 for(int i=400;i<n*2;i++)assert(x[i]==0);
 play(start+1000,.5f,false);deck.process(x,n,false);
 assert(deck.position==start+1240 && head==recorded);
 play(1,1,false);deck.process(x,n,false);
 for(int i=400;i<n*2;i++)assert(x[i]==0);
 puts("Stereo, wraparound, pause and seek passed");
#ifdef _WIN32
 using namespace rideclip;
 clear();SvOutput o{};record(o,0,.02f);deck.process(x,n,true);record(o,0,.02f);
 playing=true;paused=false;sample(first(),buffer[first()].time+.01f);
 soundtrack(false);assert((command.load()&7)==normal);
 assert(std::abs(double(command.load()>>3)-double(recorded+240))<2);
 assert(transfer(true,false)==Transfer::release && paused && handed_off);
 assert((command.load()&7)==hold);
 assert(transfer(true,true)==Transfer::wait);
 assert(transfer(false,false)==Transfer::wait);
 assert(!escape_chord(l1|r1|circle,100,true)); assert(!escape_chord(l1|r1|circle,1099,true)); assert(escape_chord(l1|r1|circle,1100,true));
 assert(transfer(false,true)==Transfer::resume && paused && !handed_off);
 clear();assert(command==replay_audio::live && !playing);
 puts("Clip timing, menu handoff and reset passed");
#endif
}
