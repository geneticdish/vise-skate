// vise-skate: exact collision shapes for cars and dynamic props (2026-12-09 entity bounds). See entity_bounds.hpp.
//
// Object enumeration natives (layouts from the story scripts, Shared.cs func_246FCC / 0x73A92201.cs 5819, the same
// sequence world_rails.cpp props_scan uses; [static], first run in game by this module):
//   CREATE_ITEMSET 0xCCDFF9A55E50E9F7 (i32 1 -> u64 set), IS_ITEMSET_VALID 0xAC10A3892CF89A2E (u64 -> b),
//   _GET_ENTITIES_NEAR_POINT 0xF9ACE1E1A64A83B4 (v3, f32 radius, u64 set, i32 type 3 -> i32 count),
//   GET_INDEXED_ITEM_IN_ITEMSET 0xF05489EDD8A5D1D3 (i32 index, u64 set -> u64 item),
//   _DOES_ITEM_HAVE_VALID_BASE 0x36387E8742391C9B (u64 -> b), _GET_ENTITY_FROM_ITEM 0x2B1050F111FB3F50 (u64 -> h),
//   DOES_ENTITY_EXIST 0xD1F0E9882BD42914, GET_ENTITY_MODEL 0x6DEF2C9A2589560C (h -> u64 key),
//   DESTROY_ITEMSET 0xEFAB646D8ED43960 (u64 ->).
// Runtime template folder: dynamic.rs `Templates::new(world_cache)` -> `world_cache.with_extension("prop-models")`,
// files `{model:08x}.svwc` (model = SvDynamicBody.model_hash, the low 32 bits of the key); a model the runtime has
// tried once without a file stays a box for the session (models.insert(None)), so files are copied at plugin start,
// before the first body is sent; world_dynamic sends model 0 (box) for a model whose file was not in place.

#include "entity_bounds.hpp"
#include "mover_core.hpp"  // 2026-12-10 (user): mover / fixed tiers by model name

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <tuple>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ebounds {
namespace {

namespace nh {
constexpr uint64_t CREATE_ITEMSET = 0xCCDFF9A55E50E9F7ull;
constexpr uint64_t IS_ITEMSET_VALID = 0xAC10A3892CF89A2Eull;
constexpr uint64_t GET_ENTITIES_NEAR_POINT = 0xF9ACE1E1A64A83B4ull;
constexpr uint64_t GET_INDEXED_ITEM_IN_ITEMSET = 0xF05489EDD8A5D1D3ull;
constexpr uint64_t DOES_ITEM_HAVE_VALID_BASE = 0x36387E8742391C9Bull;
constexpr uint64_t GET_ENTITY_FROM_ITEM = 0x2B1050F111FB3F50ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t DESTROY_ITEMSET = 0xEFAB646D8ED43960ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;  // 2026-12-09 dynobj: candidate positions
}  // namespace nh

struct Entry {  // one index.tsv row
    std::string name;
    uint8_t cls = kObject;
    uint32_t tris_before = 0, tris = 0, rails = 0;
    float lo[3] = {}, hi[3] = {};
    bool copied = false;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::wstring dir, rt_dir;
    std::unordered_map<uint64_t, Entry> index;
    std::unordered_map<uint64_t, Model> models;     // loaded
    std::unordered_set<uint64_t> failed;            // listed but unreadable
    std::unordered_set<uint64_t> wanted;            // already in wanted.txt
    std::unordered_set<uint64_t> dims_logged;
    std::unordered_set<uint64_t> marked;                 // 2026-12-09 dynobj: marked.tsv
    std::unordered_map<uint64_t, std::string> names;     // 2026-12-09 dynobj: names.tsv (generator)
    std::vector<std::string> mover_pats, fixed_pats;     // 2026-12-10 (user): dyn_mover_patterns / dyn_fixed_patterns
    std::unordered_map<uint64_t, unsigned char> tiers;   // 2026-12-10 (user): tier per model key (cached)
    int loads_left = 0;
    uint32_t copied = 0, copy_failed = 0, collisions = 0, loads = 0, load_us_max = 0;
    uint32_t scans = 0, scan_failed = 0, scan_seen = 0;
    LARGE_INTEGER freq{};
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[900];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] bounds: ") + buf);
}
#define BLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define BLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    w.resize(wcslen(w.c_str()));
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    s.resize(strlen(s.c_str()));
    return s;
}
std::string ini_str(const std::wstring& path, const char* key, const char* def) {
    std::vector<wchar_t> buf(4096, 0);
    GetPrivateProfileStringW(L"skate", widen(key).c_str(), widen(def).c_str(), buf.data(),
                             static_cast<DWORD>(buf.size()), path.c_str());
    return narrow(buf.data());
}
double ini_num(const std::wstring& path, const char* key, double def) {
    const std::string v = ini_str(path, key, "");
    if (v.empty()) return def;
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    return end == v.c_str() ? def : d;
}
std::wstring resolve(const std::wstring& bin, const std::string& p) {
    if (p.empty()) return {};
    const std::wstring w = widen(p);
    const bool absolute = (w.size() > 1 && w[1] == L':') || (w.size() > 1 && w[0] == L'\\' && w[1] == L'\\');
    return absolute ? w : bin + L"\\" + w;
}
// Rust Path::with_extension: replace the file name's extension (after its last '.', not a leading one).
std::wstring with_extension(const std::wstring& path, const wchar_t* ext) {
    const size_t slash = path.find_last_of(L"\\/");
    const size_t name = slash == std::wstring::npos ? 0 : slash + 1;
    const size_t dot = path.find_last_of(L'.');
    const bool has = dot != std::wstring::npos && dot > name;
    return (has ? path.substr(0, dot) : path) + L"." + ext;
}
bool file_info(const std::wstring& p, WIN32_FILE_ATTRIBUTE_DATA& d) {
    return GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d) && !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}
std::wstring key_name(uint64_t key, const wchar_t* ext) {
    wchar_t b[64];
    std::swprintf(b, 64, L"%016llX.%s", static_cast<unsigned long long>(key), ext);
    return b;
}

void read_index() {
    State& s = S();
    std::ifstream f(s.dir + L"\\index.tsv");
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> c;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, '\t')) c.push_back(cell);
        if (c.size() < 14) continue;
        const uint64_t key = std::strtoull(c[0].c_str(), nullptr, 16);
        if (!key) continue;
        Entry e;
        e.name = c[2];
        e.cls = c[3] == "vehicle" ? kVehicle : c[3] == "prop" ? kProp : kObject;
        e.tris_before = static_cast<uint32_t>(std::strtoul(c[4].c_str(), nullptr, 10));
        e.tris = static_cast<uint32_t>(std::strtoul(c[5].c_str(), nullptr, 10));
        e.rails = static_cast<uint32_t>(std::strtoul(c[7].c_str(), nullptr, 10));
        for (int k = 0; k < 3; ++k) e.lo[k] = std::strtof(c[8 + k].c_str(), nullptr), e.hi[k] = std::strtof(c[11 + k].c_str(), nullptr);
        s.index[key] = e;
    }
}

// Copies <key64>.svwc -> <rt_dir>\<low32>.svwc when missing or different (size / older). File I/O only.
void copy_templates() {
    State& s = S();
    if (s.rt_dir.empty()) return;
    CreateDirectoryW(s.rt_dir.c_str(), nullptr);
    std::unordered_map<uint32_t, int> lows;
    for (const auto& kv : s.index) ++lows[static_cast<uint32_t>(kv.first)];
    uint32_t same = 0;
    for (auto& kv : s.index) {
        const uint32_t low = static_cast<uint32_t>(kv.first);
        if (lows[low] > 1) {
            ++s.collisions;
            BLOGW("model %016llX (%s): low 32 bits %08x shared with another template; not copied (box)",
                  static_cast<unsigned long long>(kv.first), kv.second.name.c_str(), low);
            continue;
        }
        const std::wstring src = s.dir + L"\\" + key_name(kv.first, L"svwc");
        wchar_t lowname[32];
        std::swprintf(lowname, 32, L"%08x.svwc", low);
        const std::wstring dst = s.rt_dir + L"\\" + lowname;
        WIN32_FILE_ATTRIBUTE_DATA a{}, b{};
        if (!file_info(src, a)) {
            ++s.copy_failed;
            continue;
        }
        if (file_info(dst, b) && a.nFileSizeLow == b.nFileSizeLow && a.nFileSizeHigh == b.nFileSizeHigh &&
            CompareFileTime(&a.ftLastWriteTime, &b.ftLastWriteTime) <= 0) {
            kv.second.copied = true;
            ++same;
            continue;
        }
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            kv.second.copied = true;
            ++s.copied;
        } else {
            ++s.copy_failed;
            BLOGW("copy %s -> %s failed (error %lu)", narrow(src).c_str(), narrow(dst).c_str(), GetLastError());
        }
    }
    BLOGI("runtime templates %s: %u copied, %u already current, %u failed, %u low-32 collisions skipped",
          narrow(s.rt_dir).c_str(), s.copied, same, s.copy_failed, s.collisions);
}

bool read_file(const std::wstring& p, std::vector<char>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n <= 0 || n > (8 << 20)) return false;
    out.resize(static_cast<size_t>(n));
    f.seekg(0);
    f.read(out.data(), n);
    return static_cast<bool>(f);
}

// SVWC v2 (raw): "SVWC", u32 2, f32 tile, u32 tiles, u32 records, tiles x (i32, i32, u32 first, u32 count), records
// (9 f32 + u8 material + 3 pad). v3 (zstd) files are left to the runtime (no view / no rails check here).
bool parse_svwc(const std::vector<char>& b, std::vector<float>& tris) {
    auto u32 = [&](size_t o) {
        uint32_t v;
        std::memcpy(&v, b.data() + o, 4);
        return v;
    };
    if (b.size() < 20 || std::memcmp(b.data(), "SVWC", 4) != 0 || u32(4) != 2) return false;
    const uint32_t tiles = u32(12), records = u32(16);
    const size_t base = 20 + static_cast<size_t>(tiles) * 16;
    if (tiles > 4096 || records > 200000 || base + static_cast<size_t>(records) * 40 > b.size()) return false;
    std::set<std::vector<uint32_t>> seen;
    for (uint32_t i = 0; i < records; ++i) {
        float v[9];
        std::memcpy(v, b.data() + base + static_cast<size_t>(i) * 40, sizeof(v));
        bool ok = true;
        for (float x : v) ok = ok && std::isfinite(x) && std::fabs(x) < 1000.0f;
        if (!ok) return false;
        std::vector<uint32_t> k(9);
        std::memcpy(k.data(), v, sizeof(v));
        if (!seen.insert(k).second) continue;  // tile duplicates
        tris.insert(tris.end(), v, v + 9);
    }
    return !tris.empty();
}

void build_edges(Model& m) {
    std::map<std::pair<std::tuple<int, int, int>, std::tuple<int, int, int>>, int> seen;
    auto q = [](const float* p) {
        return std::tuple<int, int, int>(static_cast<int>(std::lround(p[0] * 200.0f)), static_cast<int>(std::lround(p[1] * 200.0f)),
                                         static_cast<int>(std::lround(p[2] * 200.0f)));
    };
    for (size_t t = 0; t + 9 <= m.tris.size(); t += 9) {
        for (int e = 0; e < 3; ++e) {
            const float* a = &m.tris[t + 3 * e];
            const float* b = &m.tris[t + 3 * ((e + 1) % 3)];
            auto ka = q(a), kb = q(b);
            if (kb < ka) std::swap(ka, kb);
            if (seen.emplace(std::make_pair(ka, kb), 1).second) m.edges.insert(m.edges.end(), {a[0], a[1], a[2], b[0], b[1], b[2]});
        }
    }
}

bool load(uint64_t key, const Entry& e) {
    State& s = S();
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    Model m;
    m.key = key;
    m.name = e.name;
    m.cls = e.cls;
    m.tris_before = e.tris_before;
    m.copied = e.copied;
    for (int k = 0; k < 3; ++k) m.lo[k] = e.lo[k], m.hi[k] = e.hi[k];
    std::vector<char> b;
    if (!read_file(s.dir + L"\\" + key_name(key, L"svwc"), b)) return false;
    const bool raw = parse_svwc(b, m.tris);
    if (raw) m.material = static_cast<uint8_t>(b[20 + static_cast<size_t>(*reinterpret_cast<const uint32_t*>(&b[12])) * 16 + 36]);
    m.n_tris = raw ? static_cast<uint32_t>(m.tris.size() / 9) : e.tris;
    if (raw) build_edges(m);
    std::ifstream rf(s.dir + L"\\" + key_name(key, L"rails"));
    std::string line;
    while (std::getline(rf, line)) {
        if (line.empty() || line[0] == '#') continue;
        Rail r{};
        if (sscanf_s(line.c_str(), "%f %f %f %f %f %f", &r.a[0], &r.a[1], &r.a[2], &r.b[0], &r.b[1], &r.b[2]) == 6)
            m.rails.push_back(r);
    }
    QueryPerformanceCounter(&t1);
    const uint32_t us = static_cast<uint32_t>((t1.QuadPart - t0.QuadPart) * 1000000 / (s.freq.QuadPart ? s.freq.QuadPart : 1));
    s.load_us_max = std::max(s.load_us_max, us);
    ++s.loads;
    BLOGI("model %016llX %s (%s): exact template, source cache\\bounds (fragment bound), %u -> %u triangles, %zu rails, "
          "%zu view edges, bbox (%.2f %.2f %.2f) (%.2f %.2f %.2f), runtime file %s, loaded in %u us",
          static_cast<unsigned long long>(key), m.name.c_str(), m.cls == kVehicle ? "vehicle" : m.cls == kProp ? "prop" : "object",
          m.tris_before, m.n_tris, m.rails.size(), m.edges.size() / 6, m.lo[0], m.lo[1], m.lo[2], m.hi[0], m.hi[1], m.hi[2],
          m.copied ? "in place" : "MISSING (box)", us);
    s.models.emplace(key, std::move(m));
    return true;
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            BLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    QueryPerformanceFrequency(&s.freq);
    Cfg& c = s.cfg;
    c.on = ini_num(ini, "bnd_on", 1) != 0;
    c.tri_budget = std::clamp(static_cast<int>(ini_num(ini, "bnd_tri_budget", 9000)), 0, 100000);
    c.props = ini_num(ini, "bnd_props", 1) != 0;
    c.scan_ms = std::clamp(static_cast<int>(ini_num(ini,"bnd_scan_ms",12)),0,100);
    c.props_radius = std::clamp(static_cast<float>(ini_num(ini, "bnd_props_radius", 25)), 5.0f, 80.0f);
    c.props_ms = std::clamp(static_cast<int>(ini_num(ini, "bnd_props_ms", 500)), 100, 10000);
    c.props_max = std::clamp(static_cast<int>(ini_num(ini, "bnd_props_max", 40)), 1, 128);
    c.objects_all = ini_num(ini, "bnd_objects_all", 0) != 0;
    {  // 2026-12-11 (user) experiment: every scanned object is a candidate, loaded near / ahead only
        const std::string pa = ini_str(ini, "bnd_props_all", "off");
        c.props_all = pa == "all" || pa == "1" ? 1 : pa == "cover" || pa == "2" ? 2 : 0;
        c.props_all_near = std::clamp(static_cast<float>(ini_num(ini, "bnd_props_all_near", 5)), 1.0f, 25.0f);
        c.props_all_ahead_s = std::clamp(static_cast<float>(ini_num(ini, "bnd_props_all_ahead_s", 1.5)), 0.0f, 5.0f);
        // 2026-12-11: off by default: tree shapes reach past the trunk (palm hit 2.5 m from its origin at ground level,
        // 374 N s; oak / pigeonplum contacts at 7-9 m) [log, combined test]
        c.props_all_trees = ini_num(ini, "bnd_props_all_trees", 0) != 0;
        // bnd_props_all_skip: comma / space separated; 16 hex digits (0x optional) = a model key, else a name part
        std::string tok;
        for (const char ch : ini_str(ini, "bnd_props_all_skip", "") + ",") {
            if (ch != ',' && ch != ' ' && ch != '\t') {
                tok += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                continue;
            }
            if (tok.empty()) continue;
            const std::string hex = tok.rfind("0x", 0) == 0 ? tok.substr(2) : tok;
            if (hex.size() == 16 && hex.find_first_not_of("0123456789abcdef") == std::string::npos)
                c.props_all_skip_keys.insert(std::strtoull(hex.c_str(), nullptr, 16));
            else
                c.props_all_skip_names.push_back(tok);
            tok.clear();
        }
        if (c.props_all)
            BLOGI("config bnd_props_all=%s: every scanned object without a rule of its own loads within %.1f m or ahead "
                  "(speed x %.1f s, max 30 m); shape memory > template, else no collision; never veg_* except veg_tree_* "
                  "(bushes, hedges, pots, debris) or unnamed foliage (flag 0x80000), veg_tree_* %s, skip list %zu keys + %zu name parts; never attached, "
                  "collision-disabled or our own entities",
                  c.props_all == 1 ? "all" : "cover (archetype flag 0x10 / 0x3e, >= 0.3 m)", c.props_all_near,
                  c.props_all_ahead_s, c.props_all_trees ? "on" : "off", c.props_all_skip_keys.size(),
                  c.props_all_skip_names.size());
    }
    c.wanted = ini_num(ini, "bnd_wanted", 1) != 0;
    c.rails = ini_num(ini, "bnd_rails", 1) != 0;
    c.rails_ms = std::clamp(static_cast<int>(ini_num(ini, "bnd_rails_ms", 500)), 100, 10000);
    c.still_ms = std::clamp(static_cast<int>(ini_num(ini, "bnd_rails_still_ms", 1000)), 0, 30000);
    c.still_speed = std::clamp(static_cast<float>(ini_num(ini, "bnd_rails_still_speed", 0.15)), 0.01f, 5.0f);
    c.rails_radius = std::clamp(static_cast<float>(ini_num(ini, "bnd_rails_radius", 30)), 5.0f, 100.0f);
    c.rail_width = std::clamp(static_cast<float>(ini_num(ini, "bnd_rail_width", 0.05)), 0.01f, 0.5f);
    c.view = ini_num(ini, "bnd_view", 1) != 0;
    c.view_max_lines = std::clamp(static_cast<int>(ini_num(ini, "bnd_view_max_lines", 30000)), 0, 50000);
    c.mismatch_m = std::clamp(static_cast<float>(ini_num(ini, "bnd_mismatch_m", 0.3)), 0.0f, 100.0f);

    const size_t slash = ini.find_last_of(L"\\/");
    const std::wstring plugins = slash == std::wstring::npos ? L"." : ini.substr(0, slash);
    const size_t s2 = plugins.find_last_of(L"\\/");
    const std::wstring bin = s2 == std::wstring::npos ? plugins : plugins.substr(0, s2);
    // 2026-12-09 dynbounds fix: the shipped ini has the key with an EMPTY value ("bnd_dir="), and
    // GetPrivateProfileString only returns the default when the key is missing, so the folder was "" and every car
    // stayed a box ("no templates in :" in the log). An empty value now means the default folder.
    std::string bnd_dir = ini_str(ini, "bnd_dir", "");
    if (bnd_dir.find_first_not_of(" \t") == std::string::npos) bnd_dir = "plugins\\skate\\cache\\bounds";
    s.dir = resolve(bin, bnd_dir);
    // the runtime's template folder, from the same keys plugin_entry hands sv_create
    const std::wstring data_root = resolve(bin, ini_str(ini, "data_root", ""));
    std::wstring cache = resolve(bin, ini_str(ini, "world_cache", ""));
    if (cache.empty() && !data_root.empty()) cache = data_root + L"\\..\\gta6.svwc";
    s.rt_dir = cache.empty() ? std::wstring() : with_extension(cache, L"prop-models");

    {  // 2026-12-09 dynobj: user-marked models + the generator's model names (both optional)
        std::ifstream mf(s.dir + L"\\marked.tsv");
        std::string line;
        while (std::getline(mf, line))
            if (!line.empty() && line[0] != '#')
                if (const uint64_t k = std::strtoull(line.c_str(), nullptr, 16)) s.marked.insert(k);
        std::ifstream nf(s.dir + L"\\names.tsv");
        while (std::getline(nf, line)) {
            if (line.empty() || line[0] == '#') continue;
            const size_t tab = line.find('\t');
            if (tab == std::string::npos) continue;
            if (const uint64_t k = std::strtoull(line.c_str(), nullptr, 16)) s.names[k] = line.substr(tab + 1);
        }
        BLOGI("config dynobj: %zu models marked as solid (marked.tsv), %zu model names (names.tsv)", s.marked.size(),
              s.names.size());
    }
    // 2026-12-10 (user): bridges and their barriers move by themselves: tracked live, never knocked; fences / posts
    // never move: read once. Matched against the model name (index.tsv / names.tsv), case-insensitive substrings.
    const std::string mp = ini_str(ini, "dyn_mover_patterns", "prefab_am_bridge_,_bascule,barrier_bridge,drawbridge");
    const std::string fp = ini_str(ini, "dyn_fixed_patterns", "fence,post,bollard,railing,wall_");
    s.mover_pats = mover::parse_patterns(mp);
    s.fixed_pats = mover::parse_patterns(fp);
    BLOGI("config movers: mover models '%s' (re-read live, never knocked), fixed models '%s' (read once, never knocked)",
          mp.c_str(), fp.c_str());
    if (!c.on) {
        BLOGI("config: OFF (ini bnd_on=0): cars / props stay boxes");
        return;
    }
    read_index();
    {  // wanted.txt: keys already asked for
        std::ifstream f(s.dir + L"\\wanted.txt");
        std::string line;
        while (std::getline(f, line))
            if (!line.empty() && line[0] != '#') s.wanted.insert(std::strtoull(line.c_str(), nullptr, 16));
    }
    uint32_t veh = 0, props = 0, objs = 0;
    for (const auto& kv : s.index) (kv.second.cls == kVehicle ? veh : kv.second.cls == kProp ? props : objs) += 1;
    BLOGI("config: templates %s: %zu in index.tsv (%u vehicles, %u props, %u other objects), %zu models in wanted.txt; "
          "runtime template folder %s; %d exact triangles per send (nearest first, the rest boxes); props %s within "
          "%.0f m every %d ms (max %d%s); rails %s for entities still %d ms (< %.2f m/s) within %.0f m; view %s",
          narrow(s.dir).c_str(), s.index.size(), veh, props, objs, s.wanted.size(),
          s.rt_dir.empty() ? "(none: data_root empty, layer mode)" : narrow(s.rt_dir).c_str(), c.tri_budget,
          c.props ? "ON" : "off", c.props_radius, c.props_ms, c.props_max, c.objects_all ? ", every templated object" : "",
          c.rails ? "ON" : "off", c.still_ms, c.still_speed, c.rails_radius, c.view ? "on" : "off");
    BLOGI("object scan time cap: bnd_scan_ms=%d (0 walks every entity in one tick; a cut scan does not drop props it "
          "did not reach)",
          c.scan_ms);
    if (s.rt_dir.empty())
        BLOGW("no runtime template folder (ini data_root and world_cache both empty): cars / props stay boxes");
    if (s.index.empty())
        BLOGW("no templates in %s: run  python -I code/tools/re/gen_skate_entity_bounds.py --vehicles  (game closed or "
              "not; the plugin copies them at the next start)", narrow(s.dir).c_str());
    copy_templates();
}

const Cfg& cfg() { return S().cfg; }

void begin_tick() { S().loads_left = 3; }

bool listed(uint64_t key, uint8_t* cls) {
    const State& s = S();
    auto it = s.index.find(key);
    if (it == s.index.end()) return false;
    if (cls) *cls = it->second.cls;
    return true;
}

Status status(uint64_t key) {
    State& s = S();
    if (!s.cfg.on) return kNone;
    if (auto it = s.models.find(key); it != s.models.end()) return it->second.copied && !it->second.rejected ? kReady : kNone;
    auto e = s.index.find(key);
    if (e == s.index.end() || s.failed.count(key)) return kNone;
    if (s.loads_left <= 0) return kPending;
    --s.loads_left;
    if (!load(key, e->second)) {
        s.failed.insert(key);
        BLOGW("model %016llX %s: listed in index.tsv but its .svwc is unreadable: box", static_cast<unsigned long long>(key),
              e->second.name.c_str());
        return kNone;
    }
    return s.models[key].copied ? kReady : kNone;
}

const std::wstring& dir() { return S().dir; }

const Model* model(uint64_t key) {
    State& s = S();
    auto it = s.models.find(key);
    return it != s.models.end() && it->second.copied && !it->second.rejected ? &it->second : nullptr;
}

void note_missing(uint64_t key, uint32_t kind, const float lo[3], const float hi[3]) {
    State& s = S();
    if (!s.cfg.on || !s.cfg.wanted || !key || kind == 1 || s.index.count(key) || !s.wanted.insert(key).second) return;
    CreateDirectoryW((s.dir.substr(0, s.dir.find_last_of(L"\\/"))).c_str(), nullptr);
    CreateDirectoryW(s.dir.c_str(), nullptr);
    std::ofstream f(s.dir + L"\\wanted.txt", std::ios::app);
    char line[200];
    std::snprintf(line, sizeof(line), "%016llX %s  # dims (%.2f %.2f %.2f) (%.2f %.2f %.2f)\n",
                  static_cast<unsigned long long>(key), kind == 0 ? "vehicle" : "object", lo[0], lo[1], lo[2], hi[0], hi[1],
                  hi[2]);
    f << line;
    BLOGI("model %016llX (%s): no exact template; box; added to wanted.txt for gen_skate_entity_bounds.py",
          static_cast<unsigned long long>(key), kind == 0 ? "vehicle" : "object");
}

bool note_dims(uint64_t key, const float lo[3], const float hi[3]) {
    State& s = S();
    auto it = s.models.find(key);
    if (it == s.models.end()) return false;
    Model* m = &it->second;
    if (!s.dims_logged.insert(key).second) return !m->rejected;
    float dl = 0, dh = 0;
    for (int k = 0; k < 3; ++k) dl = std::max(dl, std::fabs(m->lo[k] - lo[k])), dh = std::max(dh, std::fabs(m->hi[k] - hi[k]));
    BLOGI("model %016llX %s: template bbox vs GET_MODEL_DIMENSIONS: min (%.2f %.2f %.2f) vs (%.2f %.2f %.2f), max (%.2f %.2f "
          "%.2f) vs (%.2f %.2f %.2f): worst %.2f / %.2f m -> %s",
          static_cast<unsigned long long>(key), m->name.c_str(), m->lo[0], m->lo[1], m->lo[2], lo[0], lo[1], lo[2], m->hi[0],
          m->hi[1], m->hi[2], hi[0], hi[1], hi[2], dl, dh,
          dl < 0.3f && dh < 0.3f ? "same model space" : "DIFFERENT (check the template's origin)");
    // 2026-12-10: the dims are the drawable's bbox, which holds the collision; only a template sticking OUT of it is
    // wrong (type-13 shapes read as cylinders: 49 of the 63 DIFFERENT). Smaller is normal (buried posts, foliage, roll
    // bars without collision: the other 14).
    float out = 0;
    for (int k = 0; k < 3; ++k) out = std::max({out, lo[k] - m->lo[k], m->hi[k] - hi[k]});
    const float lim = s.cfg.mismatch_m;
    if (lim > 0 && out > lim) {
        m->rejected = true;
        BLOGW("model %016llX %s: template rejected: it sticks out of the GET_MODEL_DIMENSIONS box by %.2f m (> "
              "bnd_mismatch_m %.2f): the game's dimension box is used instead (no exact shape, no template rails)",
              static_cast<unsigned long long>(key), m->name.c_str(), out, lim);
    }
    return !m->rejected;
}

bool scan_objects(const vise::Vec3& at, float radius, int max, std::vector<Obj>& out, int* count_out, bool* cut) {
    State& s = S();
    if (cut) *cut = false;
    ++s.scans;
    if (count_out) *count_out = -1;
    vise::NativeCall c;
    c.push_i32(1);
    if (!nat(nh::CREATE_ITEMSET, c, "CREATE_ITEMSET")) return ++s.scan_failed, false;
    const uint64_t set = c.return_u64(0);
    vise::NativeCall v;
    v.push_u64(set);
    if (!nat(nh::IS_ITEMSET_VALID, v, "IS_ITEMSET_VALID")) {
        // 2026-12-14 (review): the set was created but its check did not run: free it (an answered "not valid" set
        // holds nothing, so it is left alone)
        vise::NativeCall d;
        d.push_u64(set);
        nat(nh::DESTROY_ITEMSET, d, "DESTROY_ITEMSET");
        return ++s.scan_failed, false;
    }
    if (!v.return_bool(0)) return ++s.scan_failed, false;
    vise::NativeCall q;
    q.push_vec3(at);
    q.push_f32(radius);
    q.push_u64(set);
    q.push_i32(3);
    LARGE_INTEGER q0{}, q1{};
    QueryPerformanceCounter(&q0);
    const int count = nat(nh::GET_ENTITIES_NEAR_POINT, q, "_GET_ENTITIES_NEAR_POINT") ? q.return_i32(0) : -1;
    QueryPerformanceCounter(&q1);
    if (count_out) *count_out = count;
    bool ok = count >= 0;
    int walked = 0;
    bool sliced = false;
    // Scan budget adapted from Zyder99/vise-skate, commit acbc4ce.
    const bool budget = cut && s.cfg.scan_ms > 0 && s.freq.QuadPart > 0;
    LARGE_INTEGER w0{};
    QueryPerformanceCounter(&w0);
    for (int i = 0; i < std::min(count, 256); ++i) {
        if (static_cast<int>(out.size()) >= max) break;
        if (budget && (i & 7) == 7) {
            LARGE_INTEGER n{};
            QueryPerformanceCounter(&n);
            const double walked_ms = static_cast<double>(n.QuadPart - w0.QuadPart) * 1000.0 /
                                     static_cast<double>(s.freq.QuadPart);
            if (walked_ms >= static_cast<double>(s.cfg.scan_ms)) {
                sliced = true;
                break;
            }
        }
        ++walked;
        vise::NativeCall it;
        it.push_i32(i);
        it.push_u64(set);
        if (!nat(nh::GET_INDEXED_ITEM_IN_ITEMSET, it, "GET_INDEXED_ITEM_IN_ITEMSET")) {
            ok = false;
            break;
        }
        const uint64_t item = it.return_u64(0);
        vise::NativeCall vb;
        vb.push_u64(item);
        if (!nat(nh::DOES_ITEM_HAVE_VALID_BASE, vb, "_DOES_ITEM_HAVE_VALID_BASE") || !vb.return_bool(0)) continue;
        vise::NativeCall ef;
        ef.push_u64(item);
        if (!nat(nh::GET_ENTITY_FROM_ITEM, ef, "_GET_ENTITY_FROM_ITEM")) continue;
        const vise::NativeHandle h = ef.return_handle(0);
        if (!h.valid()) continue;
        vise::NativeCall ex;
        ex.push_handle(h);
        if (!nat(nh::DOES_ENTITY_EXIST, ex, "DOES_ENTITY_EXIST") || !ex.return_bool(0)) continue;
        vise::NativeCall md;
        md.push_handle(h);
        if (!nat(nh::GET_ENTITY_MODEL, md, "GET_ENTITY_MODEL")) continue;
        const uint64_t model = md.return_u64(0);
        if (!model) continue;
        ++s.scan_seen;
        const bool is_marked = s.marked.count(model) != 0;  // 2026-12-09 dynobj: marked models with or without a template
        if (!listed(model) && !is_marked) {
            // 2026-12-09: every scanned object model without a template goes to wanted.txt (benches, containers, ...)
            // so the generator can add it; class 'object' until the generator's prop words / archives cover it
            static const float z3[3] = {0, 0, 0};
            note_missing(model, 2, z3, z3);
        }
        const bool extra = !body_model(model);  // 2026-12-11 bnd_props_all: kept, the caller gates it
        if (extra && !s.cfg.props_all) continue;
        vise::NativeCall pc;  // 2026-12-09 dynobj: position (identity + nearest-first cap in world_dynamic)
        pc.push_handle(h);
        pc.push_bool(false);
        const vise::Vec3 p = nat(nh::GET_ENTITY_COORDS, pc, "GET_ENTITY_COORDS") ? pc.return_vec3(0)
                                                                                 : vise::Vec3{NAN, NAN, NAN};
        if (!std::isfinite(p.x + p.y + p.z)) continue;
        out.push_back({h, model, p, is_marked, extra});
    }
    vise::NativeCall d;
    d.push_u64(set);
    nat(nh::DESTROY_ITEMSET, d, "DESTROY_ITEMSET");
    if (cut) *cut = sliced;
    if (s.scans == 1 || (s.scans % 120) == 0)
        BLOGI("object scan %u at (%.1f, %.1f, %.1f) r %.1f m: %d entities, %zu become bodies (prop template or marked; "
              "%u scans failed so far)",
              s.scans, at.x, at.y, at.z, radius, count, out.size(), s.scan_failed);
    if (!ok) ++s.scan_failed;
    return ok;
}

// ---- 2026-12-09 dynobj ------------------------------------------------------------------------------------------
bool body_model(uint64_t key) {
    const State& s = S();
    if (s.marked.count(key)) return true;
    uint8_t cls = kObject;
    if (!listed(key, &cls)) return false;
    // 2026-12-10 (user): movers with a template always (any class); the bridge prefabs' _hd / _lod drawables have no
    // bound, so no template: they stay out (only the _slod fragment collides)
    return tier(key) == mover::kMover || cls == kProp || (cls == kObject && s.cfg.objects_all);
}

bool marked(uint64_t key) { return S().marked.count(key) != 0; }
size_t marked_count() { return S().marked.size(); }

int mark(uint64_t key, const float lo[3], const float hi[3], const char* source) {
    State& s = S();
    if (!key) return -1;
    if (!s.marked.insert(key).second) return 0;
    CreateDirectoryW((s.dir.substr(0, s.dir.find_last_of(L"\\/"))).c_str(), nullptr);
    CreateDirectoryW(s.dir.c_str(), nullptr);
    const std::wstring path = s.dir + L"\\marked.tsv";
    const bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    std::ofstream f(path, std::ios::app);
    if (!f) return -1;
    if (fresh)
        f << "# vise-skate: models the user marked as solid (Review page, A). Every instance collides: its exact "
             "template when index.tsv has one, else the GET_MODEL_DIMENSIONS box. gen_skate_entity_bounds.py builds "
             "these keys as class 'prop'.\n# key64\tname\tmarked\tdims lo.x lo.y lo.z hi.x hi.y hi.z\tsource\n";
    char when[32] = "?";
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::snprintf(when, sizeof(when), "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                  st.wSecond);
    char line[400];
    std::snprintf(line, sizeof(line), "%016llX\t%s\t%s\t%.3f %.3f %.3f %.3f %.3f %.3f\t%s\n",
                  static_cast<unsigned long long>(key), name_of(key)[0] ? name_of(key) : "?", when, lo[0], lo[1], lo[2],
                  hi[0], hi[1], hi[2], source ? source : "");
    f << line;
    f.flush();
    return f ? 1 : -1;
}

const char* name_of(uint64_t key) {
    const State& s = S();
    if (auto it = s.index.find(key); it != s.index.end()) return it->second.name.c_str();
    if (auto it = s.names.find(key); it != s.names.end()) return it->second.c_str();
    return "";
}

unsigned char tier(uint64_t key) {
    State& s = S();
    auto [it, fresh] = s.tiers.try_emplace(key, mover::kProp);
    if (fresh) it->second = mover::classify(name_of(key), s.mover_pats, s.fixed_pats);
    return it->second;
}

bool index_bbox(uint64_t key, float lo[3], float hi[3]) {
    const State& s = S();
    auto it = s.index.find(key);
    if (it == s.index.end()) return false;
    for (int k = 0; k < 3; ++k) lo[k] = it->second.lo[k], hi[k] = it->second.hi[k];
    return true;
}

void log_stats(const char* why) {
    const State& s = S();
    BLOGI("stats (%s): %zu templates indexed, %zu loaded (%u loads, slowest %u us), %zu failed; %u copied this start, %u "
          "collisions; %zu models in wanted.txt, %zu marked as solid; object scans %u (%u failed, %u objects seen)",
          why, s.index.size(), s.models.size(), s.loads, s.load_us_max, s.failed.size(), s.copied, s.collisions,
          s.wanted.size(), s.marked.size(), s.scans, s.scan_failed, s.scan_seen);
}

}  // namespace ebounds

namespace ebounds {
bool note(uint64_t key, const char* name, const char* verdict, const float at[3], const char* shape) {
    State& s = S();
    CreateDirectoryW(s.dir.c_str(), nullptr);
    const std::wstring path = s.dir + L"\\review_notes.tsv";
    const bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    std::ofstream f(path, std::ios::app);
    if (!f) return false;
    if (fresh)
        f << "# vise-skate: object review verdicts (pad card > Debug > Mark aimed object: A solid + right shape, X solid + "
             "wrong shape, B not solid)\n# key64\tname\tverdict\tat x y z\tcollision shown then\twhen\n";
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char line[400];
    std::snprintf(line, sizeof(line), "%016llX\t%s\t%s\t%.2f %.2f %.2f\t%s\t%04u-%02u-%02u %02u:%02u:%02u\n",
                  static_cast<unsigned long long>(key), name && name[0] ? name : "?", verdict, at[0], at[1], at[2],
                  shape ? shape : "", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    f << line;
    f.flush();
    return true;
}
}  // namespace ebounds
