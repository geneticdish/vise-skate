#include "ride_replay.hpp"
#include <cassert>
int main(){
 rideclip::Flight f;
 assert(!f.chord(0x200,true));assert(f.chord(0x280,true));assert(!f.chord(0x280,true));
 assert(!f.chord(0x80,true));assert(!f.chord(0x280,true));f.chord(0,true);
 assert(!f.chord(0x280,false));assert(!f.chord(0x280,true));f.chord(0,true);
 assert(f.chord(0x280,true));
 SvOutput o{};o.board_position.z=-.3f;
 f.input.left_y=32767; f.input.right_trigger=255;
 for(int i=0;i<60;i++)f.move(o,1.f/60);
 assert(fabs(o.skater_position.y-9)<.001 && fabs(f.delta.z-9)<.001);
 assert(fabs(o.board_position.z-8.7)<.001);
}
