// vise-skate: Skate 3's own sounds through our own Windows audio output (2026-12-08). See audio_out.hpp and
// code/brain/world/skate/PORT.md section "Audio".
//
// Threads:
//   tick (script thread): natives for pause / loading / fade, larp pause bytes (guarded reads), camera from the
//     runtime output, skating state; publishes atomics; writes the feeder's queued log lines.
//   feeder (ours, no natives): owns the output device (WASAPI or XAudio2, COM on this thread), pulls the runtime's
//     emitters (the only runtime audio consumer, as the ABI asks), mixes to stereo, fades, limits, resamples, and is
//     the only caller of sv_audio_set_paused (as SK8V's feeder).
// Every runtime call on the feeder is SEH-guarded; a fault switches runtime audio off for the session.

#include "audio_out.hpp"
#include "replay_audio.hpp"

#include "board.hpp"  // board::game_image(): build-checked image base for the pause bytes

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <xaudio2.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#pragma comment(lib, "ole32.lib")

namespace audio_out {
namespace {

constexpr int kEm = SV_AUDIO_EMITTER_COUNT;
constexpr uint32_t kRate = SV_AUDIO_SAMPLE_RATE;
constexpr uint32_t kChunk = 4096;  // max frames per pull
constexpr float kPi = 3.14159265358979f;
const char* const kName[kEm] = {"board", "body", "speed"};

// Pause bytes of the 1.0.2.1 image (larp handbook code/brain/sources/MODDING.md section 12, "[run, read each
// frame]"; not yet seen by us): frontend active, user pause, menu pause, sys pause.
constexpr uintptr_t kRvaFrontend = 0x9848c01, kRvaUserPause = 0xabbe2e0, kRvaMenuPause = 0xabbe2e1,
                    kRvaSysPause = 0x7446278;

// natives (GTA VI 1.0.2.1, code/VISE/profiles/natives.1.0.2.1.json). There is no IS_PAUSE_MENU_ACTIVE,
// IS_WARNING_MESSAGE_ACTIVE or GET_PAUSE_MENU_STATE in this build.
constexpr uint64_t kGetPauseStateFlags = 0x720E1FEEB8C2F549ull;   // MISC::_GET_PAUSE_STATE_FLAGS ->b (RVA 0x03E86BE0)
constexpr uint64_t kIsLoadingScreenActive = 0x6F9A64F38E2B40A7ull;  // DLC::GET_IS_LOADING_SCREEN_ACTIVE ->b
constexpr uint64_t kIsScreenFadedOut = 0x20D007B80AB8D37Full;     // CAMERA::IS_SCREEN_FADED_OUT ->b

enum PauseBit : uint32_t {
    kPFlags = 1u << 0,    // _GET_PAUSE_STATE_FLAGS
    kPLoading = 1u << 1,  // GET_IS_LOADING_SCREEN_ACTIVE
    kPFaded = 1u << 2,    // IS_SCREEN_FADED_OUT
    kPUser = 1u << 3,     // user pause byte
    kPMenu = 1u << 4,     // menu pause byte
    kPSys = 1u << 5,      // sys pause byte
    kPFrontend = 1u << 6, // frontend active byte (logged only, never pauses: may be set by the phone / HUD)
};
constexpr uint32_t kPauseMask = kPFlags | kPLoading | kPFaded | kPUser | kPMenu | kPSys;

struct Settings {
    bool on = true;
    std::wstring cache;
    std::string api = "auto";  // auto | wasapi | xaudio2
    float volume = 1.0f;       // linear, our output
    float master_gain = 1.0f;  // SvAudioConfig.master_gain (SK8V AudioMasterGain)
    float gain_db[kEm] = {1.4f, 1.4f, 1.4f};  // SK8V AudioGtaGainDb default +1.4 dB, per emitter here
    float pan = 0.6f;          // pan depth of board / body from the camera (0 = all centred)
    float speed_width = 0.3f;  // speed bed decorrelation (0 = mono centre)
    int buffer_ms = 40;        // WASAPI buffer; XAudio2 queues 4 x 10 ms
    bool pause_bytes = true;   // use the larp pause bytes besides the natives
    bool pause_faded = true;   // silence while the screen is faded out
    float fade_ms = 150.0f;
    float linger_s = 2.0f;     // keep playing tails after skating stops
};

const vise_host_api_v1* g_host = nullptr;
Settings g_set;
bool g_started = false;

// runtime (ABI 8 audio exports, optional)
void* g_rt = nullptr;
SvAudioConfigureFn g_configure = nullptr;
SvAudioSetPausedFn g_set_paused = nullptr;
SvAudioEmittersFn g_emitters = nullptr;
SvAudioPullFn g_pull = nullptr;
SvAudioGetStatusFn g_status = nullptr;
std::atomic<bool> g_rt_ok{false};    // configured, not faulted: the feeder may call the runtime
std::atomic<bool> g_rt_live{false};  // from the tick: the plugin's runtime is live

// tick -> feeder
std::atomic<bool> g_enabled{true}, g_run{false};
std::atomic<uint64_t> g_tick_ms{0}, g_skate_until_ms{0};
std::atomic<bool> g_skating{false};
std::atomic<uint32_t> g_pause_bits{0};
struct Cam {
    bool valid = false;
    float x = 0, y = 0, z = 0, yaw = 0;  // yaw radians, GTA heading (looks along -sin, cos)
};
std::mutex g_cam_lock;
Cam g_cam;

HANDLE g_thread = nullptr;

// ---- logging ---------------------------------------------------------------------------------------------------

void log_line(vise_log_level_t lvl, const char* text) {
    if (!g_host) return;
    std::string s = "[skate] audio: ";
    s += text;
    vise::Host(g_host).log(lvl, s);
}
void logf(vise_log_level_t lvl, const char* fmt, ...) {
    char buf[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log_line(lvl, buf);
}
#define ALOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define ALOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

// Feeder lines: queued, written by the tick (or shutdown).
std::mutex g_q_lock;
std::vector<std::pair<bool, std::string>> g_q;
uint32_t g_q_dropped = 0;
void qlog(bool warn, const char* fmt, ...) {
    char buf[768];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(g_q_lock);
    if (g_q.size() >= 256) {
        ++g_q_dropped;
        return;
    }
    g_q.emplace_back(warn, buf);
}
void drain_log() {
    std::vector<std::pair<bool, std::string>> lines;
    uint32_t dropped = 0;
    {
        std::lock_guard<std::mutex> lk(g_q_lock);
        lines.swap(g_q);
        dropped = g_q_dropped;
        g_q_dropped = 0;
    }
    for (const auto& l : lines) log_line(l.first ? VISE_LOG_WARN : VISE_LOG_INFO, l.second.c_str());
    if (dropped) ALOGW("%u feeder log lines dropped (queue full)", dropped);
}

// ---- SEH -------------------------------------------------------------------------------------------------------

using Thunk = void (*)(void*);
bool seh_run(Thunk t, void* ctx) noexcept {
    __try {
        t(ctx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class F>
bool guarded(F& f) noexcept {
    return seh_run([](void* p) { (*static_cast<F*>(p))(); }, &f);
}
bool read_u8(uintptr_t a, uint8_t& v) noexcept {
    __try {
        v = *reinterpret_cast<const volatile uint8_t*>(a);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Feeder: a runtime call faulted -> no more runtime calls this session.
void rt_fault(const char* what) {
    g_rt_ok = false;
    qlog(true, "runtime call %s FAULTED on the feeder thread: Skate audio off until restart", what);
}
bool rt_usable() { return g_rt_ok.load() && g_rt_live.load(); }

// ---- ini ---------------------------------------------------------------------------------------------------------

std::wstring ini_w(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[1024]{};
    GetPrivateProfileStringW(L"skate", key, def, buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    std::wstring s = buf;
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.pop_back();
    size_t b = 0;
    while (b < s.size() && (s[b] == L' ' || s[b] == L'\t')) ++b;
    return s.substr(b);
}
float ini_f(const std::wstring& ini, const wchar_t* key, double def, double lo, double hi) {
    const std::wstring s = ini_w(ini, key, L"");
    double v = def;
    if (!s.empty()) {
        wchar_t* end = nullptr;
        const double d = std::wcstod(s.c_str(), &end);
        if (end != s.c_str() && std::isfinite(d)) v = d;
    }
    return static_cast<float>(std::clamp(v, lo, hi));
}
std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

Settings load(const std::wstring& ini, const std::wstring& bin) {
    Settings s;
    s.on = ini_f(ini, L"audio", 1, 0, 1) != 0.0f;
    std::wstring c = ini_w(ini, L"audio_cache", L"");
    if (!c.empty() && !(c.size() > 1 && (c[1] == L':' || (c[0] == L'\\' && c[1] == L'\\')))) c = bin + L"\\" + c;
    s.cache = c;
    std::string api = utf8(ini_w(ini, L"audio_api", L"auto"));
    for (char& ch : api) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    s.api = api == "wasapi" || api == "xaudio2" ? api : "auto";
    s.volume = ini_f(ini, L"audio_volume", 1.0, 0.0, 4.0);
    s.master_gain = ini_f(ini, L"audio_master_gain", 1.0, 0.0, 4.0);
    s.gain_db[0] = ini_f(ini, L"audio_gain_board_db", 1.4, -100.0, 24.0);
    s.gain_db[1] = ini_f(ini, L"audio_gain_body_db", 1.4, -100.0, 24.0);
    s.gain_db[2] = ini_f(ini, L"audio_gain_speed_db", 1.4, -100.0, 24.0);
    s.pan = ini_f(ini, L"audio_pan", 0.6, 0.0, 1.0);
    s.speed_width = ini_f(ini, L"audio_speed_width", 0.3, 0.0, 1.0);
    s.buffer_ms = static_cast<int>(ini_f(ini, L"audio_buffer_ms", 40, 10, 200));
    s.pause_bytes = ini_f(ini, L"audio_pause_bytes", 1, 0, 1) != 0.0f;
    s.pause_faded = ini_f(ini, L"audio_pause_faded", 1, 0, 1) != 0.0f;
    s.fade_ms = ini_f(ini, L"audio_fade_ms", 150, 5, 2000);
    s.linger_s = ini_f(ini, L"audio_linger_s", 2.0, 0.0, 10.0);
    return s;
}

// =================================================================================================================
// feeder: mixer (48 kHz stereo), resampler, outputs
// =================================================================================================================

struct EmState {
    float gain = 0.0f;           // current applied linear gain (ramped)
    float pl = 1.0f, pr = 1.0f;  // current pan gains (ramped)
    float ap_x1 = 0, ap_y1 = 0;  // allpass state (speed width)
    SvAudioEmitter info{};       // newest
    bool have = false;
    // stats (2 s window)
    float peak = 0.0f;
    uint32_t underruns = 0, short_frames = 0;
    float pan_shown = 0.0f;
};

struct Mixer {
    EmState em[kEm];
    float lin_gain[kEm] = {1, 1, 1};
    float fade = 0.0f;  // 0..1, ramped per 48 kHz frame
    float fade_step = 1.0f / (0.15f * 48000.0f);
    // limiter (stereo, shared envelope): -1 dBFS ceiling, 0.1 s release (SK8V gta_audio_dsp Limiter)
    float env = 1.0f, ceiling = 0.891f, release = 0.0f;
    float out_peak = 0.0f, env_min = 1.0f;
    // 48 kHz stereo FIFO for the resampler
    std::vector<float> fifo;
    double rpos = 0.0;
    float mono[kChunk]{};
    bool rt_paused = false;  // what we last told the runtime
    uint64_t frames48 = 0;
} g_mx;

// Target fade (feeder): 1 = audible.
std::atomic<bool> g_audible{false};

void pull_emitters_info() {
    if (!rt_usable()) return;
    SvAudioEmitter infos[kEm]{};
    for (auto& e : infos) e.size = sizeof(e);
    uint32_t n = 0;
    auto f = [&] { n = g_emitters(g_rt, infos, kEm); };
    if (!guarded(f)) return rt_fault("sv_audio_emitters");
    n = std::min<uint32_t>(n, kEm);
    for (uint32_t i = 0; i < n; ++i) {
        EmState& s = g_mx.em[i];
        if (!s.have || infos[i].frame >= s.info.frame) s.info = infos[i];
        else s.info.flags = infos[i].flags, s.info.queued_frames = infos[i].queued_frames, s.info.voices = infos[i].voices;
        s.have = true;
    }
}

// Pan gains for emitter i from its position and the published camera (equal power, centre = 1.0 each side).
void pan_for(int i, float& pl, float& pr, float& shown) {
    pl = pr = 1.0f;
    shown = 0.0f;
    const EmState& s = g_mx.em[i];
    if (i == SV_AUDIO_EMITTER_SPEED || (s.info.flags & SV_AUDIO_EMITTER_LISTENER) || !s.have || s.info.frame == 0 ||
        g_set.pan <= 0.0f)
        return;
    Cam c;
    {
        std::lock_guard<std::mutex> lk(g_cam_lock);
        c = g_cam;
    }
    if (!c.valid) return;
    const float dx = s.info.position.x - c.x, dy = s.info.position.y - c.y;
    if (!std::isfinite(dx + dy)) return;
    const float d = std::max(std::hypot(dx, dy), 1.0f);
    const float right = (dx * std::cos(c.yaw) + dy * std::sin(c.yaw)) / d;  // GTA: right of heading h = (cos h, sin h)
    const float p = std::clamp(right, -1.0f, 1.0f) * g_set.pan;
    const float th = (p + 1.0f) * kPi * 0.25f;
    pl = std::cos(th) * 1.41421356f;
    pr = std::sin(th) * 1.41421356f;
    shown = p;
}

// Appends n frames (48 kHz stereo) to the FIFO: pulls every emitter, pans, fades, limits.
void mix48(uint32_t n) {
    const size_t base = g_mx.fifo.size();
    g_mx.fifo.resize(base + static_cast<size_t>(n) * 2, 0.0f);
    float* out = g_mx.fifo.data() + base;
    const bool use_rt = rt_usable();
    if (use_rt) pull_emitters_info();
    for (uint32_t off = 0; off < n;) {
        const uint32_t k = std::min(n - off, kChunk);
        float* o = out + static_cast<size_t>(off) * 2;
        for (int i = 0; i < kEm && use_rt && g_rt_ok.load(); ++i) {
            EmState& s = g_mx.em[i];
            SvAudioEmitter info{};
            info.size = sizeof(info);
            uint32_t got = 0;
            auto f = [&] { got = g_pull(g_rt, static_cast<uint32_t>(i), g_mx.mono, k, &info); };
            if (!guarded(f)) {
                rt_fault("sv_audio_pull");
                break;
            }
            got = std::min(got, k);
            float target_gain = s.gain;
            if (got > 0) {
                s.info = info;
                s.have = true;
                target_gain = std::isfinite(info.gain) ? std::clamp(info.gain, 0.0f, 4.0f) * g_mx.lin_gain[i] : 0.0f;
            }
            if (got < k && (s.info.flags & SV_AUDIO_EMITTER_ACTIVE) && !g_mx.rt_paused) {
                ++s.underruns;
                s.short_frames += k - got;
            }
            float tl = 1, tr = 1, shown = 0;
            pan_for(i, tl, tr, shown);
            s.pan_shown = shown;
            const float inv = 1.0f / static_cast<float>(k);
            const float dg = (target_gain - s.gain) * inv, dl = (tl - s.pl) * inv, dr = (tr - s.pr) * inv;
            float g = s.gain, pl = s.pl, pr = s.pr;
            const bool wide = i == SV_AUDIO_EMITTER_SPEED && g_set.speed_width > 0.0f;
            constexpr float a = 0.6f;  // first-order allpass: decorrelated copy for width
            for (uint32_t j = 0; j < k; ++j, g += dg, pl += dl, pr += dr) {
                const float m = g_mx.mono[j] * g;
                const float am = std::fabs(m);
                if (am > s.peak && std::isfinite(am)) s.peak = am;
                if (wide) {
                    const float y = -a * m + s.ap_x1 + a * s.ap_y1;
                    s.ap_x1 = m;
                    s.ap_y1 = y;
                    const float side = g_set.speed_width * y;
                    o[2 * j] += m + side;
                    o[2 * j + 1] += m - side;
                } else {
                    o[2 * j] += m * pl;
                    o[2 * j + 1] += m * pr;
                }
            }
            s.gain = target_gain;
            s.pl = tl;
            s.pr = tr;
        }
        // Record only the game runtime's stereo skate bus, before user volume.
        replay_audio::deck.process(o,k,g_skating.load() && g_audible.load() && !g_mx.rt_paused);
        // master: volume * fade, limiter
        const float target = g_audible.load() ? 1.0f : 0.0f;
        for (uint32_t j = 0; j < k; ++j) {
            if (g_mx.fade < target) g_mx.fade = std::min(target, g_mx.fade + g_mx.fade_step);
            else if (g_mx.fade > target) g_mx.fade = std::max(target, g_mx.fade - g_mx.fade_step);
            const float v = g_set.volume * g_mx.fade;
            float l = o[2 * j] * v, r = o[2 * j + 1] * v;
            if (!std::isfinite(l)) l = 0.0f;
            if (!std::isfinite(r)) r = 0.0f;
            g_mx.env += (1.0f - g_mx.env) * g_mx.release;
            const float pk = std::max(std::fabs(l), std::fabs(r));
            if (pk * g_mx.env > g_mx.ceiling) g_mx.env = g_mx.ceiling / pk;
            l *= g_mx.env;
            r *= g_mx.env;
            o[2 * j] = l;
            o[2 * j + 1] = r;
            g_mx.out_peak = std::max(g_mx.out_peak, std::max(std::fabs(l), std::fabs(r)));
            g_mx.env_min = std::min(g_mx.env_min, g_mx.env);
        }
        off += k;
    }
    g_mx.frames48 += n;
}

// Device frames at `rate` / `ch` from the 48 kHz stereo FIFO (linear interpolation; copies at 48 kHz).
void render(float* out, uint32_t frames, uint32_t ch, uint32_t rate) {
    const double step = static_cast<double>(kRate) / static_cast<double>(rate);
    const double end = g_mx.rpos + frames * step;
    const size_t need = static_cast<size_t>(std::ceil(end)) + 2;
    const size_t have = g_mx.fifo.size() / 2;
    if (have < need) mix48(static_cast<uint32_t>(std::min<size_t>(need - have, 65536)));
    const float* f = g_mx.fifo.data();
    const size_t avail = g_mx.fifo.size() / 2;
    for (uint32_t i = 0; i < frames; ++i) {
        const double x = g_mx.rpos + i * step;
        size_t k = static_cast<size_t>(x);
        const float t = static_cast<float>(x - static_cast<double>(k));
        if (k + 1 >= avail) k = avail >= 2 ? avail - 2 : 0;
        const float l = f[2 * k] + (f[2 * k + 2] - f[2 * k]) * t;
        const float r = f[2 * k + 1] + (f[2 * k + 3] - f[2 * k + 1]) * t;
        float* o = out + static_cast<size_t>(i) * ch;
        if (ch == 1) {
            o[0] = 0.5f * (l + r);
        } else {
            o[0] = l;
            o[1] = r;
            for (uint32_t c = 2; c < ch; ++c) o[c] = 0.0f;
        }
    }
    const size_t used = std::min(static_cast<size_t>(std::floor(end)), avail);
    g_mx.rpos = end - static_cast<double>(used);
    g_mx.fifo.erase(g_mx.fifo.begin(), g_mx.fifo.begin() + static_cast<std::ptrdiff_t>(used * 2));
}

// ---- outputs -----------------------------------------------------------------------------------------------------

enum class Api { none, wasapi, xaudio2 };

template <class T>
void release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

struct Device {
    Api api = Api::none;
    bool running = false, primed = false;
    uint32_t ch = 2, rate = kRate;
    uint32_t device_underruns = 0;
    // WASAPI
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    HANDLE ev = nullptr;
    UINT32 buf_frames = 0;
    // XAudio2
    HMODULE xdll = nullptr;
    IXAudio2* xa = nullptr;
    IXAudio2MasteringVoice* mv = nullptr;
    IXAudio2SourceVoice* sv = nullptr;
    static constexpr uint32_t kXFrames = 480, kXBufs = 8, kXQueue = 4;
    float xbuf[kXBufs][kXFrames * 2]{};
    uint32_t xnext = 0;
} g_dev;

void close_device() {
    Device& d = g_dev;
    if (d.client && d.running) d.client->Stop();
    release(d.render);
    release(d.client);
    release(d.dev);
    if (d.ev) CloseHandle(d.ev), d.ev = nullptr;
    if (d.sv) {
        d.sv->Stop(0);
        d.sv->FlushSourceBuffers();
        d.sv->DestroyVoice();
        d.sv = nullptr;
    }
    if (d.mv) d.mv->DestroyVoice(), d.mv = nullptr;
    release(d.xa);
    // XAudio2_9.dll stays loaded (its worker threads may still be ending).
    d.api = Api::none;
    d.running = d.primed = false;
}

const GUID kSubFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

bool open_wasapi() {
    Device& d = g_dev;
    HMODULE mm = LoadLibraryW(L"MMDevAPI.dll");
    if (!mm) {
        qlog(true, "WASAPI: LoadLibrary(MMDevAPI.dll) failed, error %lu", GetLastError());
        return false;
    }
    IMMDeviceEnumerator* en = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&en));
    if (FAILED(hr)) return qlog(true, "WASAPI: CoCreateInstance(MMDeviceEnumerator) -> 0x%08lX", hr), false;
    hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &d.dev);
    en->Release();
    if (FAILED(hr)) return qlog(true, "WASAPI: GetDefaultAudioEndpoint -> 0x%08lX", hr), close_device(), false;
    hr = d.dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&d.client));
    if (FAILED(hr)) return qlog(true, "WASAPI: Activate(IAudioClient) -> 0x%08lX", hr), close_device(), false;
    LPWSTR id = nullptr;
    std::string id8 = "?";
    if (SUCCEEDED(d.dev->GetId(&id)) && id) id8 = utf8(id), CoTaskMemFree(id);

    WAVEFORMATEX* mix = nullptr;
    hr = d.client->GetMixFormat(&mix);
    if (FAILED(hr) || !mix) return qlog(true, "WASAPI: GetMixFormat -> 0x%08lX", hr), close_device(), false;
    const bool is_float =
        mix->wBitsPerSample == 32 &&
        (mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
         (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22 &&
          IsEqualGUID(reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->SubFormat, kSubFloat)));
    const REFERENCE_TIME dur = static_cast<REFERENCE_TIME>(g_set.buffer_ms) * 10000;
    const char* how = "";
    if (is_float && mix->nChannels >= 1) {
        hr = d.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, dur, 0, mix, nullptr);
        if (SUCCEEDED(hr)) {
            d.ch = mix->nChannels;
            d.rate = mix->nSamplesPerSec;
            how = "device mix format, own resampler from 48 kHz";
        } else {
            qlog(true, "WASAPI: Initialize(mix format float %u ch %lu Hz) -> 0x%08lX; trying 48 kHz AUTOCONVERTPCM",
                 mix->nChannels, mix->nSamplesPerSec, hr);
            // A failed Initialize leaves the client unusable: get a fresh one.
            release(d.client);
            hr = d.dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&d.client));
            if (FAILED(hr)) {
                CoTaskMemFree(mix);
                return qlog(true, "WASAPI: re-Activate -> 0x%08lX", hr), close_device(), false;
            }
        }
    }
    const uint32_t mix_ch = mix->nChannels;
    const unsigned long mix_rate = mix->nSamplesPerSec;
    const unsigned mix_tag = mix->wFormatTag, mix_bits = mix->wBitsPerSample;
    CoTaskMemFree(mix);
    if (!*how) {
        WAVEFORMATEXTENSIBLE wf{};
        wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wf.Format.nChannels = 2;
        wf.Format.nSamplesPerSec = kRate;
        wf.Format.wBitsPerSample = 32;
        wf.Format.nBlockAlign = 8;
        wf.Format.nAvgBytesPerSec = kRate * 8;
        wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        wf.Samples.wValidBitsPerSample = 32;
        wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        wf.SubFormat = kSubFloat;
        hr = d.client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                  AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                      AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                  dur, 0, &wf.Format, nullptr);
        if (FAILED(hr))
            return qlog(true, "WASAPI: Initialize(48 kHz stereo float, AUTOCONVERTPCM) -> 0x%08lX (mix format tag 0x%X "
                              "%u bit %u ch %lu Hz)",
                        hr, mix_tag, mix_bits, mix_ch, mix_rate),
                   close_device(), false;
        d.ch = 2;
        d.rate = kRate;
        how = "48 kHz stereo float, AUTOCONVERTPCM";
    }
    d.ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!d.ev) return qlog(true, "WASAPI: CreateEvent failed"), close_device(), false;
    hr = d.client->SetEventHandle(d.ev);
    if (FAILED(hr)) return qlog(true, "WASAPI: SetEventHandle -> 0x%08lX", hr), close_device(), false;
    hr = d.client->GetBufferSize(&d.buf_frames);
    if (FAILED(hr)) return qlog(true, "WASAPI: GetBufferSize -> 0x%08lX", hr), close_device(), false;
    hr = d.client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&d.render));
    if (FAILED(hr)) return qlog(true, "WASAPI: GetService(IAudioRenderClient) -> 0x%08lX", hr), close_device(), false;
    d.api = Api::wasapi;
    qlog(false, "output WASAPI shared, event driven: %s; device %u ch %u Hz float32, buffer %u frames (%.1f ms); "
                "endpoint %s",
         how, d.ch, d.rate, d.buf_frames, 1000.0 * d.buf_frames / d.rate, id8.c_str());
    return true;
}

using XAudio2CreateFn = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);

bool open_xaudio2() {
    Device& d = g_dev;
    if (!d.xdll) d.xdll = LoadLibraryW(L"XAudio2_9.dll");
    if (!d.xdll) return qlog(true, "XAudio2: LoadLibrary(XAudio2_9.dll) failed, error %lu", GetLastError()), false;
    auto create = reinterpret_cast<XAudio2CreateFn>(GetProcAddress(d.xdll, "XAudio2Create"));
    if (!create) return qlog(true, "XAudio2: XAudio2Create export not found"), false;
    HRESULT hr = create(&d.xa, 0, static_cast<XAUDIO2_PROCESSOR>(0x00000001));  // Processor1 (default processor)
    if (FAILED(hr) || !d.xa) return qlog(true, "XAudio2: XAudio2Create -> 0x%08lX", hr), close_device(), false;
    hr = d.xa->CreateMasteringVoice(&d.mv);
    if (FAILED(hr)) return qlog(true, "XAudio2: CreateMasteringVoice -> 0x%08lX", hr), close_device(), false;
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels = 2;
    wf.nSamplesPerSec = kRate;
    wf.wBitsPerSample = 32;
    wf.nBlockAlign = 8;
    wf.nAvgBytesPerSec = kRate * 8;
    hr = d.xa->CreateSourceVoice(&d.sv, &wf);
    if (FAILED(hr)) return qlog(true, "XAudio2: CreateSourceVoice -> 0x%08lX", hr), close_device(), false;
    d.api = Api::xaudio2;
    d.ch = 2;
    d.rate = kRate;
    qlog(false, "output XAudio2 2.9: source voice 48 kHz stereo float32, %u x %u-frame buffers queued (%.0f ms)",
         Device::kXQueue, Device::kXFrames, 1000.0 * Device::kXQueue * Device::kXFrames / kRate);
    return true;
}

bool open_device() {
    if (g_set.api != "xaudio2") {
        if (open_wasapi()) return true;
        if (g_set.api == "wasapi") return false;
        qlog(true, "WASAPI unavailable: falling back to XAudio2");
    }
    return open_xaudio2();
}

// Fills the device. false = device error (closed by the caller).
bool pump() {
    Device& d = g_dev;
    if (d.api == Api::wasapi) {
        UINT32 pad = 0;
        HRESULT hr = d.client->GetCurrentPadding(&pad);
        if (FAILED(hr)) return qlog(true, "WASAPI: GetCurrentPadding -> 0x%08lX", hr), false;
        if (d.running && d.primed && pad == 0) ++d.device_underruns;
        const UINT32 n = d.buf_frames > pad ? d.buf_frames - pad : 0;
        if (!n) return true;
        BYTE* data = nullptr;
        hr = d.render->GetBuffer(n, &data);
        if (FAILED(hr)) return qlog(true, "WASAPI: GetBuffer(%u) -> 0x%08lX", n, hr), false;
        render(reinterpret_cast<float*>(data), n, d.ch, d.rate);
        hr = d.render->ReleaseBuffer(n, 0);
        if (FAILED(hr)) return qlog(true, "WASAPI: ReleaseBuffer -> 0x%08lX", hr), false;
        d.primed = true;
        return true;
    }
    if (d.api == Api::xaudio2) {
        XAUDIO2_VOICE_STATE st{};
        d.sv->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (d.running && d.primed && st.BuffersQueued == 0) ++d.device_underruns;
        for (uint32_t q = st.BuffersQueued; q < Device::kXQueue; ++q) {
            float* b = d.xbuf[d.xnext];
            render(b, Device::kXFrames, 2, kRate);
            XAUDIO2_BUFFER xb{};
            xb.AudioBytes = Device::kXFrames * 8;
            xb.pAudioData = reinterpret_cast<const BYTE*>(b);
            const HRESULT hr = d.sv->SubmitSourceBuffer(&xb);
            if (FAILED(hr)) return qlog(true, "XAudio2: SubmitSourceBuffer -> 0x%08lX", hr), false;
            d.xnext = (d.xnext + 1) % Device::kXBufs;
        }
        d.primed = true;
        return true;
    }
    return false;
}

bool set_running(bool on) {
    Device& d = g_dev;
    if (d.running == on) return true;
    HRESULT hr = S_OK;
    if (on) {
        d.primed = false;
        if (!pump()) return false;  // fill before Start
        hr = d.api == Api::wasapi ? d.client->Start() : d.sv->Start(0);
    } else {
        if (d.api == Api::wasapi) {
            hr = d.client->Stop();
            if (SUCCEEDED(hr)) d.client->Reset();
        } else {
            hr = d.sv->Stop(0);
            d.sv->FlushSourceBuffers();
        }
    }
    if (FAILED(hr)) return qlog(true, "output %s -> 0x%08lX", on ? "Start" : "Stop", hr), false;
    d.running = on;
    return true;
}

// ---- feeder thread -----------------------------------------------------------------------------------------------

float db(float lin) { return lin > 1e-6f ? 20.0f * std::log10(lin) : -120.0f; }

void set_rt_paused(bool paused, const char* why) {
    if (g_mx.rt_paused == paused) return;
    g_mx.rt_paused = paused;
    if (!g_rt_ok.load()) return;
    uint32_t ok = 0;
    auto f = [&] { ok = g_set_paused(g_rt, paused ? 1u : 0u); };
    if (!guarded(f)) return rt_fault("sv_audio_set_paused");
    qlog(false, "sv_audio_set_paused(%d) -> %u (%s)", paused ? 1 : 0, ok, why);
}

DWORD WINAPI feeder_main(void*) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co)) qlog(true, "feeder: CoInitializeEx(MTA) -> 0x%08lX", co);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    g_mx.release = 1.0f - std::exp(-1.0f / (0.1f * static_cast<float>(kRate)));
    g_mx.fade_step = 1.0f / (g_set.fade_ms * 0.001f * static_cast<float>(kRate));
    for (int i = 0; i < kEm; ++i) g_mx.lin_gain[i] = std::pow(10.0f, g_set.gain_db[i] / 20.0f);
    g_mx.fifo.reserve(65536);
    ULONGLONG retry_at = 0, idle_since = 0, next_stats = 0, next_status = 0, pause_since = 0;
    int open_failures = 0;
    bool was_pause = false, logged_give_up = false;
    uint32_t last_state = 0xFFFFFFFF;
    while (g_run.load()) {
        const ULONGLONG now = GetTickCount64();
        // pause: tick signals, or no tick for 250 ms (scripts stopped, e.g. a frozen frontend)
        const uint64_t tms = g_tick_ms.load();
        const bool stale = tms && now > tms && now - tms >= 250;
        const uint32_t bits = g_pause_bits.load() & kPauseMask;
        const bool pause = bits != 0 || stale;
        if (pause != was_pause) {
            was_pause = pause;
            pause_since = now;
            qlog(false, "pause %s (%s%s0x%02X)", pause ? "ON: fading out" : "OFF: resuming",
                 stale ? "no tick for 250+ ms, " : "", "signals ", bits);
        }
        const bool want = g_enabled.load() && g_set.on && rt_usable() &&
                          (g_skating.load() || now < g_skate_until_ms.load());
        g_audible = want && !pause;
        // Runtime pause after our fade (its pull cuts hard): faded, or 300 ms at the latest; resume at once.
        if (pause && (g_mx.fade <= 0.0f || !g_dev.running || now - pause_since >= 300))
            set_rt_paused(true, stale ? "no tick" : "game paused / loading / faded");
        else if (!pause){
            const bool replay=replay_audio::command.load()!=replay_audio::live;
            set_rt_paused(replay,replay?"replay owns sound":"game running");
        }

        const bool need_device = g_audible.load() || g_mx.fade > 0.0f;
        if (need_device && g_dev.api == Api::none && now >= retry_at) {
            if (open_device()) {
                open_failures = 0;
            } else {
                ++open_failures;
                retry_at = now + std::min<ULONGLONG>(30000, 2000ull * static_cast<ULONGLONG>(open_failures));
                if (open_failures >= 5 && !logged_give_up) {
                    logged_give_up = true;
                    qlog(true, "no output device after %d tries: retrying every 30 s at most", open_failures);
                }
            }
        }
        bool waited = false;
        if (g_dev.api != Api::none) {
            if (need_device) idle_since = 0;
            else if (!idle_since) idle_since = now;
            bool ok = true;
            if (need_device && !g_dev.running) {
                ok = set_running(true);
                if (ok) qlog(false, "output started");
            } else if (!need_device && g_dev.running && idle_since && now - idle_since > 3000) {
                ok = set_running(false);
                if (ok) qlog(false, "output stopped (idle 3 s)");
            }
            if (ok && g_dev.running) ok = pump();
            if (!ok) {
                qlog(true, "output device error: closing, reopening in 2 s");
                close_device();
                retry_at = now + 2000;
            } else if (g_dev.running && g_dev.api == Api::wasapi) {
                WaitForSingleObject(g_dev.ev, 50);
                waited = true;
            }
        }
        if (!waited) {
            const LONGLONG ms = g_dev.running ? 4 : 20;
            if (timer) {
                LARGE_INTEGER due;
                due.QuadPart = -ms * 10000;
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, 100);
            } else {
                Sleep(static_cast<DWORD>(ms));
            }
        }
        // runtime audio state, every second
        if (now >= next_status && g_status && rt_usable()) {
            next_status = now + 1000;
            SvAudioStatus st{};
            st.size = sizeof(st);
            uint32_t ok = 0;
            auto f = [&] { ok = g_status(g_rt, &st); };
            if (!guarded(f)) rt_fault("sv_audio_get_status");
            else if (ok && st.state != last_state) {
                static const char* names[] = {"off", "loading", "ready", "error"};
                st.message_utf8[sizeof(st.message_utf8) - 1] = 0;
                qlog(st.state == SV_AUDIO_ERROR, "runtime audio state %s (%u voices, %u underruns, %llu frames): %s",
                     st.state < 4 ? names[st.state] : "?", st.voices, st.underruns,
                     static_cast<unsigned long long>(st.frames), st.message_utf8);
                last_state = st.state;
            }
        }
        // stats every 2 s while skating / lingering with the device running
        if (now >= next_stats) {
            const bool show = g_dev.running && (g_skating.load() || now < g_skate_until_ms.load());
            if (show) {
                const auto& e = g_mx.em;
                qlog(false,
                     "2 s: peak dBFS board %.1f body %.1f speed %.1f | out %.1f dBFS, limiter min x%.2f, fade %.2f | "
                     "underruns/s board %.1f body %.1f speed %.1f (short frames %u/%u/%u), device %.1f/s | queued "
                     "%u/%u/%u voices %u/%u/%u flags %X/%X/%X | pan board %+.2f body %+.2f | rt %s",
                     db(e[0].peak), db(e[1].peak), db(e[2].peak), db(g_mx.out_peak), g_mx.env_min, g_mx.fade,
                     e[0].underruns / 2.0, e[1].underruns / 2.0, e[2].underruns / 2.0, e[0].short_frames,
                     e[1].short_frames, e[2].short_frames, g_dev.device_underruns / 2.0, e[0].info.queued_frames,
                     e[1].info.queued_frames, e[2].info.queued_frames, e[0].info.voices, e[1].info.voices,
                     e[2].info.voices, e[0].info.flags, e[1].info.flags, e[2].info.flags, e[0].pan_shown,
                     e[1].pan_shown, g_mx.rt_paused ? "paused" : "running");
            }
            for (auto& s : g_mx.em) s.peak = 0, s.underruns = 0, s.short_frames = 0;
            g_mx.out_peak = 0;
            g_mx.env_min = 1.0f;
            g_dev.device_underruns = 0;
            next_stats = now + 2000;
        }
    }
    close_device();
    if (timer) CloseHandle(timer);
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

// ---- tick helpers -------------------------------------------------------------------------------------------------

struct NativeGate {
    uint64_t hash;
    const char* name;
    bool dead = false;
};
NativeGate g_nat[3] = {{kGetPauseStateFlags, "_GET_PAUSE_STATE_FLAGS"},
                       {kIsLoadingScreenActive, "GET_IS_LOADING_SCREEN_ACTIVE"},
                       {kIsScreenFadedOut, "IS_SCREEN_FADED_OUT"}};

bool nat_bool(NativeGate& n) {
    if (n.dead) return false;
    vise::NativeCall c;
    const vise_status_t st = vise::Host(g_host).invoke_native(n.hash, c);
    if (st != VISE_OK) {
        n.dead = true;
        ALOGW("%s: invoke_native status %s (%d): not used again this session", n.name, vise_status_name(st),
              static_cast<int>(st));
        return false;
    }
    return c.return_bool(0);
}

uint32_t pause_signals() {
    uint32_t b = 0;
    if (nat_bool(g_nat[0])) b |= kPFlags;
    if (nat_bool(g_nat[1])) b |= kPLoading;
    if (nat_bool(g_nat[2]) && g_set.pause_faded) b |= kPFaded;
    static bool image_logged = false;
    const uintptr_t img = board::game_image();
    if (!img) {
        if (!image_logged) image_logged = true, ALOGW("pause bytes: game image not found (build check): natives only");
        return b;
    }
    if (!image_logged) {
        image_logged = true;
        ALOGI("pause bytes: image %p, reading user +0x%llX menu +0x%llX sys +0x%llX frontend +0x%llX (%s)",
              reinterpret_cast<void*>(img), static_cast<unsigned long long>(kRvaUserPause),
              static_cast<unsigned long long>(kRvaMenuPause), static_cast<unsigned long long>(kRvaSysPause),
              static_cast<unsigned long long>(kRvaFrontend),
              g_set.pause_bytes ? "used to pause" : "logged only, audio_pause_bytes=0");
    }
    uint8_t v = 0;
    uint32_t mem = 0;
    if (read_u8(img + kRvaUserPause, v) && v) mem |= kPUser;
    if (read_u8(img + kRvaMenuPause, v) && v) mem |= kPMenu;
    if (read_u8(img + kRvaSysPause, v) && v) mem |= kPSys;
    if (read_u8(img + kRvaFrontend, v) && v) mem |= kPFrontend;
    if (!g_set.pause_bytes) mem &= kPFrontend;  // logged only (kPFrontend never pauses)
    return b | mem;
}

std::string bits_text(uint32_t b) {
    std::string s;
    auto add = [&](uint32_t bit, const char* n) {
        if (b & bit) s += s.empty() ? n : std::string(" ") + n;
    };
    add(kPFlags, "pause-flags");
    add(kPLoading, "loading-screen");
    add(kPFaded, "faded-out");
    add(kPUser, "user-pause-byte");
    add(kPMenu, "menu-pause-byte");
    add(kPSys, "sys-pause-byte");
    add(kPFrontend, "frontend-byte");
    return s.empty() ? "none" : s;
}

bool g_logged_enabled = true;
uint32_t g_last_bits = 0;
int g_bits_lines = 0;
bool g_bits_fresh = false;  // 0.7.0: tick() read the pause signals this tick (game_paused reuses them)

}  // namespace

// =================================================================================================================
// public
// =================================================================================================================

void start(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& bin_dir, HMODULE rt_mod,
           void* rt) {
    g_host = host;
    g_set = load(ini_path, bin_dir);
    g_enabled = g_set.on;
    g_logged_enabled = g_set.on;
    const std::string cache = utf8(g_set.cache);
    ALOGI("settings: audio=%d cache '%s', api %s, volume %.2f, master gain %.2f, gain dB board %+.1f body %+.1f speed "
          "%+.1f, pan %.2f, speed width %.2f, buffer %d ms, fade %.0f ms, linger %.1f s, pause bytes %d, pause on fade %d",
          g_set.on ? 1 : 0, cache.c_str(), g_set.api.c_str(), g_set.volume, g_set.master_gain, g_set.gain_db[0],
          g_set.gain_db[1], g_set.gain_db[2], g_set.pan, g_set.speed_width, g_set.buffer_ms, g_set.fade_ms,
          g_set.linger_s, g_set.pause_bytes ? 1 : 0, g_set.pause_faded ? 1 : 0);
    if (!rt_mod || !rt) {
        ALOGI("off: no runtime handle (layer mode or runtime not loaded)");
        return;
    }
    g_configure = reinterpret_cast<SvAudioConfigureFn>(GetProcAddress(rt_mod, "sv_audio_configure"));
    g_set_paused = reinterpret_cast<SvAudioSetPausedFn>(GetProcAddress(rt_mod, "sv_audio_set_paused"));
    g_emitters = reinterpret_cast<SvAudioEmittersFn>(GetProcAddress(rt_mod, "sv_audio_emitters"));
    g_pull = reinterpret_cast<SvAudioPullFn>(GetProcAddress(rt_mod, "sv_audio_pull"));
    g_status = reinterpret_cast<SvAudioGetStatusFn>(GetProcAddress(rt_mod, "sv_audio_get_status"));
    if (!g_configure || !g_set_paused || !g_emitters || !g_pull) {
        ALOGW("off: runtime lacks audio exports (configure %d, set_paused %d, emitters %d, pull %d, status %d)",
              g_configure != nullptr, g_set_paused != nullptr, g_emitters != nullptr, g_pull != nullptr,
              g_status != nullptr);
        return;
    }
    if (cache.empty() || GetFileAttributesW((g_set.cache + L"\\manifest.json").c_str()) == INVALID_FILE_ATTRIBUTES) {
        ALOGW("off: audio_cache %s", cache.empty() ? "is empty" : ("has no manifest.json: " + cache).c_str());
        return;
    }
    g_rt = rt;
    SvAudioConfig cfg{};
    cfg.size = sizeof(cfg);
    cfg.sample_rate = kRate;
    cfg.cache_dir_utf8 = cache.c_str();  // the runtime copies it (SK8V passes a std::string's c_str the same way)
    cfg.master_gain = g_set.master_gain;
    cfg.flags = 0;
    uint32_t ok = 0;
    auto f = [&] { ok = g_configure(g_rt, &cfg); };
    if (!guarded(f)) {
        ALOGW("sv_audio_configure FAULTED: audio off");
        return;
    }
    ALOGI("sv_audio_configure(48000 Hz, cache '%s', master gain %.2f) -> %u (cache, MixMapSK8.mxb and the grain / "
          "component tuning load in the runtime's background)",
          cache.c_str(), g_set.master_gain, ok);
    if (!ok) return;
    g_rt_ok = true;
    g_started = true;
    g_run = true;
    g_thread = CreateThread(nullptr, 0, &feeder_main, nullptr, 0, nullptr);
    if (!g_thread) {
        ALOGW("feeder thread: CreateThread failed, error %lu: audio off", GetLastError());
        g_run = false;
        g_started = false;
        return;
    }
    SetThreadPriority(g_thread, THREAD_PRIORITY_TIME_CRITICAL);
    ALOGI("feeder thread %lu started (output API %s; the device opens when skating starts)", GetThreadId(g_thread),
          g_set.api.c_str());
}

void tick(bool skating, bool rt_live, const SvOutput* out) {
    drain_log();
    if (!g_started) return;
    const ULONGLONG now = GetTickCount64();
    g_tick_ms = now;
    g_rt_live = rt_live;
    const bool en = g_enabled.load();
    if (en != g_logged_enabled) {
        g_logged_enabled = en;
        ALOGI("menu: Skate 3 sounds %s", en ? "ON" : "OFF (fading out)");
    }
    const bool was = g_skating.exchange(skating);
    if (skating) g_skate_until_ms = now + static_cast<uint64_t>(g_set.linger_s * 1000.0f);
    if (skating != was) ALOGI("skating %s: output %s", skating ? "started" : "stopped",
                              skating ? (en ? "fading in" : "off (menu)") : "tails, then silence");
    {
        Cam c;
        if (out && out->camera_valid && std::isfinite(out->camera_position.x + out->camera_rotation.z)) {
            c.valid = true;
            c.x = out->camera_position.x;
            c.y = out->camera_position.y;
            c.z = out->camera_position.z;
            c.yaw = out->camera_rotation.z * (kPi / 180.0f);  // degrees (pitch, roll, yaw), as camera.cpp reads it
        }
        std::lock_guard<std::mutex> lk(g_cam_lock);
        g_cam = c;
    }
    // Pause detection only while audio could play (3 natives + 4 guarded byte reads per tick).
    uint32_t bits = 0;
    g_bits_fresh = en && g_set.on && (skating || now < g_skate_until_ms.load() + 1000);
    if (g_bits_fresh) bits = pause_signals();
    g_pause_bits = bits;
    if (bits != g_last_bits) {
        if (g_bits_lines < 200) {
            ++g_bits_lines;
            ALOGI("pause signals: %s -> %s", bits_text(bits).c_str(),
                  (bits & kPauseMask) ? "PAUSE (fade out, then sv_audio_set_paused 1)" : "play");
        }
        g_last_bits = bits;
    }
}

void VISE_CALL menu_toggle(void*, int32_t on) { g_enabled = on != 0; }

bool enabled() { return g_enabled.load(); }

bool user_menu(){
    if(!g_host)return false;
    const uint32_t bits=g_bits_fresh?g_pause_bits.load():pause_signals();
    return (bits&(kPUser|kPMenu))!=0;
}
bool game_paused() {
    if (!g_host) return false;
    const uint32_t bits = g_bits_fresh ? g_pause_bits.load() : pause_signals();
    return (bits & kPauseMask) != 0;
}

void shutdown() {
    if (g_started) {
        g_rt_ok = false;  // no new runtime calls from the feeder
        g_run = false;
        if (g_thread) {
            const DWORD w = WaitForSingleObject(g_thread, 1500);
            if (w != WAIT_OBJECT_0) ALOGW("feeder thread did not stop within 1.5 s (left running, device not released)");
            CloseHandle(g_thread);
            g_thread = nullptr;
        }
        g_started = false;
    }
    drain_log();
    if (g_rt) ALOGI("stopped (feeder joined, output released)");
    g_rt = nullptr;
}

}  // namespace audio_out
