// vise-skate: placed ramps, the pure parts (2026-12-09 ramps): ramps.json text <-> placements, and the placement /
// footprint maths. No natives, no Windows calls: ramps.cpp uses it, and a host-side test compiles it alone
// (code/brain/world/skate/notes/2026-12-09-ramps.md "Static checks"). PORT.md section 42; ramps.json:
// code/brain/world/skate/COLLISION.md 3.8.
//
// ramps.json (<plugin dir>\skate\ramps.json):
//   {"version": 1, "model": "<selected id>", "ramps": [{"model": "<id>", "x": .., "y": .., "z": .., "heading_deg": ..}]}
// x, y, z = the entity origin (model 0, 0, 0) in world metres; heading_deg = the entity heading (GTA: model +y points
// to (-sin h, cos h), model +x to (cos h, sin h)).
// 2026-12-09 forge: version 2 adds two optional top-level strings, "layout" (the layout slot the set was saved to /
// loaded from, "" = edited in place) and "saved" (local time of the write). This reader takes version 1 files as they
// are (missing = ""), and a version 1 reader ignores the new keys: old and new files read both ways. The park
// editor's layout files (skate\layouts\layout<N>.json) use the same text.
// 2026-12-09 forge2: entries may carry "pitch_deg" / "roll_deg" (written only when not 0; missing = 0): the park
// editor tilts pieces (SET_ENTITY_ROTATION order 2). A reader without them keeps the heading only.
#pragma once

#include "mini_json.hpp"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace ramps_store {

struct Entry {
    std::string model;
    float x = 0, y = 0, z = 0;
    float heading_deg = 0;
    float pitch_deg = 0, roll_deg = 0;
    float scale = 1.0f;  // 2026-12-09 forge2 (optional keys)
};

struct File {
    std::string selected;
    std::string layout;  // v2 (2026-12-09 forge), optional
    std::string saved;   // v2, optional
    std::vector<Entry> ramps;
};

inline std::string to_json(const File& f) {
    std::string out = "{\n  \"version\": 2,\n  \"model\": \"" + f.selected + "\",\n  \"layout\": \"" + f.layout +
                      "\",\n  \"saved\": \"" + f.saved + "\",\n  \"ramps\": [";
    char b[256];
    for (size_t i = 0; i < f.ramps.size(); ++i) {
        const Entry& e = f.ramps[i];
        std::snprintf(b, sizeof(b), "%s\n    {\"model\": \"%s\", \"x\": %.4f, \"y\": %.4f, \"z\": %.4f, \"heading_deg\": %.3f",
                      i ? "," : "", e.model.c_str(), e.x, e.y, e.z, e.heading_deg);
        out += b;
        if (e.scale != 1.0f) {
            std::snprintf(b, sizeof(b), ", \"scale\": %.3f", e.scale);
            out += b;
        }
        if (e.pitch_deg != 0.0f || e.roll_deg != 0.0f) {  // 2026-12-09 forge2
            std::snprintf(b, sizeof(b), ", \"pitch_deg\": %.3f, \"roll_deg\": %.3f", e.pitch_deg, e.roll_deg);
            out += b;
        }
        out += "}";
    }
    out += f.ramps.empty() ? "]\n}\n" : "\n  ]\n}\n";
    return out;
}

// Parses ramps.json. Entries without a model or with non-finite numbers are skipped (counted in `skipped`).
inline bool from_json(const std::string& text, File& f, std::string& err, int& skipped) {
    f = File{};
    skipped = 0;
    mini_json::Value v;
    mini_json::Parser p(text);
    if (!p.parse(v, err)) return false;
    if (v.kind != mini_json::Value::Object) return err = "top level is not an object", false;
    f.selected = v.str_or("model", "");
    f.layout = v.str_or("layout", "");  // v2
    f.saved = v.str_or("saved", "");    // v2
    if (const mini_json::Value* arr = v.get("ramps"); arr && arr->kind == mini_json::Value::Array) {
        for (const mini_json::Value& r : arr->arr) {
            Entry e;
            e.model = r.str_or("model", "");
            e.x = static_cast<float>(r.num_or("x", NAN));
            e.y = static_cast<float>(r.num_or("y", NAN));
            e.z = static_cast<float>(r.num_or("z", NAN));
            e.heading_deg = static_cast<float>(r.num_or("heading_deg", 0.0));
            e.scale = static_cast<float>(r.num_or("scale", 1.0));
            if (!(e.scale >= .25f && std::isfinite(e.scale))) e.scale = 1.f;
            e.pitch_deg = static_cast<float>(r.num_or("pitch_deg", 0.0));  // 2026-12-09 forge2
            e.roll_deg = static_cast<float>(r.num_or("roll_deg", 0.0));
            if (!std::isfinite(e.pitch_deg + e.roll_deg)) e.pitch_deg = e.roll_deg = 0;
            if (e.model.empty() || !std::isfinite(e.x + e.y + e.z + e.heading_deg)) {
                ++skipped;
                continue;
            }
            f.ramps.push_back(e);
        }
    }
    return true;
}

// ---- maths ----
constexpr float kPi = 3.14159265358979f;

// World images of the model x / y axes for an entity heading h (radians, GTA convention).
inline void axes_xy(float h, float ax[2], float ay[2]) {
    ax[0] = std::cos(h), ax[1] = std::sin(h);
    ay[0] = -std::sin(h), ay[1] = std::cos(h);
}

// Entity heading that turns the model's forward axis (fwd_axis 0 x / 1 y, sign +-1) into the player's facing h.
inline float heading_for(int fwd_axis, int fwd_sign, float h) {
    float H = fwd_axis == 1 ? (fwd_sign > 0 ? h : h + kPi) : (fwd_sign > 0 ? h + kPi * 0.5f : h - kPi * 0.5f);
    while (H > kPi) H -= 2 * kPi;
    while (H <= -kPi) H += 2 * kPi;
    return H;
}

// Entity origin (x, y) so that the model's near end (along its forward axis) lies `dist` in front of (px, py) along
// the facing h and the model is centred on that line. lo / hi = the model bbox.
inline void place_origin(int fwd_axis, int fwd_sign, const float lo[3], const float hi[3], float px, float py, float h,
                         float dist, float& ox, float& oy, float& H) {
    H = heading_for(fwd_axis, fwd_sign, h);
    float ax[2], ay[2];
    axes_xy(H, ax, ay);
    const float fx = -std::sin(h), fy = std::cos(h);
    const int o = 1 - fwd_axis;
    const float near_f = fwd_sign > 0 ? lo[fwd_axis] : -hi[fwd_axis];  // forward coordinate of the near end
    const float c_o = (lo[o] + hi[o]) * 0.5f;                            // centre across
    const float* wo = o == 0 ? ax : ay;                                  // world image of the across axis
    ox = px + fx * (dist - near_f) - wo[0] * c_o;
    oy = py + fy * (dist - near_f) - wo[1] * c_o;
}

// A rotation about the model's bbox centre (plan): the origin moves so the centre stays put.
inline void rotate_about_centre(const float lo[3], const float hi[3], float& ox, float& oy, float& H, float dh) {
    float ax[2], ay[2];
    axes_xy(H, ax, ay);
    const float cx = (lo[0] + hi[0]) * 0.5f, cy = (lo[1] + hi[1]) * 0.5f;
    const float wx = ox + ax[0] * cx + ay[0] * cy, wy = oy + ax[1] * cx + ay[1] * cy;  // centre in the world
    H += dh;
    while (H > kPi) H -= 2 * kPi;
    while (H <= -kPi) H += 2 * kPi;
    axes_xy(H, ax, ay);
    ox = wx - (ax[0] * cx + ay[0] * cy);
    oy = wy - (ax[1] * cx + ay[1] * cy);
}

}  // namespace ramps_store

// One welded riding strip instead of competing render-detail and support faces.
// Coordinates are local metres along the centre of each measured deck.
namespace ride_surface {
// Budget for a view from beyond the far lip, with headroom for a chase camera.
inline float reach(const float* lo,const float* hi,float scale){
    float ext[3];
    for(int j=0;j<3;++j)ext[j]=std::fmax(std::fabs(lo[j]),std::fabs(hi[j]));
    return std::hypot(ext[0],ext[1],ext[2])*scale;
}
inline int draw_distance(float radius){
    return int(std::ceil(std::fmin(65535.f,500.f+6.f*radius)));
}
struct Point { float y,z; };
inline constexpr Point big[]={{-2.659f,0},{-.994f,.492f},{.46f,1.011f},{1.84f,1.594f},
    {3.153f,2.234f},{4.403f,2.918f},{5.596f,3.64f},{6.739f,4.39f},
    {7.836f,5.16f},{8.893f,5.94f},{9.915f,6.721f},{10.902f,7.49f}};
inline constexpr Point kickerProfile[]={{-2.5f,0},{2.441f,.874f}};
inline constexpr Point twenty[]={{-2.5f,0},{2.205f,1.712f}};
inline constexpr Point thirty[]={{-2.82f,0},{1.51f,2.5f}};
struct Profile {
    const Point* points;
    int n;
    float slope(int i) const {
        const auto a=points[i?i-1:0],b=points[i+1<n?i+1:i];
        return (b.z-a.z)/(b.y-a.y);
    }
    float height(float y) const {
        int i=0;
        while(i+2<n && y>points[i+1].y) ++i;
        const auto a=points[i],b=points[i+1];
        const float h=b.y-a.y,u=(y-a.y)/h;
        return a.z+(b.z-a.z)*u*u*(3-2*u)+h*u*(1-u)*((1-u)*slope(i)-u*slope(i+1));
    }
    template<class Emit> void strips(float scale,bool grounded,Emit emit) const {
        // Keep the rounded runout short in world space, even on a 4x ramp.
        const float start=points[0].y;
        const float radius=grounded && scale<10000.f?std::fmin(.42f,.75f/scale):0.f;
        Point prev{start-radius,0};
        auto add=[&](Point q){emit(prev,q);prev=q;};
        if(grounded){
            const float end=start+radius;
            for(int j=1;j<=16;++j){
                const float t=j/16.f;
                add({start-radius+2*radius*t,height(end)*t*t});
            }
        }
        for(int i=1;i<n;++i){
            const float y0=prev.y,y1=points[i].y;
            const int steps=int(std::fmin(64.f,std::ceil((y1-y0)*scale/1.25f)))+(n>2?3:0);
            for(int j=1;j<steps;++j){
                const float y=y0+(y1-y0)*j/steps;
                add({y,height(y)});
            }
            add(points[i]);
        }
    }
};
inline Profile profile(const char* name){
    const std::string id(name);
    if(id=="mega")return {big,12};
    if(id=="kicker")return {kickerProfile,2};
    if(id=="ramp20")return {twenty,2};
    if(id=="ramp30")return {thirty,2};
    return {};
}
}
