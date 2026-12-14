// Clip-local camera track, evaluated in replay seconds for reversible scrubbing.
struct Shot { float t,x,y,z,pitch,yaw,fov,speed=1; };
struct Film {
    Shot keys[32]{}, deleted{};
    bool undo=false;
    int mode=0,n=0,curve=0;
    bool track=false,editing=false,full=false;
    float base=1;
    int active(float t)const{
        int i=lower(t);
        return i<n && keys[i].t==t?i:i-1;
    }
    float speed(float t)const{
        int i=active(t);
        return i<0?base:keys[i].speed;
    }
    float advance(float t,float seconds)const{
        float speedNow=speed(t);
        for(int i=active(t)+1;i<n;++i){
            float cost=(keys[i].t-t)/speedNow;
            if(seconds<cost)break;
            seconds-=cost;t=keys[i].t;speedNow=keys[i].speed;
        }
        return t+seconds*speedNow;
    }
    int lower(float t)const{
        int i=0;
        while(i<n && keys[i].t<t)++i;
        return i;
    }
    int match(float t)const{
        int i=lower(t-.006f);
        return i<n && std::abs(keys[i].t-t)<.0061f?i:-1;
    }
    void save(Shot s){
        int i=match(s.t);
        if(i<0){
            if(n==32){full=true;return;}
            i=lower(s.t);
            std::move_backward(keys+i,keys+n,keys+n+1);
            ++n;
        }
        keys[i]=s;full=false;undo=false;
    }
    void remove(float t){
        int i=match(t);
        if(i<0)return;
        deleted=keys[i];undo=true;
        --n;
        std::move(keys+i+1,keys+n+1,keys+i);
        full=false;
        if(!n && mode==3)mode=1;
    }
    Shot at(float t)const{
        int i=lower(t);
        if(!i)return keys[0];
        if(i==n)return keys[n-1];
        auto a=keys[i-1],b=keys[i];
        float span=b.t-a.t,u=(t-a.t)/span;
        auto value=[&](float Shot::*m){
            auto delta=[&](Shot l,Shot r){
                float diff=r.*m-l.*m;
                return m==&Shot::yaw?std::remainder(diff,6.283185307f):diff;
            };
            float d=delta(a,b);
            if(curve==1)return a.*m+d*u;
            float v=a.*m+d*u*u*(3-2*u);
            if(curve==2)return v;
            // Harmonic slopes suppress overshoot at turns and uneven key spacing.
            auto slope=[&](Shot l,Shot r){
                float h=delta(l,r)*span/(r.t-l.t);
                return h*d>0?2*h*d/(h+d):0.f;
            };
            if(i>1)v+=u*(1-u)*(1-u)*slope(keys[i-2],a);
            if(i+1<n)v-=u*u*(1-u)*slope(b,keys[i+1]);
            return v;
        };
        return {t,value(&Shot::x),value(&Shot::y),value(&Shot::z),
                value(&Shot::pitch),value(&Shot::yaw),value(&Shot::fov)};
    }
};
inline Film film;
inline void load_shot(Shot s){
    x=s.x;y=s.y;z=s.z;pitch=s.pitch;yaw=s.yaw;lens=s.fov;
}
inline float cycle_rate(float v){return v==1?.5f:v==.5f?.25f:1.f;}
inline bool edit_shot(){
    if(pressed(VK_TAB) || pressed('M') || (edge&r3)){
        film.editing=!film.editing;
        show=true; paused=true;
        if(film.editing && !freecam){freecam=true;film.mode=1;recenter=true;}
        return true;
    }
    bool save=pressed('R') || pressed('B'),erase=pressed('F') || pressed(VK_DELETE),preview=pressed('V');
    bool curve=pressed('G'),tracking=pressed('Y'),speed=pressed('T') || (edge&triangle);
    bool prev=pressed('1') || pressed(VK_OEM_4),nextKey=pressed('3') || pressed(VK_OEM_6);
    if(film.editing){
        save|=bool(edge&1);erase|=bool(edge&2);preview|=bool(edge&square);
        curve|=bool(edge&l1);tracking|=bool(edge&r1);
        prev|=bool(edge&4);nextKey|=bool(edge&8);
    }
    if(speed && !film.editing){
        int i=film.active(cursor);
        float& v=i<0?film.base:film.keys[i].speed;
        v=cycle_rate(v);
        return false;
    }
    if(!(speed || save || erase || preview || curve || tracking || prev || nextKey))return false;
    paused=true;
    if(curve)film.curve=(film.curve+1)%3;
    if(tracking)film.track=!film.track;
    int here=film.match(cursor);
    if(save || speed){
        if(here>=0)seek(film.keys[here].t);
        float v=film.speed(cursor);
        if(speed && here>=0)film.keys[here].speed=cycle_rate(v);
        else film.save({cursor,x,y,z,pitch,yaw,lens,speed?cycle_rate(v):v});
    }
    if(erase){
        if(here>=0)film.remove(cursor);
        else if(film.undo){
            const Shot k=film.deleted;
            film.save(k);seek(k.t);load_shot(k);
            freecam=true;film.mode=1;recenter=false;
        }
    }
    if(preview && film.n){
        freecam=true;film.mode=film.mode==3?1:3;recenter=false;
        if(film.mode==3 && film.n>1){
            seek(film.keys[0].t);
            paused=false;
        }
    }
    if((prev || nextKey) && film.n){
        int i=prev?film.lower(cursor-.006f)-1:film.lower(cursor+.006f);
        auto k=film.keys[std::clamp(i,0,film.n-1)];
        seek(k.t);load_shot(k);freecam=true;film.mode=1;recenter=false;
    }
    return true;
}
