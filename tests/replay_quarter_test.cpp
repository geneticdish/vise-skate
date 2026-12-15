#include "ride_replay.hpp"
#include <cassert>
#include <cstdio>
#include <chrono>
using namespace rideclip;
int main(){
 SvOutput o{};
 std::vector<uint32_t> slots;
 for(int i=0;i<100;++i)slots.push_back(8*i+1);
 std::vector<float> mats(886*16),out(mats.size());
 for(int i=0;i<240;++i){
    float dt=(i%3==0?1:2)/60.f;
    float t=clock_s+dt;
    o.skater_position.x=8*t+.4f*std::sin(7*t);
    o.board_position=o.skater_position;
    float theta=t*36;
    o.board_rotation={0,0,std::sin(theta/2),std::cos(theta/2)};
    record(o,0,dt);
    for(int j=0;j<886;++j){
        auto m=mats.data()+16*j;
        m[0]=m[5]=std::cos(theta);m[1]=std::sin(theta);m[4]=-m[1];
        m[10]=m[15]=1;m[12]=o.skater_position.x;
    }
    capture_pose(mats,slots);

 }
 double err=0,spin=0;
 auto start=std::chrono::steady_clock::now();
 for(int i=0;i<7200;++i){
    float t=.1f+(i%720)*.25f/36;
    seek(t);sample(index,cursor);
    bool ok=pose_sample(out,&slots);

    assert(ok);
    float exact=8*t+.4f*std::sin(7*t);
    err+=std::abs(display.out.board_position.x-exact);
    spin+=std::abs(std::remainder(std::atan2(out[17],out[16])-36*t,6.283185307f));
    assert(std::abs(out[28]-display.out.skater_position.x)<.0001f);
 }
 double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count()/7200;
 printf("Synthetic 0.25x 36 Hz: %.3f mm position MAE, %.5f deg bone rotation MAE, %.2f us/sample, %zu pose bytes/frame\n",
    err/7200*1000,spin/7200*57.29578,us,buffer[first()].bones.size()*4
    +slots.size()*4

 );
 assert(err/7200<.0006 && spin/7200<.0001);
 slots[0]=0;assert(!pose_sample(out,&slots));
 clear();
 for(int i=1;i<=216000;++i){
    o.tick=i;live(o,0,1.f/60);
    assert(clock_s<65 && draw_time<=clock_s);
 }
 assert(count>1790);
 puts("Layout mismatch and one-hour ring wrap passed");

}
