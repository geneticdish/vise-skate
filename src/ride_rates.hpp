#pragma once
#include <algorithm>
#include <cstdio>
namespace ride_rates {
// Both the pad menu and the runtime calls run on the plugin tick.
inline int values[2]={10,10}, grind=2;
constexpr const char* levels[]={"1.0x","1.25x","1.5x","2.0x","3.0x"};
constexpr int low[2]={1,5}, high[2]={20,30};
inline bool changed=true;
inline void adjust(int row,int delta){
    if(row==3){values[0]=values[1]=10;grind=2;}
    else if(row==2)grind=delta?std::clamp(grind+delta,0,4):2;
    else values[row]=delta ? std::clamp(values[row]+delta,low[row],high[row]) : 10;
    changed=true;
}
inline void label(int row,char (&out)[48]){
    if(row==2){
        char ticks[]="------------";
        ticks[grind*11/4]='|';
        std::snprintf(out,sizeof(out),"Grind Assist   [%s]   %s",ticks,levels[grind]);
        return;
    }
    char bar[]="------------";
    bar[(values[row]-low[row])*11/(high[row]-low[row])]='|';
    std::snprintf(out,sizeof(out),"%s   [%s]   %d.%dx",row?"Flip speed":"Gravity",bar,values[row]/10,values[row]%10);
}
}
