/* Copyright 2026 Gary Lobermier. Licensed under the Apache License, Version 2.0.
 *
 * Renders the stage screen, in a window or straight to a file.
 *
 *   btui                          a window you can drive from the keyboard
 *   btui --shot out.raw           one offscreen frame, raw RGBA
 *
 * The offscreen path exists so the UI can be built and reviewed over SSH on a
 * machine with no GPU and no display, and so layout changes are diffable the
 * way the golden render made mixer changes diffable.
 *
 * The transport here is SIMULATED - a clock and a BPM, no audio. This is a
 * prototype for judging feel and legibility, and saying so in the window
 * title matters more than it sounds: a UI that looks finished invites trust
 * it has not earned yet.
 */
#include <windows.h>
#include <d3d11.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <vector>

#include "backtrack/bt_player.h"
#include "backtrack/bt_device.h"

#include "backtrack/bt_demo.h"
#include "backtrack/bt_midi.h"
#include "backtrack/bt_lightshow.h"
#include "backtrack/bt_wav.h"

#include "bt_ui.h"
#include "bt_ui_edit.h"
#include "bt_ui_start.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

/* ------------------------------------------------------------ demo data */

struct Demo { const char *title, *artist; double bpm; bool segue; const char *tuning; };
const Demo kDemo[] = {
    { "1985",                 "Bowling for Soup",  156.0, false, "E0" },
    { "Mr. Brightside",       "The Killers",       148.0, false, "E1" },
    { "Sweet Child O' Mine",  "Guns N' Roses",     125.0, false, "E1" },
    /* The drop-D song sits here on purpose: the screenshots are taken with
     * the song above playing, and a set that never changes tuning would make
     * a picture of the "pick up the other guitar" badge impossible to take. */
    { "Come As You Are",      "Nirvana",           120.0, false, "D1" },
    { "Basket Case",          "Green Day",         180.0, true , "E1" },
    { "When I Come Around",   "Green Day",         154.0, false, "E1" },
    { "Africa",               "Toto",               93.0, false, "E0" },
    { "Mr. Jones",            "Counting Crows",    139.0, false, "E0" },
    { "Semi-Charmed Life",    "Third Eye Blind",   103.0, false, "E0" },
    { "Learn to Fly",         "Foo Fighters",      136.0, false, "E0" },
    { "The Middle",           "Jimmy Eat World",   162.0, false, "E0" },
    { "All the Small Things", "blink-182",         148.0, false, "E0" },
    { "Island in the Sun",    "Weezer",            115.0, false, "E0" },
    { "Everlong",             "Foo Fighters",      158.0, false, "E0" },
    { "Song 2",               "Blur",              130.0, false, "E0" },
};

bt_setlist *make_demo_setlist() {
    const int n = (int)(sizeof(kDemo) / sizeof(kDemo[0]));
    bt_setlist *sl = (bt_setlist *)calloc(1, sizeof(bt_setlist));
    std::snprintf(sl->name, sizeof(sl->name), "Set List #1");
    sl->song = (bt_song *)calloc((size_t)n, sizeof(bt_song));
    sl->nsongs = n;
    for (int i = 0; i < n; i++) {
        bt_song &s = sl->song[i];
        std::snprintf(s.title,  sizeof(s.title),  "%s", kDemo[i].title);
        std::snprintf(s.artist, sizeof(s.artist), "%s", kDemo[i].artist);
        std::snprintf(s.tuning, sizeof(s.tuning), "%s", kDemo[i].tuning);
        /* One song carries a cue, so the screen gets reviewed with one on it. */
        if (i == 2)
            std::snprintf(s.cue, sizeof(s.cue), "%s",
                          "drums in at 24  \xc2\xb7  stop on 114, segue");
        s.tempo.seg[0].bpm = kDemo[i].bpm;
        s.tempo.nseg = 1;
        s.tempo.sig_num = 4;
        s.tempo.sig_den = 4;
        s.on_end = kDemo[i].segue ? BT_ON_END_NEXT : BT_ON_END_STOP;
        s.count_in_bars = 1;
    }
    return sl;
}

/* --------------------------------------------------------------- app */

/* Real transport where a device can be opened, simulated where one cannot.
 *
 * The simulation exists for two honest reasons: --shot renders screens on
 * machines with no audio at all, and a laptop with the interface unplugged
 * should still let you build a set list. It is never a substitute for
 * playback when playback is possible - taking a device.json and then not
 * opening a device is exactly the behaviour that made this UI misleading. */
struct App {
    bt_setlist   *sl     = nullptr;
    bt_device_cfg dev{};
    bt_player    *player = nullptr;
    bt_device    *device = nullptr;
    bool          live   = false;      /* a real stream is open */
    int32_t       selected = 0;
    bool          show_clock = false;
    char          note[200] = {0};      /* startup / failure message        */
    char          dev_name[160] = {0};  /* short name for the on-screen badge */
    char          dev_why[120]  = {0};  /* why it is not live               */
    uint64_t      xruns_seen = 0;       /* kept across a device going away  */
    char          setlist_path[BT_MAX_PATH] = {0};
    /* Holding on the playing screen after a song ends, with the next one
     * queued. Cleared by going to the set list, or by starting something. */
    bool          armed = false;

    /* Lighting. The port is machine-local; what goes down it is show design
     * and comes from the set list. */
    bt_midi      *midi = nullptr;
    char          midi_name[BT_MIDI_NAME_MAX] = {0};
    char          midi_why[160] = {0};

    bt_lightshow *show = nullptr;    /* the lighting side's cue file      */
    char          show_path[1024] = {0};
    char          show_why[200] = {0};
    bool          show_broken = false;  /* present but unreadable: do not
                                         * write over what is in it       */
    int32_t       show_matched = 0;  /* set list songs the show knows     */
    /* Which of them, for the screen. char rather than bool because
     * std::vector<bool> is a bitfield and has no array to hand out. */
    std::vector<char> song_lit;

    bt_frame      cue_last = 0;      /* playhead at the previous tick     */
    int32_t       cue_song = -1;     /* song the above belongs to         */
    int32_t       cues_fired = 0;    /* for the screen, and for debugging */
    int32_t       last_ch = -1;      /* what is showing, so a repeat does */
    int32_t       last_note = -1;    /* not toggle it back off            */
    char          cue_label[BT_MAX_CUE] = {0};
    bt_light_song own_cues = {};     /* a view onto a song's own cue array */

    /* Q taps a cue in at the current bar, armed from the lighting screen.
     *
     * Deliberately not saved anywhere. Every launch starts disarmed, because
     * the cost of the two states is lopsided: forgetting to arm it wastes a
     * run-through at rehearsal, and forgetting to disarm it puts junk cues
     * into the show during a gig. Machine config this is not - it is a mode
     * you are in for ten minutes. */
    bool          tap_cues = false;
    int32_t       tapped = 0;        /* taps not yet written to the file  */

    /* What Q just did, held on screen for a bar or two. Measured in frames
     * off the sample counter, like everything else with a duration here: a
     * wall clock would be a second source of time for no reason, and "two
     * bars" is the unit the person pressing the key is thinking in anyway.
     *
     * Tied to the song it was tapped in, and cleared by stopping, so a
     * restart cannot bring an old flash back at the bar it was pressed. */
    bt_frame      tap_flash_until = 0;
    int32_t       tap_flash_bar   = 0;
    int32_t       tap_flash_song  = -1;

    /* Open only while somebody is using "learn" on the lighting screen. The
     * answer to "what note is this look?" is in the desk, and the quickest
     * way to get it out is to press the thing and listen. */
    bt_midi_in   *listen = nullptr;
    /* A start that is waiting for the loader rather than blocking on it. */
    bool          pending_start    = false;
    bool          pending_count_in = false;
    int32_t       pending_song     = -1;
    LARGE_INTEGER pending_since    = {};
    char          device_path[BT_MAX_PATH]  = {0};

    /* Simulated fallback, used only when live is false. */
    bool          sim_playing = false;
    LARGE_INTEGER freq{}, t0{};
    double        sim_start = 0.0;

    double sim_now() const {
        LARGE_INTEGER n;
        QueryPerformanceCounter(&n);
        return sim_start + (double)(n.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
    }
};

App g_app;
bt_ui_settings g_settings;
bt_ui_start    g_start;

/* Nothing open: the start screen is showing. */
bool nothing_open() { return g_app.sl == nullptr; }

/* Defined further down, with the lighting. Declared here because the
 * transport uses them and comes first. */
void close_midi(App &a);
void reopen_midi(App &a);
void close_show(App &a);
void reopen_show(App &a, const char *setlist_path);
void lighting_resync(App &a, int32_t song_index, bt_frame at);
void lighting_tick(App &a);
const bt_light_song *lighting_song(App &a, int32_t song_index);

bool file_exists(const char *path) {
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

void audio_cb(float *const *out, int32_t nframes, void *user) {
    bt_player_render((bt_player *)user, out, nframes);
}

/* Start the selected song once it is in memory.
 *
 * bt_player_select waits for the loader, on this thread, for up to its
 * timeout. That wait is a frozen window: no redraw, no response, and from the
 * outside a key that did nothing - which is exactly what a newly added stem
 * produces, because nothing has decoded it yet. Waiting is the right
 * behaviour for the engine and the wrong behaviour for a UI, so the UI asks
 * whether the song is resident first and keeps asking until it is. */
void transport_start(App &a, bool count_in) {
    /* Whatever Q last wrote belongs to the run that is over. */
    a.tap_flash_song = -1;
    if (a.live && a.player && !bt_player_song_resident(a.player, a.selected)) {
        /* Ask for it. Without this the wait below never ends: the preload
         * window holds the current song and the next, so one played earlier
         * has been freed, and nothing loads it again until something asks.
         * Jumping backwards through a set is the normal way to hit this. */
        bt_player_request(a.player, a.selected);
        a.pending_start    = true;
        a.pending_count_in = count_in;
        a.pending_song     = a.selected;
        QueryPerformanceCounter(&a.pending_since);
        a.note[0] = '\0';
        return;
    }
    a.pending_start = false;

    if (a.live) {
        /* This used to `return` on failure and say nothing, so a stem that
         * would not load looked exactly like a dead keyboard: you pressed
         * play, and the program sat there. The player knows precisely which
         * song and why; there is no reason to keep it. */
        bt_err e = bt_player_select(a.player, a.selected);
        if (e != BT_OK) {
            int32_t bad = -1;
            bt_err le = bt_player_load_error(a.player, &bad);
            if (le != BT_OK && bad >= 0 && bad < a.sl->nsongs)
                std::snprintf(a.note, sizeof(a.note), "%s: %s",
                              a.sl->song[bad].title, bt_strerror(le));
            else if (e == BT_ERR_RANGE)
                std::snprintf(a.note, sizeof(a.note),
                              "a track is routed to a channel this device does "
                              "not have - check Edit \xe2\x86\x92 audio");
            else
                std::snprintf(a.note, sizeof(a.note), "could not start: %s",
                              bt_strerror(e));
            return;
        }
        a.note[0] = '\0';
        if (count_in) bt_player_start(a.player);
        else { bt_player_stop(a.player); bt_player_play(a.player); }
        /* The desk loads this song's cue list now, while the count-in runs,
         * so it is ready before bar 1 arrives. From wherever the playhead
         * actually is, which is the count-in for a normal start and the
         * middle of the song after a scrub. */
        lighting_resync(a, a.selected, bt_player_playhead(a.player));
        return;
    }
    const bt_song &s = a.sl->song[a.selected];
    QueryPerformanceCounter(&a.t0);
    double bpm = s.tempo.nseg ? s.tempo.seg[0].bpm : 120.0;
    int beats = s.count_in_bars * (s.tempo.sig_num > 0 ? s.tempo.sig_num : 4);
    a.sim_start = count_in ? -(beats * 60.0 / bpm) : 0.0;
    a.sim_playing = true;
}

bool transport_playing(const App &a);   /* defined below */

/* Ask the loader for whatever is selected, so browsing the set warms it.
 *
 * Only while stopped. Moving the window frees songs outside it, and
 * bt_engine_render touches no stem audio unless it is playing - which is the
 * same assumption bt_player_select already makes when it moves the window.
 * While playing, the window belongs to the transport. */
void queue_selected(App &a) {
    if (a.live && a.player && !transport_playing(a))
        bt_player_request(a.player, a.selected);
}

void transport_stop(App &a) {
    a.pending_start = false;
    a.note[0] = '\0';
    a.tap_flash_song = -1;
    if (a.live) bt_player_stop(a.player);
    else        a.sim_playing = false;
}

bool transport_playing(const App &a) {
    return a.live ? bt_player_playing(a.player) : a.sim_playing;
}

int32_t transport_current(const App &a) {
    return a.live ? bt_player_current(a.player) : a.selected;
}

/* Above fill_state because fill_state reads it. The window state the screens
 * are told about belongs with the window, but C++ only knows what it has
 * already seen, and this file is one translation unit read top to bottom. */
bool g_fullscreen = false;

void fill_state(bt_ui_state &st, App &a) {
    std::memset(&st, 0, sizeof(st));
    st.setlist     = a.sl;
    st.selected    = a.selected;
    st.show_clock  = a.show_clock;
    st.fullscreen  = g_fullscreen;
    /* Spelled out rather than calling lighting_on(), which is defined below
     * this and would not be visible here. */
    st.between_songs_ready =
        a.midi && a.show && bt_lightshow_special(a.show, "between_songs") != nullptr;
    st.tap_armed = a.tap_cues;
    st.sample_rate = a.dev.sample_rate > 0 ? a.dev.sample_rate : 48000;
    st.playing     = transport_playing(a);
    st.armed       = a.armed && !st.playing;
    st.armed_song  = a.selected;
    st.loading     = a.pending_start;
    st.loading_song = a.pending_song;

    int32_t cur = transport_current(a);
    if (cur < 0) cur = 0;
    if (cur >= a.sl->nsongs) cur = a.sl->nsongs - 1;
    st.current = cur;
    if (a.sl->nsongs == 0) return;

    const bt_song &s = a.sl->song[cur];
    st.bpm           = s.tempo.nseg ? s.tempo.seg[0].bpm : 120.0;
    st.beats_per_bar = s.tempo.sig_num > 0 ? s.tempo.sig_num : 4;

    st.playhead = a.live ? bt_player_playhead(a.player)
                         : (bt_frame)((a.sim_playing ? a.sim_now() : 0.0) * st.sample_rate);

    /* Beat position comes from the same tempo map the click is generated
     * from, so the number on screen and the click in the ears cannot
     * disagree. */
    st.beat = bt_tempo_frame_beat(&s.tempo, st.playhead, st.sample_rate);
    if (st.beat < 0) {
        st.count_in_left = (int32_t)(-st.beat);
        int n = st.beats_per_bar;
        int m = (int)(st.beat % n);
        if (m < 0) m += n;
        st.beat_in_bar = m;
        st.bar = 0;
    } else {
        st.bar         = (int32_t)(st.beat / st.beats_per_bar) + 1;
        st.beat_in_bar = (int32_t)(st.beat % st.beats_per_bar);
    }

    /* Lighting, for the play screen: the look showing and the change coming.
     *
     * Worked out from the playhead every frame rather than remembered from
     * what was last sent. Two reasons. It is then right after a seek and
     * right for a laptop with no MIDI port open at all - somebody building a
     * show at the kitchen table sees the same labels they will see on stage.
     * And a derived value cannot drift out of step with the stage the way a
     * second copy of the same fact eventually does. */
    const bt_light_song *ls = lighting_song(a, cur);
    if (ls && ls->nev > 0) {
        st.cue_any = true;
        const int32_t look = bt_light_look_at(ls, &s, st.playhead, st.sample_rate);
        if (look >= 0 && ls->ev[look].label[0]) st.cue_now = ls->ev[look].label;
        const int32_t next = bt_light_next_at(ls, &s, st.playhead, st.sample_rate);
        if (next >= 0) {
            st.cue_more     = true;
            st.cue_next_bar = ls->ev[next].bar;
            if (ls->ev[next].label[0]) st.cue_next = ls->ev[next].label;
        }
    }

    /* A tap is confirmed for two bars of this song's own tempo. */
    if (a.tap_flash_song == cur && st.playing && st.playhead < a.tap_flash_until) {
        st.tap_flash     = true;
        st.tap_flash_bar = a.tap_flash_bar;
    }

    /* Where we are inside the current beat. From the two beat positions
     * either side of the playhead, which is the arithmetic the click is
     * generated with - never a wall clock, and never accumulated. */
    {
        const bt_frame b0 = bt_tempo_beat_frame(&s.tempo, st.beat, st.sample_rate);
        const bt_frame b1 = bt_tempo_beat_frame(&s.tempo, st.beat + 1,
                                                st.sample_rate);
        st.beat_phase = b1 > b0 ? (float)((double)(st.playhead - b0) /
                                          (double)(b1 - b0))
                                : 0.0f;
        if (st.beat_phase < 0.0f) st.beat_phase = 0.0f;
        if (st.beat_phase > 1.0f) st.beat_phase = 1.0f;
    }

    st.elapsed_sec = (double)st.playhead / st.sample_rate;
    st.total_sec   = (double)bt_song_length(&s, st.sample_rate) / st.sample_rate;

    /* How far off the segue is, for the warning the screen gives.
     *
     * Only for a song that actually runs into another one: on_end says
     * segue, there is a next song to run into - the last song in a set
     * stops whatever it says - and something says where this one ends. A
     * click-only song with no length has no end to count towards, and
     * counting towards one that does not exist is how you get a warning
     * that never arrives. */
    st.segue_bars = -1.0f;
    if (st.playing && st.playhead >= 0 && st.total_sec > 0.0 &&
        s.on_end == BT_ON_END_NEXT && cur + 1 < a.sl->nsongs && st.bpm > 0.0) {
        const double bar_sec = st.beats_per_bar * 60.0 / st.bpm;
        const double left    = (st.total_sec - st.elapsed_sec) / bar_sec;
        if (left >= 0.0 && left < 1000.0) st.segue_bars = (float)left;
    }
    st.xruns       = a.live ? bt_device_xruns(a.device) : a.xruns_seen;
    st.device_live = a.live;
    st.device_name = a.dev_name[0] ? a.dev_name : nullptr;
    st.device_note = a.dev_why[0] ? a.dev_why
                   : (a.note[0]   ? a.note : nullptr);
}

/* ----------------------------------------------------------- d3d11 bits */

ID3D11Device        *g_dev = nullptr;
ID3D11DeviceContext *g_ctx = nullptr;
IDXGISwapChain      *g_swap = nullptr;
ID3D11RenderTargetView *g_rtv = nullptr;

bool make_device(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    D3D_FEATURE_LEVEL fl;
    /* Hardware if there is any; WARP otherwise, which is what makes this run
     * on a VM with a Basic Display Adapter. */
    const D3D_DRIVER_TYPE types[] = { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP };
    for (D3D_DRIVER_TYPE t : types) {
        if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(
                nullptr, t, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                &sd, &g_swap, &g_dev, &fl, &g_ctx)))
            return true;
    }
    return false;
}

void make_rtv() {
    ID3D11Texture2D *back = nullptr;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    if (!back) return;
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}

void drop_rtv() { if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; } }

bt_ui_edit g_edit;
bool g_editing = false;
bool g_quit = false;

void toggle_fullscreen(HWND hwnd) {
    static RECT saved{};
    static DWORD saved_style = 0;
    static bool saved_maximized = false;
    if (!g_fullscreen) {
        /* Asked before the style changes, because once it is WS_POPUP there
         * is nothing left to ask. */
        saved_maximized = IsZoomed(hwnd) != FALSE;
        GetWindowRect(hwnd, &saved);
        saved_style = (DWORD)GetWindowLongPtr(hwnd, GWL_STYLE);
        MONITORINFO mi = { sizeof(mi) };
        GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowLongPtr(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
        g_fullscreen = true;
    } else {
        SetWindowLongPtr(hwnd, GWL_STYLE, saved_style);
        if (saved_maximized) {
            /* Hand it back to Windows rather than placing it by hand.
             *
             * The program now starts maximized, so this is the common path,
             * not the exotic one. Restoring WS_MAXIMIZE together with an
             * explicit position and size asks for a window that claims to be
             * maximized at coordinates somebody wrote down - and what you get
             * then is up to Windows. ShowWindow does not need the rect and
             * cannot disagree with itself, so there is no edge case left to
             * depend on. */
            SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
            ShowWindow(hwnd, SW_MAXIMIZE);
        } else {
            SetWindowPos(hwnd, HWND_TOP, saved.left, saved.top,
                         saved.right - saved.left, saved.bottom - saved.top,
                         SWP_FRAMECHANGED);
        }
        g_fullscreen = false;
    }
}

void close_set() {
    App &a = g_app;
    g_start.rescan = true;      /* the folder may have changed since last time */
    close_midi(a);
    close_show(a);
    if (a.listen) { bt_midi_in_close(a.listen); a.listen = nullptr; }
    if (a.device) { bt_device_stop(a.device); bt_device_close(a.device); a.device = nullptr; }
    if (a.player) { bt_player_destroy(a.player); a.player = nullptr; }
    if (a.sl)     { bt_setlist_free(a.sl); a.sl = nullptr; }
    /* The editor borrows the set list; it must not outlive it. */
    g_edit.sl = nullptr;
    g_edit.dev = nullptr;
    g_edit.song = 0;
    g_edit.track = -1;
    g_edit.peaks_song = g_edit.peaks_track = -1;
    g_edit.peaks_src = nullptr;
    g_edit.last_sig = 0;
    g_editing = false;
    a.live = false;
    a.selected = 0;
    a.dev_name[0] = a.dev_why[0] = '\0';
}

void reopen_audio(HWND hwnd);

/* ---- lighting ---------------------------------------------------------
 *
 * Cues are sent from here, on the UI thread, and never from the audio
 * callback: sending MIDI is a syscall. A frame of jitter is about 16 ms and
 * DMX refreshes at around 44 Hz, so nothing downstream can tell.
 */

/* ---- lighting ---------------------------------------------------------
 *
 * The show belongs to the lighting project: it decides what every look is,
 * which bar each section starts on, and which note means which look, and
 * bakes all of that into a cue file. Everything here does is send the note
 * when the playhead reaches the bar. docs/lighting-contract.md is the
 * agreement, and neither side may change it alone.
 *
 * Every event is absolute - "show look number N" - so there is no cue list
 * position to keep in step with and nothing to resync. A song that is
 * skipped, restarted or scrubbed cannot leave the desk out of step.
 *
 * Sent from this thread and never from the audio callback: sending MIDI is a
 * syscall. The playhead is a sample counter, so cues land within a frame of
 * the bar - about 16 ms, inside what the contract asks for.
 */

bool lighting_on(const App &a) { return a.midi && a.show; }

void close_midi(App &a) {
    if (a.midi) { bt_midi_close(a.midi); a.midi = nullptr; }
    a.midi_name[0] = '\0';
}

/* Which port: the cue file says, because the show was built for it. A
 * midi_out in device.json overrides that, for a machine whose loopMIDI port
 * is named something else. */
const char *lighting_port_name(const App &a) {
    if (a.dev.midi_out[0]) return a.dev.midi_out;      /* this machine says */
    if (a.show && a.show->port[0]) return a.show->port; /* the cue file says */
    return "";
}

/* Failing is not fatal and says why. A gig without lights is a gig; a gig
 * that will not start because a MIDI port moved is not. */
void reopen_midi(App &a) {
    close_midi(a);
    a.midi_why[0] = '\0';

    const char *want = lighting_port_name(a);
    if (!*want) return;

    const int32_t idx = bt_midi_find(want);
    if (idx < 0) {
        std::snprintf(a.midi_why, sizeof(a.midi_why),
                      "no MIDI port matching \"%s\"", want);
        return;
    }
    bt_midi_info info;
    if (bt_midi_get(idx, &info) != BT_OK) std::memset(&info, 0, sizeof(info));

    bt_err e = bt_midi_open(idx, &a.midi);
    if (e != BT_OK) {
        std::snprintf(a.midi_why, sizeof(a.midi_why),
                      "could not open %s: %s", info.name, bt_strerror(e));
        return;
    }
    std::snprintf(a.midi_name, sizeof(a.midi_name), "%s", info.name);
}

void close_show(App &a) {
    if (a.show) { bt_lightshow_free(a.show); a.show = nullptr; }
    a.show_why[0] = '\0';
    a.show_path[0] = '\0';
    a.show_broken = false;
    a.show_matched = 0;
    a.song_lit.clear();
    a.cue_label[0] = '\0';
    a.last_ch = a.last_note = -1;
}

/* The cue file lives beside setlist.json, so a set list folder copied to the
 * backup laptop takes its lighting with it. Absent is the ordinary case and
 * not an error; present but unreadable is worth a line on screen. */
void reopen_show(App &a, const char *setlist_path) {
    close_show(a);
    if (!setlist_path || !*setlist_path) return;

    char path[1024];
    std::snprintf(path, sizeof(path), "%s", setlist_path);
    char *slash = std::strrchr(path, '\\');
    char *fwd   = std::strrchr(path, '/');
    if (fwd > slash) slash = fwd;
    if (slash) slash[1] = '\0'; else path[0] = '\0';
    std::strncat(path, "lighting_cues.json", sizeof(path) - std::strlen(path) - 1);

    std::snprintf(a.show_path, sizeof(a.show_path), "%s", path);

    FILE *probe = std::fopen(path, "rb");
    if (!probe) {
        /* No cue file. Lighting still works: adding a cue creates one. */
        bt_lightshow *fresh = nullptr;
        static const char *empty =
            "{\"format\":\"" BT_LIGHTSHOW_FORMAT "\",\"songs\":[]}";
        if (bt_lightshow_load_mem(empty, std::strlen(empty), &fresh, nullptr) == BT_OK)
            a.show = fresh;
        return;
    }
    std::fclose(probe);

    int line = 0;
    bt_err e = bt_lightshow_load_file(path, &a.show, &line);
    if (e != BT_OK) {
        a.show = nullptr;
        /* There is a file and we could not read it. Editing would mean
         * writing over a show somebody built, so the editor stays shut. */
        a.show_broken = true;
        if (e == BT_ERR_SCHEMA)
            std::snprintf(a.show_why, sizeof(a.show_why),
                          "lighting_cues.json is not format %s - ignoring it",
                          BT_LIGHTSHOW_FORMAT);
        else
            std::snprintf(a.show_why, sizeof(a.show_why),
                          "lighting_cues.json line %d: %s", line, bt_strerror(e));
        return;
    }
    /* Cues used to be able to live in setlist.json. They have one home now,
     * so anything found there moves across rather than being dropped on the
     * next save. One way, once: after this they are the cue file's. */
    if (a.sl) {
        int32_t moved = 0;
        for (int32_t i = 0; i < a.sl->nsongs; i++) {
            bt_song &sg = a.sl->song[i];
            if (sg.nlight_cues <= 0) continue;
            for (int32_t k = 0; k < sg.nlight_cues; k++) {
                bt_light_event *dst = nullptr;
                if (bt_lightshow_add_cue(a.show, sg.title, &dst) != BT_OK) break;
                *dst = sg.light_cue[k];
                moved++;
            }
            sg.nlight_cues = 0;
        }
        if (moved > 0)
            std::snprintf(a.show_why, sizeof(a.show_why),
                          "%d cue(s) moved from the set list into "
                          "lighting_cues.json - save to keep them there",
                          moved);
    }

    /* How many of the set list's songs the show knows about. A title that
     * drifted between the two files shows up here and nowhere else. */
    if (a.sl) {
        a.song_lit.assign((size_t)a.sl->nsongs, 0);
        for (int32_t i = 0; i < a.sl->nsongs; i++) {
            const bool lit = bt_lightshow_find(a.show, a.sl->song[i].title) != nullptr;
            a.song_lit[(size_t)i] = lit ? 1 : 0;
            if (lit) a.show_matched++;
        }
    }
}

/* QLC+'s buttons toggle, so sending the note of the look that is already
 * showing would switch it off. Tracked as a channel and note together: looks
 * are on channel 1 and specials on 16, and note 37 on one is not the same
 * button as note 37 on the other. */
void lighting_send(App &a, int32_t ch, int32_t note, bool is_look,
                   const char *label) {
    if (!a.midi || ch < 1 || ch > 16 || note < 0 || note > 127) return;
    if (is_look && ch == a.last_ch && note == a.last_note) return;

    /* The cue file carries its own; cues typed in go out at full, which is
     * what a desk triggering on note-on wants and what every desk ignores. */
    int32_t vel = a.show ? a.show->velocity : 127;
    if (vel < 1 || vel > 127) vel = 127;
    bt_midi_trigger(a.midi, ch, note, vel);

    a.last_ch = ch;
    a.last_note = note;
    a.cues_fired++;
    if (label && *label) std::snprintf(a.cue_label, sizeof(a.cue_label), "%s", label);
}

/* An explicit press, not a cue - §6 of the contract, where the note lives in
 * the cue file's `specials` because this program has no idea what one means.
 *
 * Never suppressed. This gets pressed when the lights are somewhere wrong,
 * and "that look is already showing" is exactly the case where QLC+'s toggle
 * does the useful thing: it switches the look off, which is the blackout the
 * hand was reaching for. What is showing has to follow that - if the note we
 * just sent is the note that was already up, nothing is up now, and claiming
 * otherwise would suppress the next cue that tried to restore it. */
bool lighting_special(App &a, const char *which) {
    if (!a.midi || !a.show) return false;
    const bt_light_special *sp = bt_lightshow_special(a.show, which);
    if (!sp || sp->note < 0) return false;

    const bool was_showing = (sp->ch == a.last_ch && sp->note == a.last_note);
    lighting_send(a, sp->ch, sp->note, false, which);
    if (was_showing) { a.last_ch = -1; a.last_note = -1; }
    return true;
}

void lighting_event(App &a, const bt_light_event &ev) {
    lighting_send(a, ev.ch, ev.note, ev.kind == BT_LIGHT_LOOK, ev.label);
}

/* Where this song's cues come from. The generated file wins for any song it
 * names, because that is the show somebody built; a song it does not name -
 * one just added, or a set list with no cue file at all - uses the cues typed
 * into it. Same type either way, so nothing downstream knows the difference.
 *
 * The returned view points into `a`, and is good until the set list or the
 * show is reloaded. */
const bt_light_song *lighting_song(App &a, int32_t song_index) {
    if (!a.show || !a.sl || song_index < 0 || song_index >= a.sl->nsongs)
        return nullptr;
    /* One source. Cues live in the cue file, the way a song's tempo lives in
     * setlist.json, so there is nothing to reconcile and no rule to explain. */
    return bt_lightshow_find(a.show, a.sl->song[song_index].title);
}

/* Starting, or landing anywhere after a jump. One question: what should the
 * stage look like here. The hits that were missed stay missed. */
void lighting_resync(App &a, int32_t song_index, bt_frame at) {
    if (!lighting_on(a)) return;
    const bt_light_song *ls = lighting_song(a, song_index);
    a.cue_song = song_index;
    a.cue_last = at;
    if (!ls) return;

    const bt_song &s  = a.sl->song[song_index];
    const int32_t sr  = a.dev.sample_rate > 0 ? a.dev.sample_rate : 48000;
    const int32_t idx = bt_light_look_at(ls, &s, at, sr);
    if (idx >= 0) lighting_event(a, ls->ev[idx]);
}

void lighting_tick(App &a) {
    if (!lighting_on(a) || !a.player) return;

    const int32_t song = bt_player_current(a.player);
    if (song < 0 || song >= a.sl->nsongs) return;
    const bt_frame now = bt_player_playhead(a.player);

    /* A song change the transport made on its own - a segue. */
    if (song != a.cue_song) { lighting_resync(a, song, now); return; }

    /* The playhead went backwards without anyone saying so. */
    if (now < a.cue_last) { lighting_resync(a, song, now); return; }

    const bt_light_song *ls = lighting_song(a, song);
    if (!ls) { a.cue_last = now; return; }

    const bt_song &s = a.sl->song[song];
    const int32_t sr = a.dev.sample_rate > 0 ? a.dev.sample_rate : 48000;
    int32_t idx[64];
    const int32_t n = bt_light_events_between(ls, &s, a.cue_last, now, sr,
                                              idx, 64);
    for (int32_t i = 0; i < n; i++) lighting_event(a, ls->ev[idx[i]]);
    a.cue_last = now;
}

/* Q on the play screen: a cue at the bar the playhead is in.
 *
 * The bar you are *in*, rounded down, not the nearest one. A person presses
 * this having heard the section change, which is a couple of hundred
 * milliseconds after the downbeat - so the bar containing the press is the
 * bar they meant, and rounding to nearest would put half the taps a bar
 * early.
 *
 * Channel 16, note 85 and a label saying where it came from. A real note on
 * the desk rather than a placeholder that would fail silently - but one the
 * show deliberately maps to a hit that changes nothing, so a tap left in by
 * accident does not take the stage somewhere it should not be. It used to be
 * note 37, the between-songs note, which was real in the same way and a long
 * way from harmless: the first forgotten tap threw the stage to the
 * between-songs look mid-song. These exist to be edited either way, and the
 * label says so in the table.
 *
 * Which note is inert is a property of the show, not of this program, so the
 * number is only right for the rig it was chosen for. The durable version of
 * this is a named entry in the cue file's `specials`, read rather than
 * compiled in - a contract change, and not one to make on one side.
 *
 * Nothing is sent here. The new cue's frame is at or before the playhead, so
 * cue_last is pushed past it to keep the next tick from firing the thing
 * that was just written down. */
void tap_cue(App &a) {
    if (!a.show || a.show_broken || !a.sl || !a.player) return;
    if (!transport_playing(a)) return;

    const int32_t song = bt_player_current(a.player);
    if (song < 0 || song >= a.sl->nsongs) return;
    const bt_song &s = a.sl->song[song];

    const int32_t sr = a.dev.sample_rate > 0 ? a.dev.sample_rate : 48000;
    /* Tapping during the count-in is as reasonable as anywhere else, and
     * lands on bar 0 and below exactly as a typed-in count-in cue does. */
    const int32_t bar = bt_light_bar_at(&s, bt_player_playhead(a.player), sr);

    bt_light_event *ev = nullptr;
    const bt_err e = bt_lightshow_add_cue(a.show, s.title, &ev);
    if (e != BT_OK || !ev) return;

    ev->bar  = bar;
    ev->ch   = 16;
    ev->note = 85;
    /* A hit, not a look. A tap left in the file would otherwise be the most
     * recent look at every bar after it, so scrubbing back into that part of
     * the song would send the placeholder instead of restoring the look that
     * was really running. A hit is skipped by that restore entirely, which
     * is the whole reason the kind exists. Tick it off in the cue table when
     * the cue gets its real note. */
    ev->kind = BT_LIGHT_HIT;
    std::snprintf(ev->label, sizeof(ev->label), "Added by hotkey q");

    bt_lightshow_sort_song(a.show, s.title, -1);
    a.tapped++;

    /* Say so on screen. Two bars at this song's tempo: long enough to read
     * while playing, short enough that the next press is plainly a new one
     * rather than the same message still sitting there. */
    const double bpm = s.tempo.nseg ? s.tempo.seg[0].bpm : 120.0;
    const int32_t sig = s.tempo.sig_num > 0 ? s.tempo.sig_num : 4;
    a.tap_flash_bar   = bar;
    a.tap_flash_song  = song;
    a.tap_flash_until = bt_player_playhead(a.player)
                      + (bt_frame)(2.0 * sig * 60.0 / bpm * sr);

    /* Do not fire what was just written down. */
    const bt_light_song *ls = bt_lightshow_find(a.show, s.title);
    if (ls) {
        for (int32_t i = 0; i < ls->nev; i++) {
            if (ls->ev[i].bar != bar) continue;
            const bt_frame f = bt_light_event_frame(&s, &ls->ev[i], sr);
            if (f > a.cue_last) a.cue_last = f;
        }
    }
}

/* Load a set list and bring up audio for it. device.json defaults to sitting
 * beside the set list, which is where the folder-is-one-unit rule puts it. */
bool open_set(HWND hwnd, const char *setlist_path, const char *device_path) {
    App &a = g_app;
    close_set();

    int line = 0;
    bt_setlist *sl = nullptr;
    bt_err e = bt_setlist_load_file(setlist_path, &sl, &line);
    if (e != BT_OK) {
        std::snprintf(g_start.status, sizeof(g_start.status),
                      "%s: %s (line %d)", setlist_path, bt_strerror(e), line);
        return false;
    }
    a.sl = sl;
    std::snprintf(a.setlist_path, sizeof(a.setlist_path), "%s", setlist_path);

    /* Where routing comes from, most specific first:
     *   1. --device, when someone asked for a particular file
     *   2. a device.json in the set list folder, which is what every version
     *      before this wrote, and is still how you pin one set to odd routing
     *   3. the machine's own, in %APPDATA% - the normal case, because the
     *      interface belongs to the laptop and not to any one set list
     * Nothing found means the built-in defaults, which are now good ones. */
    char dpath[BT_MAX_PATH];
    char beside[BT_MAX_PATH];
    std::snprintf(beside, sizeof(beside), "%s", setlist_path);
    {
        char *slash = std::strrchr(beside, '\\');
        char *fwd   = std::strrchr(beside, '/');
        if (fwd && (!slash || fwd > slash)) slash = fwd;
        if (slash) std::snprintf(slash + 1, sizeof(beside) - (size_t)(slash + 1 - beside),
                                 "device.json");
        else std::snprintf(beside, sizeof(beside), "device.json");
    }

    if (device_path && *device_path) {
        std::snprintf(dpath, sizeof(dpath), "%s", device_path);
    } else if (file_exists(beside)) {
        std::snprintf(dpath, sizeof(dpath), "%s", beside);
    } else if (!bt_ui_machine_device_path(dpath, sizeof(dpath))) {
        std::snprintf(dpath, sizeof(dpath), "%s", beside);
    }

    std::snprintf(a.device_path, sizeof(a.device_path), "%s", dpath);

    bt_device_cfg_defaults(&a.dev);
    a.dev.buffer_frames = 512;
    a.dev.sample_rate   = 48000;
    std::snprintf(a.dev.api, sizeof(a.dev.api), "WASAPI");
    int dline = 0;
    bt_device_cfg_load_file(dpath, &a.dev, &dline);   /* defaults stand if absent */

    int32_t nch = 0;
    for (int32_t i = 0; i < a.dev.nbuses; i++)
        for (int32_t k = 0; k < a.dev.bus[i].nch; k++)
            if (a.dev.bus[i].ch[k] + 1 > nch) nch = a.dev.bus[i].ch[k] + 1;
    if (nch <= 0) nch = 2;

    bt_player_cfg pc = { a.dev.sample_rate, nch, a.dev.buffer_frames, 1, 30000 };
    if (bt_player_create(&pc, a.sl, &a.dev, &a.player) != BT_OK ||
        bt_player_select(a.player, 0) != BT_OK) {
        std::snprintf(g_start.status, sizeof(g_start.status),
                      "could not prepare \"%s\" - check its stems with the "
                      "validation screen", setlist_path);
        close_set();
        return false;
    }

    g_edit.sl  = a.sl;
    g_edit.dev = &a.dev;
    g_edit.can_save = true;
    g_edit.can_save_device = true;
    g_edit.song = 0;
    g_edit.screen = bt_edit_screen::setlist;
    std::snprintf(g_edit.path, sizeof(g_edit.path), "%s", setlist_path);
    std::snprintf(g_edit.device_path, sizeof(g_edit.device_path), "%s", dpath);

    reopen_audio(hwnd);
    reopen_show(a, setlist_path);
    reopen_midi(a);
    bt_ui_settings_touch(g_settings, setlist_path, dpath);
    g_start.status[0] = '\0';
    return true;
}

/* Render a song, or the whole set, to a WAV file.
 *
 * This is btrender's job done in-process. It renders through a second,
 * offline player rather than the live one, so exporting cannot disturb what
 * is bound for playback - and it is only reachable while stopped anyway. */
bool export_wav(const char *path, bool whole_set) {
    App &a = g_app;
    if (!a.sl || a.sl->nsongs == 0) return false;

    int32_t nch = 0;
    for (int32_t i = 0; i < a.dev.nbuses; i++)
        for (int32_t k = 0; k < a.dev.bus[i].nch; k++)
            if (a.dev.bus[i].ch[k] + 1 > nch) nch = a.dev.bus[i].ch[k] + 1;
    if (nch <= 0) return false;

    const int32_t block = 1024;
    bt_player_cfg pc = { a.dev.sample_rate, nch, block, 1, 30000 };
    bt_player *p = nullptr;
    if (bt_player_create(&pc, a.sl, &a.dev, &p) != BT_OK) return false;

    int32_t first = whole_set ? 0 : g_edit.song;
    if (first < 0 || first >= a.sl->nsongs) first = 0;
    if (bt_player_select(p, first) != BT_OK) { bt_player_destroy(p); return false; }

    bt_frame cap = (bt_frame)a.dev.sample_rate * 60 * 30;   /* a guard, not a limit */
    bt_frame len = 0;
    float **buf = (float **)calloc((size_t)nch, sizeof(float *));
    bt_frame have = 1 << 16;
    for (int32_t c = 0; c < nch; c++) buf[c] = (float *)calloc((size_t)have, sizeof(float));

    bt_player_start(p);
    float *win[BT_MAX_OUT_CH];
    bool done = false;
    while (!done && len < cap) {
        if (len + block > have) {
            bt_frame grown = have * 2;
            for (int32_t c = 0; c < nch; c++) {
                float *q = (float *)realloc(buf[c], (size_t)grown * sizeof(float));
                if (!q) { done = true; break; }
                memset(q + have, 0, (size_t)(grown - have) * sizeof(float));
                buf[c] = q;
            }
            if (done) break;
            have = grown;
        }
        for (int32_t c = 0; c < nch; c++) win[c] = buf[c] + len;
        bt_player_render(p, win, block);
        len += block;

        bt_tick_result t = BT_TICK_IDLE;
        if (bt_player_tick(p, &t) != BT_OK) break;
        if (t == BT_TICK_SONG_ENDED) {
            if (whole_set && bt_player_current(p) + 1 < bt_player_count(p)) {
                if (bt_player_next(p) != BT_OK) break;
                bt_player_play(p);
            } else {
                done = true;
            }
        }
    }

    bt_err e = bt_wav_write_file(path, (const float *const *)buf, nch,
                                 a.dev.sample_rate, len);
    for (int32_t c = 0; c < nch; c++) free(buf[c]);
    free(buf);
    bt_player_destroy(p);
    return e == BT_OK;
}

/* Open (or re-open) the stream from whatever g_app.dev currently says.
 * Startup and the routing editor both come through here, so there is one
 * description of what "open the audio" means. */
/* The product name first, because that is what a taskbar button shows when
 * there is no room for the rest of it. */
void set_title(HWND hwnd, const char *detail) {
    wchar_t w[320];
    if (detail && *detail) {
        char buf[320];
        std::snprintf(buf, sizeof(buf), "BackingTrackLive  -  %s", detail);
        MultiByteToWideChar(CP_UTF8, 0, buf, -1, w, 320);
    } else {
        wcscpy_s(w, 320, L"BackingTrackLive");
    }
    SetWindowTextW(hwnd, w);
}

void reopen_audio(HWND hwnd) {
    App &a = g_app;

    if (a.device) {
        bt_device_stop(a.device);
        bt_device_close(a.device);
        a.device = nullptr;
    }
    a.live = false;
    a.dev_why[0] = '\0';

    int32_t nch = 0;
    for (int32_t i = 0; i < a.dev.nbuses; i++)
        for (int32_t k = 0; k < a.dev.bus[i].nch; k++)
            if (a.dev.bus[i].ch[k] + 1 > nch) nch = a.dev.bus[i].ch[k] + 1;

    if (!a.player || nch <= 0) {
        std::snprintf(a.dev_why, sizeof(a.dev_why), "no buses defined");
        return;
    }

    const char *want = (a.dev.device[0] && std::strcmp(a.dev.device, "default") != 0)
                     ? a.dev.device : nullptr;
    int32_t idx = bt_device_best(want, a.dev.api[0] ? a.dev.api : nullptr);
    if (idx == BT_DEVICE_DEFAULT && (want || a.dev.api[0])) {
        std::snprintf(a.dev_why, sizeof(a.dev_why), "no device matching that name and API");
        return;
    }

    bt_device_open_cfg oc = { idx, nch, a.dev.sample_rate, a.dev.buffer_frames };
    bt_err e = bt_device_open(&oc, audio_cb, a.player, &a.device);
    if (e != BT_OK || bt_device_start(a.device) != BT_OK) {
        std::snprintf(a.dev_why, sizeof(a.dev_why), "could not open: %s", bt_strerror(e));
        bt_device_close(a.device);
        a.device = nullptr;
        return;
    }

    a.live = true;
    bt_device_info di;
    if (bt_device_get(idx, &di) != BT_OK) std::memset(&di, 0, sizeof(di));
    std::snprintf(a.dev_name, sizeof(a.dev_name), "%s  \xc2\xb7  %s",
                  di.name[0] ? di.name : "default", di.api);

    set_title(hwnd, a.dev_name);
}

void on_key(HWND hwnd, WPARAM key) {
    App &a = g_app;

    /* With nothing open there is no transport to drive; the start screen is
     * mouse-driven and the keys would act on a set list that is not there. */
    if (nothing_open()) {
        if (key == VK_F11) toggle_fullscreen(hwnd);
        return;
    }

    if (g_editing) {
        if (key == VK_F11) { toggle_fullscreen(hwnd); return; }
        if (key == 'E' && !ImGui::GetIO().WantTextInput) {
            if (transport_playing(a)) transport_stop(a);   /* the audition */
            g_editing = false;
            return;
        }
        bt_ui_edit_key(g_edit, (int)key);
        return;
    }

    /* Armed: stopped, holding the playing screen with the next song queued. */
    if (a.armed) {
        switch (key) {
        case VK_UP:
            if (a.selected > 0) { a.selected--; queue_selected(a); }
            return;
        case VK_DOWN:
            if (a.selected + 1 < a.sl->nsongs) { a.selected++; queue_selected(a); }
            return;
        case 'L':
        case VK_ESCAPE:
            a.armed = false;              /* back to the set list */
            return;
        case VK_SPACE:
        case VK_RETURN:
            a.armed = false;
            transport_start(a, key == VK_SPACE);
            return;
        case 'E':
            a.armed = false;
            break;                        /* fall through to the normal keys */
        default:
            break;
        }
    }

    switch (key) {
    case VK_ESCAPE:
        /* ESC never quits. It used to, and a key that close to the rest of
         * the transport should not be able to end the show - there is no
         * confirmation that would make that safe at 11pm. Leaving fullscreen
         * is all it does here; the window's close button still works. */
        if (g_fullscreen) toggle_fullscreen(hwnd);
        break;
    case VK_SPACE:
        if (transport_playing(a)) transport_stop(a);
        else                      transport_start(a, true);
        break;
    case VK_RETURN:
        if (!transport_playing(a)) transport_start(a, false);  /* no count-in */
        break;
    case VK_UP:
        /* Browsing is a stopped-only activity. While playing, the set list is
         * not on screen, so moving a selection you cannot see and then having
         * space jump somewhere unexpected is the worst of both. */
        if (!transport_playing(a) && a.selected > 0) { a.selected--; queue_selected(a); }
        break;
    case VK_DOWN:
        if (!transport_playing(a) && a.selected + 1 < a.sl->nsongs) { a.selected++; queue_selected(a); }
        break;
    case 'N':
        /* The deliberate way to move on mid-song: explicit, one key, and it
         * does not depend on a selection you cannot see. */
        if (a.selected + 1 < a.sl->nsongs) {
            a.selected++;
            if (transport_playing(a)) transport_start(a, false);
        }
        break;
    case 'B':
        /* The bail-out, and the reason it exists: the band is out of sync
         * with the click, somebody presses space, and the lights stay on
         * whatever the song left up - deliberately, because the room has no
         * idea anything happened. This is how they get back to the
         * between-songs look in one press, without the laptop.
         *
         * Allowed while playing too. The next cue takes over at its bar,
         * which is right: a song that is still running should still light
         * itself. */
        lighting_special(a, "between_songs");
        break;
    case 'Q':
        /* Tap a cue in where you are, while the band plays it.
         *
         * Finding the bar a look should change on means playing the song and
         * listening for it; typing bar numbers into a table afterwards means
         * guessing, or counting bars off a stopwatch. This puts a cue at the
         * bar the playhead is in, so a run-through leaves behind the
         * skeleton of a show to give real notes to later.
         *
         * It sends nothing. The cue is an entry in the file, not a trigger -
         * pressing this during a song must not change what the stage is
         * doing, which is the whole reason it is safe to press.
         *
         * Off unless armed on the lighting screen, and armed is never
         * remembered across a launch: an unarmed stray press at a gig is a
         * key that does nothing, which is what it should be. */
        if (a.tap_cues) tap_cue(a);
        break;
    case 'C':
        a.show_clock = !a.show_clock;
        break;
    case 'E':
        /* Blocked while playing, deliberately: the one thing worse than a
         * fiddly editor is one that can appear over a performance. */
        if (!transport_playing(a)) g_editing = !g_editing;
        break;
    case VK_F11:
        toggle_fullscreen(hwnd);
        break;
    default: break;
    }
}

LRESULT WINAPI wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
    case WM_SIZE:
        if (g_dev && wp != SIZE_MINIMIZED) {
            drop_rtv();
            g_swap->ResizeBuffers(0, (UINT)LOWORD(lp), (UINT)HIWORD(lp),
                                  DXGI_FORMAT_UNKNOWN, 0);
            make_rtv();
        }
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        on_key(hwnd, wp);
        return 0;
    case WM_DESTROY:
        g_quit = true;
        PostQuitMessage(0);
        return 0;
    default: break;
    }
    /* W, not the generic macro. The class is registered with
     * RegisterClassExW, so this window is Unicode; DefWindowProcA would read
     * the Unicode WM_SETTEXT as ANSI and stop at the first zero byte, which
     * is why the title bar used to read "B". */
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void load_font() {
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 48.0f))
        io.Fonts->AddFontDefault();
}

/* -------------------------------------------------------- offscreen path */

int run_shot(const char *out, int w, int h, const char *state, int song, int bar) {
    const bool armed_shot = !std::strcmp(state, "armed");
    D3D_FEATURE_LEVEL fl;
    ID3D11Device *dev = nullptr; ID3D11DeviceContext *ctx = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                 nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx))) {
        std::fprintf(stderr, "WARP device failed\n"); return 1;
    }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *rt = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    dev->CreateTexture2D(&td, nullptr, &rt);
    dev->CreateRenderTargetView(rt, nullptr, &rtv);

    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *stg = nullptr;
    dev->CreateTexture2D(&td, nullptr, &stg);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().DisplaySize = ImVec2((float)w, (float)h);
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    load_font();
    ImGui_ImplDX11_Init(dev, ctx);

    bt_setlist *sl = make_demo_setlist();
    bt_ui_state st = {};
    st.setlist = sl; st.current = song; st.selected = song;
    st.sample_rate = 48000; st.beats_per_bar = 4;
    st.bpm = sl->song[song].tempo.seg[0].bpm;
    st.bar = bar; st.beat_in_bar = 2;
    st.elapsed_sec = 134.0; st.total_sec = 303.0;
    /* No segue in sight unless a state below says there is. Zero means "the
     * segue is now", not "there is none", and a zeroed struct would have put
     * a full-strength warning border around every picture of the play
     * screen - which is exactly what happened the first time these were
     * regenerated after the warning was built. */
    st.segue_bars  = -1.0f;
    st.device_live = true;
    st.device_name = "OUT 1-4 (BEHRINGER UMC 404HD)  \xc2\xb7  Windows WASAPI";
    st.xruns       = 0;
    /* A band with lights, which is what the screenshots are of. Left false
     * the footer hides B, which is right for a laptop with no cue file and
     * wrong for a picture meant to show what the program does. */
    st.between_songs_ready = true;
    /* Not armed: the pictures should look like a gig, and arming is a
     * rehearsal mode that no session starts in. The "tapped" shot is the
     * exception, since the whole point of it is that mode. */
    st.tap_armed = false;
    /* The lighting labels the play screen names, matching the cue list the
     * edit shots use below - so the two pictures tell the same story. */
    st.cue_any      = true;
    st.cue_now      = "chorus - full";
    st.cue_more     = true;
    st.cue_next     = "fog";
    st.cue_next_bar = 49;
    /* The state worth having a picture of: the interface has gone. */
    if (!std::strcmp(state, "disconnected")) {
        st.device_live = false;
        st.device_name = nullptr;
        st.device_note = "interface disconnected";
    }

    if (armed_shot) {
        /* Stopped, holding the playing screen with the next song queued. */
        st.playing    = false;
        st.armed      = true;
        st.armed_song = (song + 1 < st.setlist->nsongs) ? song + 1 : song;
        st.playhead   = 0;
    } else if (!std::strcmp(state, "playing")) {
        st.playing = true;
        st.playhead = (bt_frame)(st.elapsed_sec * st.sample_rate);
        st.beat = (int64_t)(st.elapsed_sec * st.bpm / 60.0);
    } else if (!std::strcmp(state, "segue")) {
        /* A bar and a bit from the end of a song that runs into the next
         * one, on the downbeat, which is when the frame is brightest. The
         * clock and the progress bar are moved to match: a picture of the
         * last bars with the progress bar at 45%% would be a picture of
         * something that cannot happen. */
        st.playing     = true;
        st.elapsed_sec = 300.2;
        st.playhead    = (bt_frame)(st.elapsed_sec * st.sample_rate);
        st.beat        = (int64_t)(st.elapsed_sec * st.bpm / 60.0);
        st.beat_in_bar = 0;
        st.beat_phase  = 0.12f;
        st.segue_bars  = 1.4f;
        sl->song[song].on_end = BT_ON_END_NEXT;
    } else if (!std::strcmp(state, "tapped")) {
        /* Mid-song with Q armed, a bar or two after a press: the one state
         * of the tap-in workflow worth a picture, because it is the only
         * feedback the press has. */
        st.playing   = true;
        st.playhead  = (bt_frame)(st.elapsed_sec * st.sample_rate);
        st.beat      = (int64_t)(st.elapsed_sec * st.bpm / 60.0);
        st.tap_armed = true;
        st.tap_flash = true;
        st.tap_flash_bar = bar;
    } else if (!std::strcmp(state, "countin")) {
        st.playing = true;
        st.playhead = -(bt_frame)(1.5 * st.sample_rate);
        st.beat = -3;
        st.count_in_left = 3;
        st.beat_in_bar = 1;
        /* Nothing has started, so nothing has elapsed. The fixture used to
         * leave the playing value here and the still showed a progress bar
         * 45% along during a count-in - a screenshot that lied about the
         * thing it existed to show. */
        st.elapsed_sec = 0.0;
    }

    bt_ui_edit ed;
    static bt_device_cfg shot_dev;
    bt_device_cfg_defaults(&shot_dev);
    /* The empty state is a screen like any other, so it gets reviewed like
     * one. Fixture recents, because a first run has none and the interesting
     * layout question is what it looks like once it does. */
    static bt_ui_settings shot_settings;
    static bt_ui_start    shot_start;
    const bool start_shot = !std::strcmp(state, "start") ||
                            !std::strcmp(state, "firstrun");
    if (start_shot) {
        shot_start.settings = &shot_settings;
        /* The real scan, so a screenshot shows what a screen with set lists
         * on it actually looks like rather than what I assume it does. */
        shot_start.nfound = bt_ui_scan_setlists(shot_start.found, BT_FOUND_MAX);
        if (!std::strcmp(state, "start")) {
            std::snprintf(shot_settings.recent[0], BT_MAX_PATH,
                          "D:\\band\\covers-2026\\setlist.json");
            std::snprintf(shot_settings.recent[1], BT_MAX_PATH,
                          "D:\\band\\acoustic-duo\\setlist.json");
            std::snprintf(shot_settings.recent[2], BT_MAX_PATH,
                          "C:\\Users\\gary\\Documents\\demo\\setlist.json");
            shot_settings.nrecent = 3;
        }
    }

    const bool edit_shot = !std::strcmp(state, "edit") ||
                           !std::strcmp(state, "editsong") ||
                           !std::strcmp(state, "editaudio") ||
                           !std::strcmp(state, "editalign") ||
                           !std::strcmp(state, "editlight") ||
                           !std::strcmp(state, "check");
    if (edit_shot) {
        ed.sl  = sl;
        ed.dev = &shot_dev;
        ed.song = song;
        ed.track = 1;
        ed.screen = !std::strcmp(state, "editlight") ? bt_edit_screen::lighting
                  : !std::strcmp(state, "editalign") ? bt_edit_screen::align
                  : !std::strcmp(state, "editsong")  ? bt_edit_screen::song
                  : !std::strcmp(state, "editaudio") ? bt_edit_screen::audio
                                                     : bt_edit_screen::setlist;
        if (ed.screen == bt_edit_screen::align) {
            /* A stem that begins 380 ms after the downbeat: what a purchased
             * backing track with a lead-in actually looks like. */
            if (ed.song < 0 || ed.song >= sl->nsongs) ed.song = 0;
            bt_song &sg = sl->song[ed.song];
            ed.track = 1;
            for (int32_t i = 0; i < sg.ntracks; i++)
                if (sg.track[i].type == BT_TRACK_AUDIO) { ed.track = i; break; }
            bt_track &tr = sg.track[ed.track];
            const int32_t sr = 48000;
            tr.channels = 1;
            tr.frames   = sr * 6;
            tr.pcm = (float **)calloc(1, sizeof(float *));
            tr.pcm[0] = (float *)calloc((size_t)tr.frames, sizeof(float));
            const bt_frame lead = (bt_frame)(sr * 0.38);
            for (bt_frame i = lead; i < tr.frames; i++) {
                /* A note every half second, so the grid relationship is
                 * visible rather than a wall of noise. */
                bt_frame k = (i - lead) % (sr / 2);
                float env = k < sr / 8 ? 1.0f - (float)k / (float)(sr / 8) : 0.0f;
                float ph  = (float)((i * 220) % sr) / (float)sr;
                tr.pcm[0][i] = env * 0.7f * (ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph);
            }
            ed.view_start = -0.2;
            ed.view_len   = 4.0;
        }
        if (ed.screen == bt_edit_screen::audio) {
            /* The screen's job is listing real devices, so enumeration has to
             * be running even for a screenshot. */
            bt_device_init();
            ed.can_save_device = true;
            std::snprintf(ed.device_path, sizeof(ed.device_path), "demo/device.json");
            shot_dev.buffer_frames = 512;
            shot_dev.sample_rate   = 48000;
            std::snprintf(shot_dev.api, sizeof(shot_dev.api), "WASAPI");
            ed.picked_device = bt_device_best(nullptr, "WASAPI");
            if (ed.picked_device >= 0) {
                bt_device_info di;
                if (bt_device_get(ed.picked_device, &di) == BT_OK) {
                    std::snprintf(shot_dev.device, sizeof(shot_dev.device), "%s", di.name);
                    std::snprintf(shot_dev.api, sizeof(shot_dev.api), "%s", di.api);
                }
            }
        }
        /* Lighting. The shot builds no show, so without this the song screen
         * reports that cues cannot be edited - true of a demo set, and a poor
         * advertisement for the feature. Set through ed.cues, which is what
         * the screen actually draws; the old version of this filled
         * bt_song::light_cue, the migration-only array the editor stopped
         * reading when the cue file became the source of truth. */
        static bt_light_event shot_cues[] = {
            {   0,  1,  9, BT_LIGHT_LOOK, "count-in build"    },
            {   1,  1,  0, BT_LIGHT_LOOK, "warm orange verse" },
            {  17,  1,  1, BT_LIGHT_LOOK, "blue, drums in"    },
            {  33,  1,  2, BT_LIGHT_LOOK, "chorus - full"     },
            {  49, 16, 77, BT_LIGHT_HIT,  "fog"               },
            {  57,  1,  3, BT_LIGHT_LOOK, "solo chase"        },
            { 138, 16, 37, BT_LIGHT_END,  "between songs"     },
        };
        ed.cues          = shot_cues;
        ed.ncues         = (int32_t)(sizeof(shot_cues) / sizeof(shot_cues[0]));
        ed.can_edit_cues = true;
        ed.cue_sel       = 2;   /* the highlight a sort leaves behind */

        /* Give the shot something to show: the demo songs carry no stems. */
        if (ed.song >= 0 && ed.song < sl->nsongs) {
            bt_song &ss = sl->song[ed.song];
            ss.track[0].type = BT_TRACK_CLICK;
            std::snprintf(ss.track[0].name, sizeof(ss.track[0].name), "Click");
            std::snprintf(ss.track[0].bus, sizeof(ss.track[0].bus), "inear");
            ss.track[1].type = BT_TRACK_AUDIO;
            std::snprintf(ss.track[1].name, sizeof(ss.track[1].name), "Synth");
            std::snprintf(ss.track[1].file, sizeof(ss.track[1].file), "stems/synth.wav");
            std::snprintf(ss.track[1].bus, sizeof(ss.track[1].bus), "foh");
            ss.track[1].gain_db = -2.0;
            ss.track[2].type = BT_TRACK_AUDIO;
            std::snprintf(ss.track[2].name, sizeof(ss.track[2].name), "Bass");
            std::snprintf(ss.track[2].file, sizeof(ss.track[2].file), "stems/bass.wav");
            std::snprintf(ss.track[2].bus, sizeof(ss.track[2].bus), "foh");
            ss.track[2].offset_ms = -12;
            ss.ntracks = 3;
        }
    }

    /* Two frames: the first builds the font atlas, the second draws with it. */
    for (int i = 0; i < 2; i++) {
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        if (start_shot)     bt_ui_start_draw(shot_start);
        else if (edit_shot) bt_ui_edit_draw(ed);
        else                (void)bt_ui_draw(st);
        ImGui::Render();
        const float clear[4] = { 0.06f, 0.07f, 0.08f, 1.0f };
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->ClearRenderTargetView(rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        ctx->Flush();
    }

    ctx->CopyResource(stg, rt);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) return 1;
    FILE *f = fopen(out, "wb");
    if (!f) return 1;
    for (int y = 0; y < h; y++)
        fwrite((unsigned char *)m.pData + (size_t)y * m.RowPitch, 1, (size_t)w * 4, f);
    fclose(f);
    ctx->Unmap(stg, 0);
    std::printf("wrote %s (%dx%d RGBA, state=%s)\n", out, w, h, state);
    return 0;
}

int usage() {
    std::fprintf(stderr,
        "usage: btui [--setlist <file>] [--device <file>]\n"
        "         windowed and keyboard-driven. Without --setlist it opens a\n"
        "         built-in demo set, which can be edited but not saved.\n"
        "\n"
        "       btui --shot <out.raw> [--w N] [--h N]\n"
        "            [--state start|firstrun|stopped|playing|tapped|segue|\n"
"                     countin|disconnected|edit|editsong|editalign|\n"
"                     editaudio|editlight|check]\n"
        "            [--song N] [--bar N]\n");
    return 2;
}

} /* namespace */

/* A windowed app has no console, so --shot and --help would print into
 * nothing when run from a terminal. If there is a parent console - which
 * there is when someone typed the name, and is not when they double-clicked -
 * borrow it. */
void attach_console_if_launched_from_one(void) {
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE *f;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
}

int main(int argc, char **argv) {
    if (argc > 1) attach_console_if_launched_from_one();
    const char *shot = nullptr, *state = "stopped";
    const char *setlist_path = nullptr, *device_path = nullptr;
    int w = 1280, h = 720, song = 2, bar = 17;

    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
        else if (!std::strcmp(argv[i], "--setlist") && i + 1 < argc) setlist_path = argv[++i];
        else if (!std::strcmp(argv[i], "--device") && i + 1 < argc) device_path = argv[++i];
        else if (!std::strcmp(argv[i], "--w") && i + 1 < argc) w = atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--h") && i + 1 < argc) h = atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--state") && i + 1 < argc) state = argv[++i];
        else if (!std::strcmp(argv[i], "--song") && i + 1 < argc) song = atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--bar") && i + 1 < argc) bar = atoi(argv[++i]);
        else return usage();
    }
    if (shot) {
        if (w < 64 || h < 64 || w > 4096 || h > 4096) return usage();
        return run_shot(shot, w, h, state, song, bar);
    }

    /* ---------------------------------------------------------- windowed */

    HICON icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, wndproc, 0, 0,
                       GetModuleHandle(nullptr), icon, nullptr, nullptr,
                       nullptr, L"BackingTrackLive", icon };
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName,
                              L"BackingTrackLive",
                              WS_OVERLAPPEDWINDOW, 100, 100, 1280, 760,
                              nullptr, nullptr, wc.hInstance, nullptr);
    if (!make_device(hwnd)) {
        std::fprintf(stderr, "no D3D11 device (tried hardware and WARP)\n");
        return 1;
    }
    make_rtv();
    /* Maximized, not SW_SHOWDEFAULT. This gets launched when the band is
     * about to play, so the useful size is the whole screen every time, and
     * a window that opens at 1280x760 is one more thing to do first. */
    ShowWindow(hwnd, SW_MAXIMIZE);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    load_font();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    bt_ui_settings_load(g_settings);
    g_start.settings = &g_settings;

    const bool audio_available = (bt_device_init() == BT_OK);

    /* Command-line arguments still work and still win. With none, the last
     * set list opens; with no last set list, the start screen does. Opening
     * an unsaveable demo because nobody passed a flag was a developer's
     * answer to an empty state. */
    const char *want_set = setlist_path ? setlist_path
                         : (g_settings.setlist[0] ? g_settings.setlist : nullptr);
    const char *want_dev = device_path ? device_path
                         : (g_settings.device[0] ? g_settings.device : nullptr);
    if (want_set) open_set(hwnd, want_set, want_dev);

    while (!g_quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) g_quit = true;
        }
        if (g_quit) break;
        if (!g_rtv) { Sleep(10); continue; }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        if (nothing_open()) {
            g_start.action = bt_start_action::none;
            /* Not every frame. This enumerates a directory, and on a
             * OneDrive-backed Documents folder those entries can be cloud
             * placeholders whose enumeration goes to the network - sixty
             * times a second is a way to make a window stop responding. */
            if (g_start.rescan) {
                g_start.nfound = bt_ui_scan_setlists(g_start.found, BT_FOUND_MAX);
                g_start.rescan = false;
            }
            bt_ui_start_draw(g_start);

            char picked[BT_MAX_PATH];
            switch (g_start.action) {
            case bt_start_action::open:
                if (bt_ui_pick_setlist(picked, sizeof(picked)))
                    open_set(hwnd, picked, nullptr);
                break;
            case bt_start_action::open_recent:
                if (g_start.recent_index >= 0 &&
                    g_start.recent_index < g_settings.nrecent)
                    open_set(hwnd, g_settings.recent[g_start.recent_index], nullptr);
                break;
            case bt_start_action::open_found:
                if (g_start.found_index >= 0 && g_start.found_index < g_start.nfound)
                    open_set(hwnd, g_start.found[g_start.found_index].path, nullptr);
                break;
            case bt_start_action::create_new: {
                /* A folder named after the set list, inside the set lists
                 * folder. No directory picker: offering one is how the
                 * previous version let someone land on the folder that
                 * already held a set list and truncate it. */
                char root[BT_MAX_PATH], dir[BT_MAX_PATH], safe[BT_MAX_NAME];
                if (!bt_ui_default_setlist_root(root, sizeof(root))) {
                    std::snprintf(g_start.status, sizeof(g_start.status),
                                  "could not find your Documents folder");
                    break;
                }

                std::snprintf(safe, sizeof(safe), "%s", g_start.new_name);
                for (char *c = safe; *c; c++)
                    if (std::strchr("\\/:*?\"<>|", *c)) *c = '-';
                std::snprintf(dir, sizeof(dir), "%s\\%s", root, safe);

                /* A clone when one was asked for, otherwise an empty set. */
                bt_err e;
                if (g_start.clone_from >= 0 &&
                    g_start.clone_from < g_start.nfound) {
                    /* The scan records the setlist.json; the folder is its
                     * parent. */
                    char src[BT_MAX_PATH];
                    std::snprintf(src, sizeof(src), "%s",
                                  g_start.found[g_start.clone_from].path);
                    char *cut = std::strrchr(src, '\\');
                    if (cut) *cut = '\0';
                    e = bt_ui_clone_setlist(src, dir, safe);
                } else {
                    e = bt_ui_new_setlist(dir, safe);
                }
                const bool was_clone = g_start.clone_from >= 0;
                g_start.clone_from = -1;

                if (e == BT_ERR_EXISTS) {
                    std::snprintf(g_start.status, sizeof(g_start.status),
                                  "\"%s\" already exists - open it above, or "
                                  "choose another name", safe);
                    break;
                }
                if (e != BT_OK) {
                    std::snprintf(g_start.status, sizeof(g_start.status),
                                  "could not create \"%s\": %s", safe,
                                  bt_strerror(e));
                    break;
                }

                char sp[BT_MAX_PATH];
                std::snprintf(sp, sizeof(sp), "%s\\setlist.json", dir);
                if (open_set(hwnd, sp, nullptr)) {
                    g_editing = true;
                    /* A new set list has one empty song and nothing to listen
                     * to, so it opens on that song. A clone has a whole set
                     * already, and what you came to do is change which songs
                     * are in it - so it opens on the list. */
                    g_edit.screen = was_clone ? bt_edit_screen::setlist
                                              : bt_edit_screen::song;
                    g_edit.song = 0;
                }
                break;
            }
            case bt_start_action::create_demo: {
                char dir[BT_MAX_PATH];
                if (bt_ui_pick_folder("Where should the demo set go?",
                                      dir, sizeof(dir))) {
                    bt_err e = bt_demo_write(dir, 120.0, nullptr, nullptr);
                    if (e != BT_OK) {
                        std::snprintf(g_start.status, sizeof(g_start.status),
                                      "could not write the demo: %s", bt_strerror(e));
                    } else {
                        char sp[BT_MAX_PATH];
                        std::snprintf(sp, sizeof(sp), "%s\\setlist.json", dir);
                        open_set(hwnd, sp, nullptr);
                    }
                }
                break;
            }
            default: break;
            }

            ImGui::Render();
            const float clear[4] = { 0.06f, 0.07f, 0.08f, 1.0f };
            g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_ctx->ClearRenderTargetView(g_rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            g_swap->Present(1, 0);
            continue;
        }

        /* A start that was waiting on the loader. Checked every frame, so the
         * window stays alive and says what it is doing. */
        if (g_app.pending_start && g_app.player) {
            if (g_app.pending_song != g_app.selected) {
                g_app.pending_start = false;      /* they chose something else */
                g_app.note[0] = '\0';
            } else if (bt_player_song_resident(g_app.player, g_app.pending_song)) {
                const bool ci = g_app.pending_count_in;
                g_app.pending_start = false;
                transport_start(g_app, ci);
            } else {
                int32_t bad = -1;
                bt_err le = bt_player_load_error(g_app.player, &bad);
                LARGE_INTEGER now, freq;
                QueryPerformanceCounter(&now);
                QueryPerformanceFrequency(&freq);
                const double waited = (double)(now.QuadPart - g_app.pending_since.QuadPart)
                                    / (double)freq.QuadPart;
                if (le != BT_OK && bad == g_app.pending_song) {
                    g_app.pending_start = false;
                    std::snprintf(g_app.note, sizeof(g_app.note), "%s: %s",
                                  g_app.sl->song[bad].title, bt_strerror(le));
                } else if (waited > 60.0) {
                    g_app.pending_start = false;
                    std::snprintf(g_app.note, sizeof(g_app.note),
                                  "%s is taking longer than a minute to load",
                                  g_app.sl->song[g_app.pending_song].title);
                }
            }
        }

        if (g_app.live) {
            bt_tick_result t = BT_TICK_IDLE;
            bt_player_tick(g_app.player, &t);
            if (transport_playing(g_app)) lighting_tick(g_app);

            /* Tapped cues reach the file when the song stops, never during
             * it. The write is atomic and lands on the UI thread, but it is
             * still a file write, and a song in progress is the one moment
             * this program does not spend time on anything it can defer.
             * Stopping covers every way out - space, the end of the song, a
             * skip to the next one. */
            if (g_app.tapped > 0 && !transport_playing(g_app)) {
                const int32_t n = g_app.tapped;
                g_app.tapped = 0;
                if (g_app.show && g_app.show_path[0] && !g_app.show_broken) {
                    const bt_err se = bt_lightshow_save_file(g_app.show,
                                                             g_app.show_path);
                    std::snprintf(g_app.note, sizeof(g_app.note),
                                  se == BT_OK
                                  ? "%d cue%s tapped in and saved - give them "
                                    "notes in edit mode"
                                  : "%d cue%s tapped in but the file would not "
                                    "save",
                                  n, n == 1 ? "" : "s");
                }
            }
            if (t == BT_TICK_ADVANCED) g_app.selected = bt_player_current(g_app.player);

            /* A song that stops holds the screen instead of dropping to the
             * set list: the band has just finished, somebody is talking to
             * the room, and what matters is that the next song is queued and
             * one key starts it. */
            if (t == BT_TICK_SONG_ENDED) {
                g_app.armed = true;
                if (g_app.selected + 1 < g_app.sl->nsongs) g_app.selected++;
            }

            /* Three buffer periods with no callback means the interface is
             * gone. WASAPI reports no error for an unplug - the callbacks
             * simply stop - so their absence is the only signal there is. */
            int32_t quiet = (int32_t)(3000.0 * g_app.dev.buffer_frames /
                                      (g_app.dev.sample_rate > 0 ? g_app.dev.sample_rate : 48000));
            if (quiet < 150) quiet = 150;
            if (quiet > 2000) quiet = 2000;
            if (bt_device_lost(g_app.device) || bt_device_stalled(g_app.device, quiet)) {
                g_app.xruns_seen = bt_device_xruns(g_app.device);
                bt_player_stop(g_app.player);
                g_app.live = false;
                /* On screen, not in the title bar. The title is invisible in
                 * fullscreen, which is where this would actually happen. */
                std::snprintf(g_app.dev_why, sizeof(g_app.dev_why),
                              "interface disconnected");
                std::snprintf(g_app.note, sizeof(g_app.note), "%s", g_app.dev_why);
                set_title(hwnd, g_app.note);
            }
        }

        if (g_editing) {
            g_edit.song = g_edit.song < 0 ? 0 : g_edit.song;
            g_edit.playing  = transport_playing(g_app);
            g_edit.midi_open_name = g_app.midi_name[0] ? g_app.midi_name : nullptr;
            g_edit.midi_why       = g_app.midi_why[0]  ? g_app.midi_why  : nullptr;
            g_edit.cues_fired     = g_app.cues_fired;
            g_edit.show_why       = g_app.show_why[0] ? g_app.show_why : nullptr;
            g_edit.show_loaded    = g_app.show != nullptr;
            g_edit.show_songs     = g_app.show ? g_app.show->nsongs : 0;
            g_edit.show_matched   = g_app.show_matched;
            g_edit.song_has_light = g_app.song_lit.empty()
                                  ? nullptr : g_app.song_lit.data();
            g_edit.show_port      = g_app.show ? g_app.show->port : nullptr;
            g_edit.cue_label      = g_app.cue_label[0] ? g_app.cue_label : nullptr;

            /* Point the editor at this song's cues inside the loaded show.
             * The file is the only place they live, so this is the thing
             * being edited, not a copy of it. */
            g_edit.cues        = nullptr;
            g_edit.ncues       = 0;
            g_edit.can_edit_cues = (g_app.show != nullptr) && !g_app.show_broken;
            g_edit.cue_file_name = "lighting_cues.json";
            if (g_app.show && g_app.sl &&
                g_edit.song >= 0 && g_edit.song < g_app.sl->nsongs) {
                bt_light_song *ls =
                    bt_lightshow_song(g_app.show, g_app.sl->song[g_edit.song].title);
                if (ls) {
                    g_edit.cues    = ls->ev;
                    g_edit.ncues   = ls->nev;
                }
            }
            /* The highlight belongs to one song's table. Switching songs
             * leaves it pointing at a row that is somebody else's. */
            if (g_edit.cue_sel >= g_edit.ncues) g_edit.cue_sel = -1;
            g_edit.tap_armed = g_app.tap_cues;
            if (g_edit.want_tap_toggle) {
                g_edit.want_tap_toggle = false;
                g_app.tap_cues = !g_app.tap_cues;
                g_edit.tap_armed = g_app.tap_cues;
            }
            if (!g_edit.midi_dirty)
                std::snprintf(g_edit.midi_port, sizeof(g_edit.midi_port), "%s",
                              g_app.dev.midi_out);
            {
                const double sr = g_app.dev.sample_rate > 0 ? g_app.dev.sample_rate : 48000;
                g_edit.play_sec = g_app.live && g_app.player
                                ? (double)bt_player_playhead(g_app.player) / sr : 0.0;
                /* The scrub needs the song's length, and the engine only knows
                 * it for the song actually bound to it. */
                g_edit.song_sec = (g_app.live && g_app.player &&
                                   bt_player_current(g_app.player) == g_edit.song)
                                ? (double)bt_player_song_frames(g_app.player) / sr
                                : (g_app.sl && g_edit.song >= 0 &&
                                   g_edit.song < g_app.sl->nsongs
                                   ? (double)bt_song_length(&g_app.sl->song[g_edit.song],
                                                            (int32_t)sr) / sr
                                   : 0.0);
            }
            if (!bt_ui_edit_draw(g_edit)) g_editing = false;

            /* Routing changed: tear the stream down and build it again from
             * the new config. Only reachable while stopped, so there is no
             * audio to interrupt. */
            if (g_edit.reopen_device) {
                g_edit.reopen_device = false;
                reopen_audio(hwnd);
                reopen_midi(g_app);
            }
            if (g_edit.midi_dirty) {
                g_edit.midi_dirty = false;
                std::snprintf(g_app.dev.midi_out, sizeof(g_app.dev.midi_out),
                              "%s", g_edit.midi_port);
                reopen_midi(g_app);
                /* The port is machine config, so it goes in device.json
                 * rather than waiting for the set list to be saved. It
                 * overrides the one the cue file names. */
                if (g_edit.can_save_device)
                    bt_device_cfg_save_file(&g_app.dev, g_edit.device_path);
            }
            /* A renamed song keeps its cues: the entry in the cue file is
             * renamed with it. Title is the only key the file has - §3 of
             * the contract - so without this, retitling a song leaves its
             * cues in the file under a name nothing matches, and the
             * lighting section empties in front of you.
             *
             * Renaming the entry rather than giving songs an id of their
             * own: the cue file is generated by the lighting side from song
             * titles, so an id would have to be agreed, generated and kept
             * in step over there too, and a file with two keys has two ways
             * to disagree with the set list instead of one. */
            if (g_edit.renamed_from[0]) {
                const char *from = g_edit.renamed_from;
                if (g_app.show && g_app.sl && !g_app.show_broken &&
                    g_edit.song >= 0 && g_edit.song < g_app.sl->nsongs &&
                    bt_lightshow_find(g_app.show, from)) {
                    const char *to = g_app.sl->song[g_edit.song].title;
                    const bt_err re = bt_lightshow_rename_song(g_app.show,
                                                               from, to);
                    const bt_light_song *ls = bt_lightshow_find(g_app.show, to);
                    if (re == BT_OK && ls) {
                        g_edit.cues_dirty = true;
                        std::snprintf(g_edit.status, sizeof(g_edit.status),
                                      "renamed - its %d light cue%s came "
                                      "along; save to keep them",
                                      ls->nev, ls->nev == 1 ? "" : "s");
                    } else if (re == BT_ERR_EXISTS) {
                        std::snprintf(g_edit.status, sizeof(g_edit.status),
                                      "there were already light cues for "
                                      "\"%s\" - this song uses those now, and "
                                      "the old ones are still under \"%s\"",
                                      to, from);
                    } else if (re != BT_OK) {
                        std::snprintf(g_edit.status, sizeof(g_edit.status),
                                      "renamed, but its light cues did not "
                                      "follow: %s", bt_strerror(re));
                    }
                }
                g_edit.renamed_from[0] = 0;
            }

            /* Adding and removing change the length of the array the
             * editor is pointing into, so they happen here rather than
             * while drawing. */
            if (g_edit.want_add_cue && g_app.show && g_app.sl &&
                g_edit.song >= 0 && g_edit.song < g_app.sl->nsongs) {
                g_edit.want_add_cue = false;
                const char *title = g_app.sl->song[g_edit.song].title;
                bt_err ae = bt_lightshow_add_cue(g_app.show, title, nullptr);
                if (ae == BT_OK) {
                    g_edit.cues_dirty = true;
                    /* Highlighted where it landed - at the end, until it is
                     * given a bar that sorts it somewhere else. */
                    const bt_light_song *ls = bt_lightshow_find(g_app.show, title);
                    g_edit.cue_sel = ls ? ls->nev - 1 : -1;
                }
                else std::snprintf(g_edit.status, sizeof(g_edit.status),
                                   "could not add a cue: %s", bt_strerror(ae));
            }
            if (g_edit.want_remove_cue >= 0 && g_app.show && g_app.sl &&
                g_edit.song >= 0 && g_edit.song < g_app.sl->nsongs) {
                const int32_t at = g_edit.want_remove_cue;
                g_edit.want_remove_cue = -1;
                if (bt_lightshow_remove_cue(
                        g_app.show, g_app.sl->song[g_edit.song].title, at) == BT_OK) {
                    g_edit.cues_dirty = true;
                    /* The highlight followed a row that is gone. */
                    if (g_edit.cue_sel == at)     g_edit.cue_sel = -1;
                    else if (g_edit.cue_sel > at) g_edit.cue_sel--;
                }
            }

            /* Back into bar order, which is the order the contract says a cue
             * file is in and the order anybody reading the table expects.
             * The cue being edited is followed to where it ends up, so a row
             * that moves can be seen moving rather than appearing to vanish. */
            if (g_edit.want_sort_cues && g_app.show && g_app.sl &&
                g_edit.song >= 0 && g_edit.song < g_app.sl->nsongs) {
                g_edit.want_sort_cues = false;
                g_edit.cue_sel = bt_lightshow_sort_song(
                    g_app.show, g_app.sl->song[g_edit.song].title,
                    g_edit.cue_sel);
                /* The lights are on a cue list whose order just changed. */
                g_app.cue_song = -1;
            } else {
                g_edit.want_sort_cues = false;
            }

            /* Saved with the set list, because they are edited together and
             * one without the other is a set that does not light right. */
            if (g_edit.cues_dirty && g_app.show && g_app.show_path[0] &&
                !g_app.show_broken && g_edit.want_save_cues) {
                bt_err se = bt_lightshow_save_file(g_app.show, g_app.show_path);
                g_edit.want_save_cues = false;
                if (se == BT_OK) {
                    g_edit.cues_dirty = false;
                } else {
                    std::snprintf(g_edit.status, sizeof(g_edit.status),
                                  "could not save the cue file: %s",
                                  bt_strerror(se));
                }
                /* The lights are mid-song on a cue list that just changed. */
                g_app.cue_song = -1;
            }

            /* The two the contract says a person may press: between songs,
             * and everything off. Sent only because somebody asked - never
             * on stopping, where stale light beats a surprise. */
            if (g_edit.want_special != 0 && g_app.midi && g_app.show) {
                const char *which = g_edit.want_special == 1 ? "between_songs"
                                                             : "stop_all";
                g_edit.want_special = 0;
                const bt_light_special *sp = bt_lightshow_special(g_app.show, which);
                if (lighting_special(g_app, which)) {
                    std::snprintf(g_edit.status, sizeof(g_edit.status),
                                  "sent note %d on channel %d", sp->note, sp->ch);
                } else {
                    std::snprintf(g_edit.status, sizeof(g_edit.status),
                                  "the cue file does not define \"%s\"", which);
                }
            }
            g_edit.want_special = 0;
            /* A song added, removed, reordered or copied moves the array
             * the loader is decoding into, so it is stopped around it. The
             * cost is that whatever was loaded is dropped and fetched again;
             * the alternative is PCM written into freed memory, which does
             * not announce itself. */
            if (g_edit.pending != bt_edit_pending::none) {
                if (g_app.player) bt_player_structural_begin(g_app.player);
                bt_ui_edit_apply_pending(g_edit);
                if (g_app.player)
                    bt_player_structural_end(g_app.player, g_edit.song);
                g_app.selected = g_edit.song;
                /* The engine was torn down and rebuilt, so nothing is
                 * playing and the lighting has no idea where it is. */
                g_app.cue_song = -1;
            }

            /* A copy takes a new title, and cues are matched by title, so the
             * copy would come up dark unless its lighting is copied too.
             * Here rather than in the editor because the cue file is the
             * host's, and after the structural change because the copy's
             * title is only settled once it exists. */
            if (g_edit.cloned_from[0]) {
                const char *from = g_edit.cloned_from;
                if (g_app.show && g_app.sl && !g_app.show_broken &&
                    g_edit.song >= 0 && g_edit.song < g_app.sl->nsongs &&
                    bt_lightshow_find(g_app.show, from)) {
                    const char *to = g_app.sl->song[g_edit.song].title;
                    bt_err ce = bt_lightshow_copy_song(g_app.show, from, to);
                    if (ce == BT_OK) {
                        const bt_light_song *ls = bt_lightshow_find(g_app.show, to);
                        if (ls && ls->nev > 0) {
                            g_edit.cues_dirty = true;
                            std::snprintf(g_edit.status, sizeof(g_edit.status),
                                          "copied - and its %d light cue%s came "
                                          "along; save to keep them",
                                          ls->nev, ls->nev == 1 ? "" : "s");
                        }
                    } else {
                        std::snprintf(g_edit.status, sizeof(g_edit.status),
                                      "copied, but its light cues did not: %s",
                                      bt_strerror(ce));
                    }
                }
                g_edit.cloned_from[0] = 0;
            }

            if (g_edit.want_reload) {
                g_edit.want_reload = false;
                /* A stem was added, removed or re-pointed: the loader holds
                 * something that is no longer what the set list says. */
                if (g_app.player) bt_player_reload(g_app.player, g_edit.song);
            }
            if (g_edit.want_select) {
                g_edit.want_select = false;
                /* The align view needs the stem in memory, and only the
                 * loader puts it there. */
                if (g_app.live && g_app.player) {
                    g_app.selected = g_edit.song;
                    bt_err se = bt_player_select(g_app.player, g_edit.song);
                    if (se != BT_OK) {
                        /* Report what actually failed. This used to print the
                         * loader's last error, which is BT_OK when the loader
                         * never had a problem - so a song whose stems had not
                         * been fetched failed with "could not load: ok". */
                        int32_t bad = -1;
                        bt_err le = bt_player_load_error(g_app.player, &bad);
                        if (le != BT_OK && bad == g_edit.song)
                            std::snprintf(g_edit.status, sizeof(g_edit.status),
                                          "could not load: %s", bt_strerror(le));
                        else if (se == BT_ERR_STATE)
                            std::snprintf(g_edit.status, sizeof(g_edit.status),
                                          "its stems are still loading - try again "
                                          "in a moment");
                        else
                            std::snprintf(g_edit.status, sizeof(g_edit.status),
                                          "could not open the song: %s",
                                          bt_strerror(se));
                    }
                }
            }
            else if (g_edit.want_open_setlist) {
                g_edit.want_open_setlist = false;
                g_editing = false;
                close_set();
            }
            else if (g_edit.want_play) {
                g_edit.want_play = false;
                g_app.selected = g_edit.song;
                transport_start(g_app, false);   /* no count-in while editing */
            }
            else if (g_edit.want_stop) {
                g_edit.want_stop = false;
                transport_stop(g_app);
            }
            else if (g_edit.want_seek) {
                g_edit.want_seek = false;
                if (g_app.live && g_app.player) {
                    /* Seeking a song that is not the live one has to select it
                     * first, or the playhead would move in a song nobody is
                     * listening to. */
                    if (bt_player_current(g_app.player) != g_edit.song) {
                        g_app.selected = g_edit.song;
                        bt_player_select(g_app.player, g_edit.song);
                    }
                    const double sr = g_app.dev.sample_rate > 0 ? g_app.dev.sample_rate : 48000;
                    const bt_frame to = (bt_frame)(g_edit.seek_sec * sr);
                    bt_player_seek(g_app.player, to);
                    /* Take the lighting desk with it, or it carries on from
                     * wherever it had got to. */
                    lighting_resync(g_app, g_edit.song, to);
                }
            }
            else if (g_edit.want_reapply) {
                g_edit.want_reapply = false;
                /* Only meaningful for the song actually bound to the engine;
                 * editing a different one changes nothing to hear. */
                if (g_app.live && g_app.player &&
                    bt_player_current(g_app.player) == g_edit.song)
                    bt_player_reapply(g_app.player);
            }

            if (g_edit.want_export) {
                g_edit.want_export = false;
                bool ok = export_wav(g_edit.export_path, g_edit.export_whole_set);
                std::snprintf(g_edit.status, sizeof(g_edit.status),
                              ok ? "rendered %s" : "could not render %s",
                              g_edit.export_path);
            }
            /* close_set() may have just run, so there may be no set list any
             * more. The frame still has to finish - ImGui has an open frame
             * that must be rendered - so this guards rather than bailing. */
            if (g_app.sl) {
                if (g_app.selected >= g_app.sl->nsongs)
                    g_app.selected = g_app.sl->nsongs - 1;
                if (g_app.selected < 0) g_app.selected = 0;
            }
        } else {
            bt_ui_state st;
            fill_state(st, g_app);
            bt_ui_result r = bt_ui_draw(st);
            switch (r.click) {
            case bt_ui_click::select:
                if (r.song >= 0 && r.song < g_app.sl->nsongs) {
                    g_app.selected = r.song;
                    queue_selected(g_app);
                }
                break;
            case bt_ui_click::play:
                if (r.song >= 0 && r.song < g_app.sl->nsongs) {
                    g_app.selected = r.song;
                    if (!transport_playing(g_app)) transport_start(g_app, true);
                }
                break;
            case bt_ui_click::fullscreen:
                toggle_fullscreen(hwnd);
                break;
            default: break;
            }
        }

        ImGui::Render();
        const float clear[4] = { 0.06f, 0.07f, 0.08f, 1.0f };
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }

    bt_ui_settings_save(g_settings);
    close_set();
    if (audio_available) bt_device_term();

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    return 0;
}
