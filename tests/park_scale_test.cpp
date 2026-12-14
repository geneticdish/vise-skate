#include "ramps_store.hpp"
#include <cassert>
int main(){
using namespace ramps_store;
for(float scale:{.25f,1.f,1.75f,4.f,6.f,20.f,50.f,100.f}){
File in,out; std::string err; int skipped=0;
in.ramps.push_back({"bank",1,2,-3,42,15,-5,scale});
auto text=to_json(in);
assert(from_json(text,out,err,skipped)&&out.ramps.size()==1);
auto e=out.ramps[0];
assert(e.pitch_deg==15 && e.roll_deg==-5 && e.z==-3 && e.scale==scale);
}
}
