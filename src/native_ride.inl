// The VISE menu extension exposes actions and toggles. Callbacks only queue
// the user's choices. The skate tick owns settings, runtime calls and writes.
namespace native_ride {
constexpr char page[]="vise_skate_settings";
enum Field {Foot,Gravity,Flip,Air,Difficulty,Style,Smooth,Icons,Grind,CameraHigh,Fields};
constexpr const wchar_t* keys[]={L"Goofy",L"GravityTenths",L"FlipTenths",L"UnlimitedAir",L"Difficulty",L"Style",L"SmoothMotion",L"ReplayIcons",L"GrindAssistLevel",L"camera_type"};
int value(int field){
    switch(field){
        case CameraHigh:return camera::g_type.load();
        case Grind:return ride_rates::grind;
        case Foot:return camera::g_goofy.load()!=0;
        case Gravity:case Flip:return ride_rates::values[field-Gravity];
        case Air:return rideprefs::airtime();
        case Difficulty:return int(rideprefs::difficulty.load());
        case Style:return int(rideprefs::style.load());
        case Smooth:return rideclip::smoothing.load();
        default:return rideprefs::icons;
    }
}
int saved[Fields]{};
void remember(){for(int i=0;i<Fields;++i)saved[i]=value(i);}
struct Option{
    const char* text;
    int field,target;
    menu_handle_t handle=0;
    int shown=-1;
    std::atomic<int> pending{-1};
};
Option options[]={
    {"Goofy stance",Foot,-1},{"High camera",CameraHigh,-1},{"Unlimited airtime",Air,-1},{"Smooth live motion",Smooth,-1},
    {"Difficulty: Easy",Difficulty,0},{"Difficulty: Normal",Difficulty,1},{"Difficulty: Hardcore",Difficulty,2},
    {"Style: Default",Style,0},{"Style: Loose",Style,1},{"Style: Gonzo",Style,2},{"Style: Aggressive",Style,3},
    {"Gravity  0.5x",Gravity,5},{"Gravity  0.8x",Gravity,8},{"Gravity  1.0x",Gravity,10},
    {"Gravity  1.2x",Gravity,12},{"Gravity  1.5x",Gravity,15},{"Gravity  2.0x",Gravity,20},
    {"Flip speed  0.5x",Flip,5},{"Flip speed  0.8x",Flip,8},{"Flip speed  1.0x",Flip,10},
    {"Flip speed  1.2x",Flip,12},{"Flip speed  1.5x",Flip,15},{"Flip speed  2.0x",Flip,20},{"Flip speed  3.0x",Flip,30},
    {"Grind Assist  1.0x",Grind,0},{"Grind Assist  1.25x",Grind,1},{"Grind Assist  1.5x",Grind,2},
    {"Grind Assist  2.0x",Grind,3},{"Grind Assist  3.0x",Grind,4},
    {"Replay icons: Automatic",Icons,0},{"Replay icons: PlayStation",Icons,1},{"Replay icons: Xbox",Icons,2}
};
int state(const Option& o){return o.target<0 ? value(o.field):int(o.target==value(o.field));}
void VISE_CALL pick(void* ptr,int32_t on){static_cast<Option*>(ptr)->pending.store(on!=0);}
Option fine[]={{"Gravity",Gravity,-2},{"Flip speed",Flip,-2},{"Difficulty",Difficulty,-2},
               {"Riding style",Style,-2},{"Replay icons",Icons,-2}};
void VISE_CALL number(void* ptr,float v){
    auto& o=*static_cast<Option*>(ptr);
    const int i=o.field-Gravity;
    if(std::isfinite(v))o.pending.store(std::clamp(int(std::lround(v*10)),ride_rates::low[i],ride_rates::high[i]));
}
void VISE_CALL choice(void* ptr,int32_t v){
    auto& o=*static_cast<Option*>(ptr);
    if(v>=0 && v<(o.field==Style?4:3))o.pending.store(v);
}
const RideMenuApi* advanced(const MenuExtV1* m){
    if(!m || m->size<sizeof(RideMenuApi) || m->abi_minor<2)return nullptr;
    auto* api=reinterpret_cast<const RideMenuApi*>(m);
    return api->register_float && api->register_list && api->set_float && api->set_list_index ? api:nullptr;
}
void mount(Plugin& p,const MenuExtV1* m){
    if(!m->register_toggle || !m->set_toggle_state ||
        m->register_submenu(page,"Skate 3 Settings","Ride preferences, physics and replay controls.",&p.settings_page)!=VISE_OK)return;
    bool custom[Fields]{};
    if(auto* api=advanced(m)){
        const char* levels[]={"Easy","Normal","Hardcore"};
        const char* styles[]={"Default","Loose","Gonzo","Aggressive"};
        const char* icons[]={"Automatic","PlayStation","Xbox"};
        for(auto& o:fine){
            o.shown=value(o.field);
            bool ok=false;
            if(o.field==Gravity || o.field==Flip){
                const int i=o.field-Gravity;
                ok=api->register_float(page,o.text,i?"Airborne kickflip and heelflip animation rate.":"Skate gravity multiplier.",
                    o.shown*.1f,ride_rates::low[i]*.1f,ride_rates::high[i]*.1f,.1f,number,&o,&o.handle)==VISE_OK;
            }else{
                ok=api->register_list(page,o.text,"Change with left and right.",
                    o.field==Icons?icons:o.field==Style?styles:levels,o.field==Style?4:3,o.shown,choice,&o,&o.handle)==VISE_OK;
            }
            if(ok){p.items[p.item_count++]=o.handle;custom[o.field]=true;}
            else o.handle=0;
        }
    }
    for(auto& o:options){
        if(custom[o.field])continue;
        o.shown=state(o);
        const char* hint=o.field==Foot?"On: Goofy. Off: Regular. Also L1 + R3.":
            o.field==CameraHigh?"High when enabled, Low when disabled. Also L1 + L3.":
            o.field==Grind?"Grind entry distance. 1.0x is native, 1.5x is the default.":
            o.field==Smooth?"Smooth downhill motion. Visual delay grows from 33 to 67 ms with speed.":
            o.field==Gravity || o.field==Flip?"Select a preset. Use Skate > Settings > Physics for 0.1x steps.":
            o.field==Icons?"Select controller prompts for the replay editor.":
            o.field==Air?"Allow long drops without a timed respawn.":"Select one option for your skating profile.";
        if(p.item_count<int(std::size(p.items)) && m->register_toggle(page,o.text,hint,o.shown,pick,&o,&o.handle)==VISE_OK)
            p.items[p.item_count++]=o.handle;
    }
    LOGI("Skate 3 Settings mounted with VISE menu extension");
}
void sync(Plugin& p){
    auto consume=[](Option& o){
        int on=o.pending.exchange(-1);
        if(on<0)return;
        o.shown=on;
        int n=o.target<0?on:o.target;
        switch(o.field){
            case CameraHigh:camera::g_type.store(n);break;
            case Grind:ride_rates::grind=n;ride_rates::changed=true;break;
            case Foot:camera::g_goofy.store(n);break;
            case Gravity:case Flip: ride_rates::values[o.field-Gravity]=n;ride_rates::changed=true;break;
            case Difficulty:rideprefs::difficulty=n;rideprefs::dirty=true;break;
            case Style:rideprefs::style=n;rideprefs::dirty=true;break;
            case Air:rideprefs::air_toggle(nullptr,n);break;
            case Smooth:rideclip::smoothing=n!=0;break;
            case Icons:rideprefs::icons=n;break;
        }
    };
    for(auto& o:options)consume(o);
    for(auto& o:fine)consume(o);
    for(int i=0;i<Fields;++i){
        int n=value(i);
        if(n==saved[i])continue;
        static ULONGLONG retry[Fields]{};
        if(retry[i] && GetTickCount64()<retry[i])continue;
        const std::wstring text=i==CameraHigh ? (n?L"high":L"low") : std::to_wstring(n);
        if(WritePrivateProfileStringW(i==CameraHigh?L"skate":L"Ride",keys[i],text.c_str(),p.ini_path.c_str())){
            saved[i]=n;
            retry[i]=0;
        } else {
            retry[i]=GetTickCount64()+5000;
            LOGW("Could not persist Ride setting %d",i);
        }
    }
    if(!p.menu || !p.settings_page || !GetModuleHandleW(L"vise-menu.asi"))return;
    if(auto* api=advanced(p.menu)){
        for(auto& o:fine)if(o.handle && o.shown!=value(o.field)){
            o.shown=value(o.field);
            if(o.field==Gravity || o.field==Flip)api->set_float(o.handle,.1f*o.shown);
            else api->set_list_index(o.handle,o.shown);
        }
    }
        for(auto& o:options)if(o.handle && o.shown!=state(o)){
            o.shown=state(o);
            p.menu->set_toggle_state(o.handle,o.shown);
        }
}
}
