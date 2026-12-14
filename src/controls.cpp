// vise-skate: GTA control suppression while skating. See controls.hpp and code/brain/world/skate/PORT.md section 10.

#include "controls.hpp"

#include "board.hpp"  // board::game_image(): the 1.0.2.1 image base (size + timestamp checked)
#include "controls_table.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <vector>

namespace controls {
namespace {

constexpr uint64_t DISABLE_CONTROL_ACTION = 0xF863094301664992ull;  // i32 pad, u32 action hash, b [vrf, scr]
constexpr int32_t kPad0 = 0;

// Kept enabled by default: the pause menu and every frontend / menu / cursor action (so pausing and the game's menus
// work while skating), and vehicle actions (skating stops in a vehicle, so they can't fire; saves ~130 calls a tick).
constexpr const char* kDefaultKeep =
    "INPUT_FRONTEND_,INPUT_GAME_MENU_,INPUT_CURSOR_,INPUT_CELLPHONE_CANCEL,INPUT_VEH_,INPUT_VEHICLE_";
// 2026-12-09: INPUT_CELLPHONE_* is no longer kept (only CANCEL, so an open phone can still be closed): d-pad up held for
// Skate's go-to-marker reached the phone (scan app shortcut) and left it stuck after skating stopped.

// Uncracked ids are disabled only in the on-foot block of the table (ids 0..153: every named id there is on-foot
// gameplay: camera, look, move, sprint, jump, weapons, wheels, phone, context). Elsewhere an unnamed id may be a
// frontend / pause variant, so it stays enabled.
constexpr size_t kOnFootEnd = 154;

struct State {
    const vise_host_api_v1* host = nullptr;
    bool enabled = true;
    std::string mode = "all";
    std::vector<uint32_t> set;
    std::vector<std::string> set_names;  // parallel to set: name or "0x........"
    std::vector<bool> menu_family;       // parallel to set: INPUT_GAME_MENU_* / INPUT_FRONTEND_* (0.5.0)
    std::vector<bool> look_family;       // parallel to set: INPUT_LOOK_* (2026-12-10 gun aim: GTA's camera turns)
    bool look_passthrough = false;
    std::vector<uint32_t> phone_set;     // Phone launch shortcuts only
    std::vector<uint32_t> wheel_set;     // 2026-12-09 cardstyle2: the wheels (weapon / item / character / emote / radial)
    bool wheel_logged = false;
    bool menu_passthrough = false;
    uint64_t calls = 0, qpc_sum = 0;
    uint32_t ticks = 0;
    ULONGLONG next_cost_log = 0;
    ULONGLONG next_fail_log = 0;
    bool first = true;
    LARGE_INTEGER freq{};
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] controls: ") + buf);
}

constexpr uint32_t joaat(const char* p) noexcept {
    uint32_t h = 0;
    for (; *p; ++p) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        h += static_cast<uint8_t>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}
static_assert(joaat("INPUT_ENTER") == 0xCEFD9220u, "control hashes are joaat of INPUT_* names");

std::string ini_str(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[4096] = {};
    GetPrivateProfileStringW(L"skate", key, def, buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    return out;
}

std::vector<std::string> split(const std::string& v) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : v + ",") {
        if (c == ',') {
            while (!cur.empty() && (cur.back() == ' ' || cur.back() == '\t')) cur.pop_back();
            size_t b = 0;
            while (b < cur.size() && (cur[b] == ' ' || cur[b] == '\t')) ++b;
            if (b < cur.size()) out.push_back(cur.substr(b));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    return out;
}

bool kept(const char* name, const std::vector<std::string>& keep) {
    if (!name) return false;
    for (const auto& k : keep) {
        if (!k.empty() && k.back() == '_' ? std::strncmp(name, k.c_str(), k.size()) == 0 : k == name) return true;
    }
    return false;
}

bool seh_copy(void* dst, const void* src, size_t n) noexcept {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The embedded table is 1.0.2.1's; check it against the running image (guarded read of .rdata, u32 hashes only).
bool table_matches(const char*& why) {
    const uintptr_t base = board::game_image();
    if (!base) return why = "no 1.0.2.1 game image in the process", false;
    const uintptr_t a = base + kActionTableRva;
    MEMORY_BASIC_INFORMATION mbi{};
    constexpr size_t n = sizeof(uint32_t) * std::size(kActionTable);
    if (!VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || a + n > reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize)
        return why = "action table not readable", false;
    static uint32_t live[std::size(kActionTable)];
    if (!seh_copy(live, reinterpret_cast<const void*>(a), n)) return why = "action table read faulted", false;
    for (size_t i = 0; i < std::size(kActionTable); ++i)
        if (live[i] != kActionTable[i].hash) return why = "action table differs from the embedded one", false;
    return true;
}

void add(uint32_t h, const std::string& name) {
    State& s = S();
    if(h==joaat("INPUT_CELLPHONE_CANCEL") || h==joaat("INPUT_FRONTEND_CANCEL") ||
       h==joaat("INPUT_GAME_MENU_CANCEL"))return;
    if (std::find(s.set.begin(), s.set.end(), h) != s.set.end()) return;
    s.set.push_back(h);
    s.set_names.push_back(name);
    s.menu_family.push_back(name.rfind("INPUT_GAME_MENU_", 0) == 0 || name.rfind("INPUT_FRONTEND_", 0) == 0);
    s.look_family.push_back(name.rfind("INPUT_LOOK_", 0) == 0 || name == "INPUT_AIM" ||
                            name == "INPUT_AIM_IN_AIR");  // 2026-12-10 GTA reticle (forced aim)
}

std::string hex(uint32_t h) {
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08X", h);
    return b;
}

void log_set() {
    State& s = S();
    logf(VISE_LOG_INFO, "final suppressed set (%s mode): %zu actions, DISABLE_CONTROL_ACTION(0, hash, 1) each tick while "
                        "skating", s.mode.c_str(), s.set.size());
    std::string line;
    size_t first = 0;
    for (size_t i = 0; i < s.set_names.size(); ++i) {
        if (!line.empty()) line += ' ';
        line += s.set_names[i];
        if (line.size() > 700 || i + 1 == s.set_names.size()) {
            logf(VISE_LOG_INFO, "set [%zu..%zu]: %s", first, i, line.c_str());
            line.clear();
            first = i + 1;
        }
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    QueryPerformanceFrequency(&s.freq);
    s.enabled = ini_str(ini, L"suppress_controls", L"1") != "0";
    s.mode = ini_str(ini, L"controls_mode", L"all");
    std::string keep_s = ini_str(ini, L"controls_keep", L"");
    if (keep_s.empty()) keep_s = kDefaultKeep;
    const std::vector<std::string> keep = split(keep_s);
    // Only the open shortcut and Up aliases. Never mask Back or Cancel.
    s.phone_set={joaat("INPUT_PHONE"),joaat("INPUT_SCRIPT_PAD_UP"),
                 joaat("INPUT_FRONTEND_UP"),joaat("INPUT_FRONTEND_NAV_UP"),
                 joaat("INPUT_GAME_MENU_UP"),joaat("INPUT_GAME_MENU_UP_ALT")};
    {  // 2026-12-09 cardstyle2: every action whose name has WHEEL, QUICK_SELECT or RADIAL_MENU, + next / prev weapon
        std::string names;
        for (const ActionId& a : kActionTable) {
            if (!a.name) continue;
            const std::string n = a.name;
            if (n.find("WHEEL") != std::string::npos || n.find("QUICK_SELECT") != std::string::npos ||
                n.find("RADIAL_MENU") != std::string::npos || n == "INPUT_SELECT_NEXT_WEAPON" ||
                n == "INPUT_SELECT_PREV_WEAPON") {
                s.wheel_set.push_back(a.hash);
                if (!names.empty()) names += ' ';
                names += n;
            }
        }
        logf(VISE_LOG_INFO, "wheel set (kept shut while the board is out, also during a bail handoff): %zu actions: %s",
             s.wheel_set.size(), names.c_str());
    }
    if (s.mode == "all") {
        const char* why = "";
        if (table_matches(why)) {
            size_t unnamed = 0, keep_n = 0;
            for (size_t i = 0; i < std::size(kActionTable); ++i) {
                const ActionId& a = kActionTable[i];
                if (!a.name && i >= kOnFootEnd) {
                    ++unnamed;
                    continue;
                }
                if (kept(a.name, keep)) {
                    ++keep_n;
                    continue;
                }
                add(a.hash, a.name ? std::string(a.name) : hex(a.hash));
            }
            logf(VISE_LOG_INFO, "game action table at image+0x%X matches the embedded 1.0.2.1 table (%zu ids): %zu kept "
                                "enabled by controls_keep, %zu uncracked ids outside the on-foot block left enabled",
                 kActionTableRva, std::size(kActionTable), keep_n, unnamed);
        } else {
            logf(VISE_LOG_WARN, "controls_mode=all unavailable (%s): falling back to the controls= list", why);
            s.mode = "list (fallback)";
        }
    }
    // The ini list is always added (list mode: it is the whole set). Look is always in: the right stick is Skate's.
    std::string list = ini_str(ini, L"controls", L"INPUT_MOVE_LR,INPUT_MOVE_UD,INPUT_SPRINT,INPUT_JUMP");
    list += ",INPUT_LOOK_LR,INPUT_LOOK_UD";
    for (const auto& n : split(list)) {
        const bool is_hex = n.size() > 2 && n[0] == '0' && (n[1] == 'x' || n[1] == 'X');
        const uint32_t h = is_hex ? static_cast<uint32_t>(std::strtoul(n.c_str(), nullptr, 16)) : joaat(n.c_str());
        bool in_table = false;
        for (const ActionId& a : kActionTable) in_table |= a.hash == h;
        if (!in_table) logf(VISE_LOG_WARN, "controls= entry %s (0x%08X) is not in the game's action table", n.c_str(), h);
        add(h, n);
    }
    if (!s.enabled) {
        logf(VISE_LOG_INFO, "off (suppress_controls=0)");
        return;
    }
    log_set();
}

// Neutralize the next frame before the physical marker press. GTA's
// frontend actions and the gameplay phone shortcut use different groups.
void phone_value(uint32_t action,float value,int group){
    vise::NativeCall c;
    c.push_i32(group);c.push_u32(action);c.push_f32(value);
    vise::Host(S().host).invoke_native(0x045C4FA1175DA798ull,c);
}
void cancel_phone() {
    if (!S().host) return;
    for(int group : {kPad0,2}) phone_value(joaat("INPUT_CELLPHONE_CANCEL"),1.f,group);
}
void suppress_phone() {
    State& s = S();
    if (!s.enabled || !s.host) return;
    vise::Host h(s.host);
    for (uint32_t a : s.phone_set) {
        for(int group : {kPad0,1,2}){
            phone_value(a,0.f,group);
            vise::NativeCall c;
            c.push_i32(group);
            c.push_u32(a);
            c.push_bool(true);
            h.invoke_native(DISABLE_CONTROL_ACTION, c);
        }
    }
}

// 2026-12-09 cardstyle2: only the wheel actions (tick; while the board is out). Not tied to suppress_controls.
void suppress_wheel() {
    State& s = S();
    if (!s.host) return;
    vise::Host h(s.host);
    uint32_t failed = 0;
    for (uint32_t a : s.wheel_set) {
        vise::NativeCall c;
        c.push_i32(kPad0);
        c.push_u32(a);
        c.push_bool(true);
        if (h.invoke_native(DISABLE_CONTROL_ACTION, c) != VISE_OK) ++failed;
    }
    if (!s.wheel_logged) {
        s.wheel_logged = true;
        logf(VISE_LOG_INFO, "first wheel suppression: %zu actions, %u calls failed", s.wheel_set.size(), failed);
    }
}

void suppress() {
    State& s = S();
    if (!s.enabled || !s.host || s.set.empty()) return;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    vise::Host h(s.host);
    uint32_t failed = 0;
    vise_status_t last = VISE_OK;
    for (size_t i = 0; i < s.set.size(); ++i) {
        if (s.menu_passthrough && s.menu_family[i]) continue;  // skate list menu open: let it be driven
        if (s.look_passthrough && s.look_family[i]) continue;  // 2026-12-10 gun aim: right stick turns GTA's camera
        const uint32_t a = s.set[i];
        vise::NativeCall c;
        c.push_i32(kPad0);
        c.push_u32(a);
        c.push_bool(true);
        const vise_status_t st = h.invoke_native(DISABLE_CONTROL_ACTION, c);
        if (st != VISE_OK) ++failed, last = st;
    }
    QueryPerformanceCounter(&t1);
    s.qpc_sum += static_cast<uint64_t>(t1.QuadPart - t0.QuadPart);
    s.calls += s.set.size();
    ++s.ticks;
    const ULONGLONG now = GetTickCount64();
    // 2026-12-09 audit: throttled (it logged every tick while the host refused the native).
    if (failed && now >= s.next_fail_log) {
        s.next_fail_log = now + 30000;
        logf(VISE_LOG_WARN, "%u of %zu DISABLE_CONTROL_ACTION calls failed (%s; repeats logged every 30 s)", failed,
             s.set.size(), vise_status_name(last));
    }
    if (s.first || now >= s.next_cost_log) {
        const double us = s.freq.QuadPart ? 1e6 * static_cast<double>(s.qpc_sum) / static_cast<double>(s.freq.QuadPart) : 0;
        logf(VISE_LOG_INFO, "%s: %zu actions disabled per tick, %.1f us per tick on average over %u ticks",
             s.first ? "first suppression" : "cost", s.set.size(), s.ticks ? us / s.ticks : 0.0, s.ticks);
        s.first = false;
        s.next_cost_log = now + 30000;
        s.qpc_sum = 0;
        s.ticks = 0;
    }
}

std::size_t count() { return S().set.size(); }

void set_menu_passthrough(bool on) {
    State& s = S();
    if (s.menu_passthrough == on) return;
    s.menu_passthrough = on;
    size_t n = 0;
    for (bool f : s.menu_family) n += f ? 1u : 0u;
    logf(VISE_LOG_INFO, "menu passthrough %s: %zu INPUT_GAME_MENU_* / INPUT_FRONTEND_* entries in the set %s", on ? "ON" : "off",
         n, on ? "left enabled while the skate menu is open" : "suppressed again");
}

}  // namespace controls

namespace controls {
// 2026-12-10 (user): gun aim; INPUT_LOOK_* (right stick turns GTA's camera) and INPUT_AIM / _AIM_IN_AIR (forced:
// GTA's reticle) left enabled. Tick only.
void set_look_passthrough(bool on) { S().look_passthrough = on; }
}  // namespace controls
