/* Copyright 2026 Gary Lobermier. Licensed under the Apache License, Version 2.0. */
#include "bt_ui.h"
#include "imgui.h"

#include <cstdio>

namespace {

/* A dark bar is the design constraint. Near-black ground, one accent that
 * only ever means "this is the one", and text bright enough to read at a
 * glance without being a light source pointed at the audience. */
const ImU32 COL_BG       = IM_COL32( 16,  17,  20, 255);
const ImU32 COL_PANEL    = IM_COL32( 26,  28,  33, 255);
const ImU32 COL_TEXT     = IM_COL32(232, 234, 238, 255);
const ImU32 COL_DIM      = IM_COL32(138, 144, 156, 255);
const ImU32 COL_ACCENT   = IM_COL32( 94, 168, 255, 255);
/* Tuning: warm rather than blue, so it does not read as another tempo. */
const ImU32 COL_ACCENT_T = IM_COL32(236, 196,  96, 255);
const ImU32 COL_ACCENT_D = IM_COL32( 30,  58,  92, 255);
const ImU32 COL_HOVER    = IM_COL32( 42,  52,  66, 255);
const ImU32 COL_BEAT_ON  = IM_COL32(255, 214,  92, 255);
const ImU32 COL_BEAT_OFF = IM_COL32( 62,  66,  76, 255);
const ImU32 COL_WARN     = IM_COL32(255, 122, 106, 255);
const ImU32 COL_GOOD     = IM_COL32(112, 206, 142, 255);
/* Segue. Orange rather than the click's yellow, because "do not stop playing"
 * is a different kind of news from "here is the beat" and should not be
 * confused with it at a glance across a stage. */
const ImU32 COL_SEGUE    = IM_COL32(255, 146,  48, 255);

/* How long before a segue the screen starts saying so.
 *
 * Four bars is the phrase a band already counts in and out of, so the
 * warning arrives on a boundary somebody is listening for rather than at an
 * arbitrary number of seconds. At 120 in 4/4 it is eight seconds, which is
 * enough to look up and not so long that it becomes wallpaper. */
const float SEGUE_WARN_BARS = 4.0f;

/* 0 while the segue is further off than that, rising to 1 as it lands. */
float segue_warning(const bt_ui_state &st) {
    if (st.segue_bars < 0.0f || st.segue_bars > SEGUE_WARN_BARS) return 0.0f;
    const float t = 1.0f - st.segue_bars / SEGUE_WARN_BARS;
    return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
}

/* The pulse, in time with the click.
 *
 * On the beat rather than at a rate of its own: something moving with the
 * music is read as part of it instead of as an alarm, and it can be
 * counted - four, three, two, one. The downbeat is the strong one. Squared,
 * so it hits on the beat and falls away rather than throbbing evenly, which
 * is what the eye reads as "now" instead of "something is flashing". */
float beat_pulse(const bt_ui_state &st) {
    const float p = (1.0f - st.beat_phase) * (1.0f - st.beat_phase);
    return p * (st.beat_in_bar == 0 ? 1.0f : 0.62f);
}

void text_at(ImDrawList *dl, ImFont *font, float size, ImVec2 p, ImU32 col,
             const char *s) {
    dl->AddText(font, size, p, col, s);
}

float text_w(ImFont *font, float size, const char *s) {
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, s).x;
}

void fmt_clock(char *dst, size_t cap, double sec) {
    bool neg = sec < 0;
    if (neg) sec = -sec;
    int m = (int)(sec / 60.0);
    std::snprintf(dst, cap, "%s%d:%04.1f", neg ? "-" : "", m, sec - m * 60.0);
}

/* The audio interface, as a dot and a name. Green when a stream is open, red
 * when it is not - and when it is not, why. */
/* One source for what the badge says, so measuring it and drawing it cannot
 * disagree - the footer has to know how much room it leaves. */
void device_badge_label(const bt_ui_state &st, char *out, size_t cap) {
    if (st.device_live) {
        /* The running xrun total belongs here, including when it is zero.
         * Shown only on a problem it is correct for stage and useless for
         * confidence: "no badge" and "never counted" look identical, and
         * after a set you want to know which. */
        std::snprintf(out, cap, "%s  \xc2\xb7  %llu xrun%s",
                      (st.device_name && st.device_name[0]) ? st.device_name : "audio ready",
                      (unsigned long long)st.xruns, st.xruns == 1 ? "" : "s");
    } else {
        std::snprintf(out, cap, "%s",
                      (st.device_note && st.device_note[0]) ? st.device_note
                                                            : "no audio device");
    }
}

float device_badge_w(ImFont *f, const bt_ui_state &st, ImVec2 sz) {
    char label[224];
    device_badge_label(st, label, sizeof(label));
    const float ts = sz.y * 0.021f;
    /* The text, plus the dot and the gap it sits in. */
    return text_w(f, ts, label) + ts * 1.6f;
}

void draw_device_badge(ImDrawList *dl, const bt_ui_state &st, ImVec2 sz,
                       float cy, bool with_name) {
    ImFont *f = ImGui::GetFont();
    const float pad = sz.x * 0.03f;
    /* Small on purpose. Green is good and beyond that it is not something to
     * be looking at - it earns a corner, not attention. */
    const float ts  = sz.y * 0.021f;
    const float r   = ts * 0.40f;

    char live_label[224];
    device_badge_label(st, live_label, sizeof(live_label));
    const char *label = live_label;
    if (!with_name && st.device_live) return;   /* silence is the good news */

    float tw = text_w(f, ts, label);
    float x  = sz.x - pad - tw;

    const ImU32 txt = !st.device_live ? COL_WARN
                    : (st.xruns ? COL_BEAT_ON : COL_DIM);
    const ImU32 dot = !st.device_live ? COL_WARN
                    : (st.xruns ? COL_BEAT_ON : COL_GOOD);
    text_at(dl, f, ts, ImVec2(x, cy - ts * 0.5f), txt, label);
    dl->AddCircleFilled(ImVec2(x - r * 3.0f, cy), r, dot, 24);
    if (!st.device_live)
        dl->AddCircle(ImVec2(x - r * 3.0f, cy), r * 1.9f, COL_WARN, 24,
                      sz.y * 0.0025f);
}

/* Q: that it is armed, and that it just did something.
 *
 * A line of its own rather than another key in the hints: that line is a
 * menu of things you may do, and this is a statement that the program is in
 * a mode. Amber, because forgetting it is on is the failure worth catching,
 * and amber is what this program uses for "look at this". Only on screen
 * while armed, which is never at the start of a session.
 *
 * `at` is the top left corner, or the top right one with from_right - the
 * stopped screen has a whole line for this and the playing screen does not,
 * so there it hangs off the right edge under the bar number.
 *
 * The press itself sends nothing and changes nothing on stage - which is
 * what makes it safe to do mid-song, and also means this line is the only
 * confirmation there can be that it worked. So for a bar or two the line
 * becomes a filled block naming the bar that was written down: a block of
 * colour arriving is visible from a few feet away out of the corner of an
 * eye, which a changed sentence is not. Naming the bar is the part worth
 * having - it is the one thing about the press that could be wrong. */
void draw_tap_badge(ImDrawList *dl, const bt_ui_state &st, ImVec2 sz,
                    ImVec2 at, bool from_right = false) {
    ImFont *f = ImGui::GetFont();
    /* The flash is a little larger than the mode line it replaces: one is a
     * thing to notice from where you are standing, the other a reminder for
     * when you look. */
    const float ts = sz.y * (st.tap_flash ? 0.030f : 0.026f);
    if (st.tap_flash) {
        char lbl[48];
        std::snprintf(lbl, sizeof(lbl), "CUE ADDED  \xc2\xb7  BAR %d",
                      st.tap_flash_bar);
        const float w = text_w(f, ts, lbl) + ts * 1.1f;
        const float x = from_right ? at.x - w : at.x;
        dl->AddRectFilled(ImVec2(x, at.y), ImVec2(x + w, at.y + ts * 1.6f),
                          COL_ACCENT_T, ts * 0.30f);
        text_at(dl, f, ts, ImVec2(x + ts * 0.55f, at.y + ts * 0.28f),
                IM_COL32(26, 18, 8, 255), lbl);
        return;
    }
    if (!st.tap_armed) return;
    const char *lbl = "Q  ARMED - adds a light cue at the bar you are in";
    const float x = from_right ? at.x - text_w(f, ts, lbl) : at.x;
    text_at(dl, f, ts, ImVec2(x, at.y), COL_ACCENT_T, lbl);
}

/* Whether the next song needs a different guitar from the one in your hands.
 *
 * Compared without case, because this is free text somebody typed twice:
 * "Eb" and "eb" are the same tuning and a badge saying otherwise would be
 * crying wolf at exactly the thing it exists to flag. A next song with no
 * tuning written down says nothing, so it gets no badge; a *current* song
 * with none counts as different, because "we do not know what you are
 * holding" is not the same as "it is already right".
 */
unsigned char lower_ascii(char c) {
    const unsigned char u = (unsigned char)c;
    return (u >= 'A' && u <= 'Z') ? (unsigned char)(u + 32) : u;
}

bool same_tuning(const char *a, const char *b) {
    if (!a || !b) return a == b;
    for (;; a++, b++) {
        const unsigned char la = lower_ascii(*a), lb = lower_ascii(*b);
        if (la != lb) return false;
        if (!la) return true;
    }
}

/* The next song's tuning, drawn one of two ways.
 *
 * The same tuning as the song playing is a reassurance and reads as small
 * warm text, which is what it has always been. A different one is an
 * instruction - put this guitar down and pick that one up - and it is the
 * only thing on the screen that asks the band to do something with their
 * hands before the next song starts. So it becomes a filled block, the same
 * vocabulary the segue badge uses and for the same reason: under stage
 * lights a block of colour reads from the back and a word does not.
 *
 * `max_x` is the first pixel it must not reach - whatever shares its line.
 * A block is wider than the words in it, so on a narrow window, or behind a
 * long title, it gives the padding up and stays words rather than growing
 * into the thing beside it.
 *
 * Returns where it ends, so a caller can keep laying things out after it. */
float draw_next_tuning(ImDrawList *dl, ImVec2 at, float size, float max_x,
                       const char *now, const char *next) {
    if (!next || !next[0]) return at.x;
    ImFont *f = ImGui::GetFont();
    char lbl[64];

    std::snprintf(lbl, sizeof(lbl), "TUNING  %s", next);
    const float w = text_w(f, size, lbl) + size * 1.1f;

    if (same_tuning(now, next) || at.x + w > max_x) {
        text_at(dl, f, size, at, COL_ACCENT_T, lbl);
        return at.x + text_w(f, size, lbl);
    }

    /* Lifted by the padding it gains, so the text inside the block sits on
     * the same baseline as the words beside it rather than below them. */
    const float y = at.y - size * 0.28f;
    dl->AddRectFilled(ImVec2(at.x, y), ImVec2(at.x + w, y + size * 1.6f),
                      COL_ACCENT_T, size * 0.30f);
    text_at(dl, f, size, ImVec2(at.x + size * 0.55f, at.y),
            IM_COL32(26, 18, 8, 255), lbl);
    return at.x + w;
}

/* ------------------------------------------------------------- stopped */

/* The fullscreen corner.
 *
 * F11 does this and keeps doing it, but a key you have to already know about
 * is not a control: somebody setting up ten minutes before a show should be
 * able to see the way to a full screen. Drawn as geometry rather than a
 * glyph, so it cannot depend on what a font happens to carry.
 *
 * On the set list only, never while a song plays. A click target in the
 * corner of a screen the band is reading mid-song is a way to lose the
 * lights to a stray hand, and F11 is still there for anyone wanting out in
 * a hurry. */
void draw_fullscreen_button(ImDrawList *dl, const bt_ui_state &st, ImVec2 sz,
                            bt_ui_result &res) {
    const float pad  = sz.x * 0.03f;
    const float side = sz.y * 0.030f;        /* the icon's own square     */
    const float hit  = side * 1.9f;          /* generous, for a stage jab */
    const ImVec2 c(sz.x - pad - side * 0.5f, pad * 0.6f + side * 1.1f);

    const ImVec2 lo(c.x - hit * 0.5f, c.y - hit * 0.5f);
    const ImVec2 hi(c.x + hit * 0.5f, c.y + hit * 0.5f);
    const ImVec2 m = ImGui::GetIO().MousePos;
    const bool over = m.x >= lo.x && m.x <= hi.x && m.y >= lo.y && m.y <= hi.y;
    if (over) {
        dl->AddRectFilled(lo, hi, COL_HOVER, side * 0.22f);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            res.click = bt_ui_click::fullscreen;
    }

    /* Four corner brackets: out at the corners means "go bigger", pulled in
     * towards the middle means "come back". */
    const float half = side * 0.5f;
    const float in   = st.fullscreen ? side * 0.17f : 0.0f;
    const float arm  = side * 0.34f;
    const ImU32 col  = over ? COL_TEXT : COL_DIM;
    for (int i = 0; i < 4; i++) {
        const float sx = (i & 1) ? 1.0f : -1.0f;
        const float sy = (i & 2) ? 1.0f : -1.0f;
        const ImVec2 k(c.x + sx * (half - in), c.y + sy * (half - in));
        dl->AddLine(k, ImVec2(k.x - sx * arm, k.y), col, 2.0f);
        dl->AddLine(k, ImVec2(k.x, k.y - sy * arm), col, 2.0f);
    }
}

void draw_setlist(ImDrawList *dl, const bt_ui_state &st, ImVec2 sz,
                  bt_ui_result &res) {
    ImFont *f = ImGui::GetFont();
    const float pad = sz.x * 0.03f;

    const float title_sz = sz.y * 0.055f;
    text_at(dl, f, title_sz, ImVec2(pad, pad * 0.6f), COL_TEXT,
            st.setlist ? st.setlist->name : "No set list");

    char sub[64];
    std::snprintf(sub, sizeof(sub), "%d songs",
                  st.setlist ? st.setlist->nsongs : 0);
    text_at(dl, f, title_sz * 0.55f,
            ImVec2(pad, pad * 0.6f + title_sz * 1.05f), COL_DIM, sub);

    draw_fullscreen_button(dl, st, sz, res);

    const float list_top = pad * 0.6f + title_sz * 2.0f;
    const float foot_h   = sz.y * 0.10f;
    const float row_h    = sz.y * 0.082f;
    const float row_sz   = row_h * 0.46f;

    if (!st.setlist) return;

    /* Keep the selection in view without a scrollbar to hunt for: show a
     * window of rows centred on it. */
    /* Only count rows that fit *entirely* above the footer. Rounding up here
     * is what clipped the last row. */
    int visible = (int)((sz.y - list_top - foot_h) / row_h);
    if (visible < 1) visible = 1;
    if (list_top + visible * row_h > sz.y - foot_h) visible--;
    if (visible < 1) visible = 1;
    int first = st.selected - visible / 2;
    if (first > st.setlist->nsongs - visible) first = st.setlist->nsongs - visible;
    if (first < 0) first = 0;

    const ImVec2 mouse = ImGui::GetIO().MousePos;

    for (int i = first; i < st.setlist->nsongs && i < first + visible; i++) {
        const bt_song &s = st.setlist->song[i];
        float y = list_top + (i - first) * row_h;
        bool sel = (i == st.selected);

        const bool hot = mouse.x >= pad * 0.5f && mouse.x <= sz.x - pad * 0.5f &&
                         mouse.y >= y && mouse.y <= y + row_h * 0.92f;
        if (hot) {
            if (!sel)
                dl->AddRectFilled(ImVec2(pad * 0.5f, y),
                                  ImVec2(sz.x - pad * 0.5f, y + row_h * 0.92f),
                                  COL_HOVER, row_h * 0.12f);
            /* One click chooses, two plays. Choosing on a single click and
             * playing on a double is what a list of songs does everywhere
             * else, and on a stage an accidental single click is harmless
             * while an accidental start is not. */
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                res.click = bt_ui_click::select;
                res.song  = i;
            }
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                res.click = bt_ui_click::play;
                res.song  = i;
            }
        }

        if (sel)
            dl->AddRectFilled(ImVec2(pad * 0.5f, y),
                              ImVec2(sz.x - pad * 0.5f, y + row_h * 0.92f),
                              COL_ACCENT_D, row_h * 0.12f);

        /* The playing song keeps a marker even while you browse elsewhere,
         * so browsing can never be mistaken for having changed song. */
        if (i == st.current)
            dl->AddRectFilled(ImVec2(pad * 0.5f, y),
                              ImVec2(pad * 0.5f + row_h * 0.08f, y + row_h * 0.92f),
                              COL_ACCENT, row_h * 0.04f);

        char num[8];
        std::snprintf(num, sizeof(num), "%d", i + 1);
        text_at(dl, f, row_sz, ImVec2(pad * 1.4f, y + row_h * 0.22f),
                sel ? COL_TEXT : COL_DIM, num);

        text_at(dl, f, row_sz, ImVec2(pad * 3.2f, y + row_h * 0.22f),
                sel ? COL_TEXT : COL_TEXT, s.title);

        if (s.artist[0]) {
            float tw = text_w(f, row_sz, s.title);
            text_at(dl, f, row_sz * 0.8f,
                    ImVec2(pad * 3.4f + tw, y + row_h * 0.30f), COL_DIM, s.artist);
        }

        char bpm[16];
        std::snprintf(bpm, sizeof(bpm), "%.0f",
                      s.tempo.nseg ? s.tempo.seg[0].bpm : 0.0);
        text_at(dl, f, row_sz, ImVec2(sz.x - pad * 1.2f - text_w(f, row_sz, bpm),
                                      y + row_h * 0.22f),
                sel ? COL_TEXT : COL_DIM, bpm);

        /* Tuning sits left of the tempo. It is the one that makes somebody
         * pick up a different guitar, so it wants reading before the song
         * starts rather than during it. */
        /* A song that runs into the next one, marked where the set is read.
         * A plain down arrow: the font has no U+21B3, so the curved one it
         * used to draw came out as the missing-glyph box, which reads as an
         * error rather than as information. The arrows in the footer prove
         * this one renders. */
        if (s.on_end == BT_ON_END_NEXT) {
            /* Sized against the row rather than the row's text, so it reads
             * from the back of a stage at a glance - it marks where the set
             * does not stop, which is the one thing nobody wants to find out
             * by being wrong about it. Centred from its own size so it stays
             * put as it grows. */
            const float ms = row_h * 0.72f;
            /* Right-aligned into the gap before the title rather than placed
             * at a fixed offset from the number: the arrow grew, and a fixed
             * offset put it through the first letter of the song on a narrow
             * window. Measured from its own width so it cannot do that
             * again at any size. */
            const char *mark = "\xe2\x86\x93";
            text_at(dl, f, ms,
                    ImVec2(pad * 3.2f - text_w(f, ms, mark) - pad * 0.22f,
                           y + (row_h - ms) * 0.5f),
                    COL_SEGUE, mark);
        }

        if (s.tuning[0]) {
            /* Right-aligned in a column of its own. Positioning it relative
             * to the tempo's width made the column ragged, because "93" and
             * "156" are not the same size. */
            const float bpm_col = text_w(f, row_sz, "888");
            const float right   = sz.x - pad * 1.2f - bpm_col - pad * 0.9f;
            text_at(dl, f, row_sz,
                    ImVec2(right - text_w(f, row_sz, s.tuning), y + row_h * 0.22f),
                    COL_ACCENT_T, s.tuning);
        }
    }

    /* Loading, over the middle of the list. A song played earlier has been
     * freed to keep memory bounded, and coming back to it costs a moment -
     * which is fine, as long as the screen says so rather than appearing to
     * ignore the key. */
    if (st.loading && st.setlist &&
        st.loading_song >= 0 && st.loading_song < st.setlist->nsongs) {
        const float bh = sz.y * 0.16f;
        const float by = (sz.y - foot_h) * 0.5f - bh * 0.5f;
        dl->AddRectFilled(ImVec2(0, by), ImVec2(sz.x, by + bh),
                          IM_COL32(18, 22, 28, 242));
        dl->AddRectFilled(ImVec2(0, by), ImVec2(sz.x, by + sz.y * 0.004f), COL_ACCENT);

        const char *t = st.setlist->song[st.loading_song].title;
        char msg[160];
        std::snprintf(msg, sizeof(msg), "LOADING   %s", t);
        const float ms = bh * 0.34f;
        text_at(dl, f, ms, ImVec2((sz.x - text_w(f, ms, msg)) * 0.5f,
                                  by + bh * 0.24f), COL_TEXT, msg);
        const char *sub = "it will start on its own";
        const float ss = bh * 0.19f;
        text_at(dl, f, ss, ImVec2((sz.x - text_w(f, ss, sub)) * 0.5f,
                                  by + bh * 0.64f), COL_DIM, sub);
    }

    /* Footer: the keys, because this is driven from the keyboard, and the
     * state of the audio interface, because "am I plugged in and ready" is
     * the question you ask before counting a song in. */
    float fy = sz.y - foot_h;
    dl->AddRectFilled(ImVec2(0, fy), ImVec2(sz.x, sz.y), COL_PANEL);
    const float key_sz = foot_h * 0.34f;

    /* The hints and the interface badge both live on this line and used to
     * be drawn over each other on a narrow window - "E edit" ended up inside
     * the device name. Drop the least load-bearing hints until what is left
     * fits: the keys are a reminder, and the badge answers "am I plugged in",
     * which is the question somebody actually has before counting a song in.
     */
    static const char *const hints[] = {
        "CLICK  choose      DOUBLE-CLICK or SPACE  play      \xe2\x86\x91 \xe2\x86\x93  choose"
        "      N  next song      E  edit",
        "CLICK  choose      SPACE  play      \xe2\x86\x91 \xe2\x86\x93  choose      E  edit",
        "SPACE  play      \xe2\x86\x91 \xe2\x86\x93  choose      E  edit",
        "SPACE  play      E  edit",
        "",
    };
    /* With lighting running, B is the one key somebody needs under pressure
     * and is least likely to have memorised, so it survives further down the
     * list than "next song" does. Offered only when the cue file defines the
     * look, because a key that does nothing is worse than no key. */
    static const char *const hints_lit[] = {
        "CLICK  choose      DOUBLE-CLICK or SPACE  play      \xe2\x86\x91 \xe2\x86\x93  choose"
        "      N  next song      B  between songs      E  edit",
        "CLICK  choose      SPACE  play      \xe2\x86\x91 \xe2\x86\x93  choose"
        "      B  between songs      E  edit",
        "SPACE  play      \xe2\x86\x91 \xe2\x86\x93  choose      B  between songs      E  edit",
        "SPACE  play      B  between songs      E  edit",
        "B  between songs      E  edit",
        "",
    };
    const char *const *use = st.between_songs_ready ? hints_lit : hints;
    const size_t nuse = st.between_songs_ready
                      ? sizeof(hints_lit) / sizeof(hints_lit[0])
                      : sizeof(hints) / sizeof(hints[0]);
    /* A gap, not merely an absence of overlap: text that ends exactly
     * where the badge starts reads as one run-on line. */
    const float room = sz.x - pad * 2.0f - device_badge_w(f, st, sz) - pad;
    for (size_t i = 0; i < nuse; i++) {
        if (!*use[i] || text_w(f, key_sz, use[i]) <= room) {
            if (*use[i])
                text_at(dl, f, key_sz, ImVec2(pad, fy + foot_h * 0.32f),
                        COL_TEXT, use[i]);
            break;
        }
    }

    draw_tap_badge(dl, st, sz, ImVec2(pad, fy - sz.y * 0.039f));
    draw_device_badge(dl, st, sz, fy + foot_h * 0.5f, true);
}

/* ------------------------------------------------------------- playing */

void draw_playing(ImDrawList *dl, const bt_ui_state &st, ImVec2 sz) {
    ImFont *f = ImGui::GetFont();
    const float pad = sz.x * 0.03f;
    const float segue_t = segue_warning(st);

    /* The last bars of a song that runs into the next one are warned about
     * by a border, pulsing on the beat, drawn at the very end of this
     * function - see there for why it is a border and nothing else.
     *
     * An earlier version also warmed the whole screen behind it, orange at
     * five to twelve percent. On a real stage it turned out to add nothing
     * the border was not already saying, and a wash across the whole screen
     * is paid for in the legibility of everything on it. The border is the
     * warning; the screen underneath it stays the colour it always is. */
    const bt_song *s = (st.setlist && st.current >= 0)
                     ? &st.setlist->song[st.current] : nullptr;
    const bool counting = st.playhead < 0;

    /* ---- the top right column, measured before anything is drawn ------
     *
     * The bar you are in, the lighting look that is up, and the bar the next
     * one is due on. One stack, right-aligned, in that order, because they
     * are one thought: where am I, what is the rig doing, when does it
     * change. Read as a column they answer each other - "bar 19, chorus, and
     * it moves at 23" - which is a different and more useful sentence than
     * any of the three alone, and it is why the bar number is worth size
     * again after a release of being deliberately small.
     *
     * Measured first because the left side has to know how much room is
     * left: a long song title or a long note would otherwise run underneath
     * a column that is now several lines deep. */
    char  bar_txt[16]            = "";
    char  next_txt[BT_MAX_CUE + 32] = "";
    const char *now_txt          = nullptr;
    const float bar_sz           = sz.y * 0.145f;
    const float bar_lbl_sz       = sz.y * 0.032f;
    const float now_sz           = sz.y * 0.070f;
    const float next_sz          = sz.y * 0.050f;
    float right_w = 0.0f;

    if (!counting && !st.armed) {
        std::snprintf(bar_txt, sizeof(bar_txt), "%d", st.bar);
        right_w = text_w(f, bar_sz, bar_txt);
    }
    /* Only for a song that has cues. A set list with no lighting looks
     * exactly as it did, with nothing to explain. */
    if (st.cue_any && !st.armed) {
        /* Before the first cue of a song there is no look to name, and a cue
         * may have been left with no description at all. The dash says so;
         * an empty space where a name goes reads as a bug. */
        now_txt = (st.cue_now && st.cue_now[0]) ? st.cue_now : "-";
        const float nw = text_w(f, now_sz, now_txt);
        if (nw > right_w) right_w = nw;
        if (st.cue_more) {
            if (st.cue_next && st.cue_next[0])
                std::snprintf(next_txt, sizeof(next_txt),
                              "\xe2\x86\x92  bar %d  %s",
                              st.cue_next_bar, st.cue_next);
            else
                std::snprintf(next_txt, sizeof(next_txt), "\xe2\x86\x92  bar %d",
                              st.cue_next_bar);
            const float xw = text_w(f, next_sz, next_txt);
            if (xw > right_w) right_w = xw;
        }
    }

    /* ---- header: what is playing, large ------------------------------
     *
     * This used to be a line of small grey text, on the reasoning that you
     * know what you are playing. True, and it is still the thing a glance
     * from across the stage should answer first - "where are we" is a
     * question other people ask too. */
    char pos[32];
    std::snprintf(pos, sizeof(pos), "%d / %d", st.current + 1,
                  st.setlist ? st.setlist->nsongs : 0);
    const float pos_sz = sz.y * 0.042f;
    text_at(dl, f, pos_sz, ImVec2(pad, sz.y * 0.035f), COL_DIM, pos);

    if (s) {
        const float title_sz = sz.y * 0.105f;
        const float sub_sz   = sz.y * 0.055f;
        const float title_y  = sz.y * 0.075f;
        text_at(dl, f, title_sz, ImVec2(pad, title_y), COL_TEXT, s->title);
        float ay = sz.y * 0.195f;
        float ax = pad;
        if (s->artist[0]) {
            /* Beside the title, not under it: "song by artist" is one
             * answer to one question and reads faster on one line - and it
             * leaves the line below to the tuning, which is the thing
             * somebody actually has to act on.
             *
             * Unless it does not fit. The bar number owns the top right
             * corner, and a long title plus a long artist would run
             * underneath it; then the artist goes back to its own line,
             * which is only where it used to live.
             *
             * Measured against the bar number alone rather than the whole
             * right column: the column's lower lines start below this one,
             * and reserving their width here would push the artist onto its
             * own line for titles that fit perfectly well. */
            const float x = pad + text_w(f, title_sz, s->title) + pad * 0.6f;
            const float room = sz.x - pad * 2.0f - text_w(f, bar_sz, "000");
            if (x + text_w(f, sub_sz, s->artist) < room) {
                /* Onto the title's baseline rather than its top edge. */
                text_at(dl, f, sub_sz,
                        ImVec2(x, title_y + (title_sz - sub_sz) * 0.78f),
                        COL_DIM, s->artist);
            } else {
                text_at(dl, f, sub_sz, ImVec2(ax, ay), COL_DIM, s->artist);
                ax += text_w(f, sub_sz, s->artist) + pad * 0.8f;
            }
        }
        /* Beside the artist, in the warm colour it has everywhere else, so
         * glancing up mid-song answers "am I on the right guitar". */
        if (s->tuning[0]) {
            char lbl[48];
            std::snprintf(lbl, sizeof(lbl), "TUNING  %s", s->tuning);
            /* Larger than the artist it sits beside, because it is the one
             * thing here somebody has to act on, and it is read from across
             * a stage. Nudged down by the difference so the two still sit on
             * one baseline rather than one appearing to float. */
            const float tun_sz = sz.y * 0.065f;
            text_at(dl, f, tun_sz, ImVec2(ax, ay - (tun_sz - sub_sz)),
                    COL_ACCENT_T, lbl);
        }
        /* Whatever you wrote to read mid-song. Under the title line, in plain
         * white - it is a note to yourself, not a status. Sized for the far
         * side of a stage rather than for the person at the laptop.
         *
         * This is the one free-form sentence on the screen, and it shares a
         * row with the right-hand column, so it is the one that yields:
         * shrunk to whatever room the column leaves rather than drawn
         * straight through it. Down to a floor, because a note too small to
         * read from where you are standing is the same as no note. */
        if (s->cue[0]) {
            float cs = sz.y * 0.052f;
            const float room = sz.x - pad * 2.0f - right_w - pad * 0.8f;
            const float cw   = text_w(f, cs, s->cue);
            if (cw > room && room > 0.0f) {
                cs *= room / cw;
                if (cs < sz.y * 0.032f) cs = sz.y * 0.032f;
            }
            text_at(dl, f, cs, ImVec2(pad, sz.y * 0.262f), COL_TEXT, s->cue);
        }
    }

    /* ---- the top right column, drawn ---------------------------------
     *
     * Right-aligned, all three on the same edge, so the eye has one place to
     * go rather than three. */
    if (bar_txt[0]) {
        const char *lbl = "BAR";
        text_at(dl, f, bar_lbl_sz,
                ImVec2(sz.x - pad - text_w(f, bar_lbl_sz, lbl), sz.y * 0.028f),
                COL_DIM, lbl);
        text_at(dl, f, bar_sz,
                ImVec2(sz.x - pad - text_w(f, bar_sz, bar_txt), sz.y * 0.052f),
                COL_TEXT, bar_txt);
    }

    /* "Chorus 1", "Bridge" - the description typed beside the cue, which
     * until recently existed only in the editor. On stage it answers two
     * questions at once: the band's "where are we in this song", and, while
     * a show is being built, whether the change landed on the bar it was
     * meant to. The bar the next one is due on is the other half of that: a
     * change you can see coming is one you can check.
     *
     * No "LIGHTS" in front of it. The blue is what says which line this is,
     * and a word repeated on screen all night is clutter. */
    if (now_txt) {
        text_at(dl, f, now_sz,
                ImVec2(sz.x - pad - text_w(f, now_sz, now_txt), sz.y * 0.204f),
                COL_ACCENT, now_txt);
        if (next_txt[0])
            text_at(dl, f, next_sz,
                    ImVec2(sz.x - pad - text_w(f, next_sz, next_txt),
                           sz.y * 0.284f),
                    COL_DIM, next_txt);
    }

    /* Armed to tap cues in, and what the last press wrote down.
     *
     * At the foot of that same column, on purpose: the bar is what somebody
     * tapping cues in is watching, "did that land" is a question about a
     * bar, and the answer belongs under the bar rather than across the
     * screen from it. It sits where the column ends, which is higher up when
     * the song has no cues to list. */
    if (!st.armed)
        draw_tap_badge(dl, st, sz,
                       ImVec2(sz.x - pad, sz.y * (st.cue_any ? 0.340f : 0.215f)),
                       true);

    /* ---- stopped, holding here -----------------------------------------
     *
     * A still metronome says nothing, so the middle of the screen goes to
     * the thing that matters between songs: what one key is about to start. */
    if (st.armed) {
        const bt_song *q = (st.setlist && st.armed_song >= 0 &&
                            st.armed_song < st.setlist->nsongs)
                         ? &st.setlist->song[st.armed_song] : nullptr;

        text_at(dl, f, sz.y * 0.040f, ImVec2(pad, sz.y * 0.430f), COL_DIM,
                q ? "UP NEXT" : "END OF SET");
        if (q) {
            text_at(dl, f, sz.y * 0.115f, ImVec2(pad, sz.y * 0.480f),
                    COL_TEXT, q->title);
            float ay = sz.y * 0.620f, ax = pad;
            if (q->artist[0]) {
                text_at(dl, f, sz.y * 0.055f, ImVec2(ax, ay), COL_DIM, q->artist);
                ax += text_w(f, sz.y * 0.055f, q->artist) + pad * 0.8f;
            }
            /* The same badge as the footer's, and this is the moment it is
             * really for: stopped between songs, one key from starting, with
             * time to pick up the other guitar. Compared against the song
             * that just played rather than the one before whatever is queued,
             * because what matters is the instrument in somebody's hands. */
            draw_next_tuning(dl, ImVec2(ax, ay), sz.y * 0.055f, sz.x - pad,
                             s ? s->tuning : nullptr, q->tuning);
            char bl[32];
            std::snprintf(bl, sizeof(bl), "%.0f BPM",
                          q->tempo.nseg ? q->tempo.seg[0].bpm : 0.0);
            text_at(dl, f, sz.y * 0.040f,
                    ImVec2(sz.x - pad - text_w(f, sz.y * 0.040f, bl), sz.y * 0.500f),
                    COL_DIM, bl);
        }

        const float kl = sz.y * 0.030f;
        text_at(dl, f, kl, ImVec2(pad, sz.y * 0.720f), COL_DIM,
                "SPACE  start it      \xe2\x86\x91 \xe2\x86\x93  choose another"
                "      L  the set list");

        draw_device_badge(dl, st, sz, sz.y * 0.945f, true);
        return;
    }

    /* ---- the metronome: centre screen, the biggest thing on it --------
     *
     * During the count-in it moves down and shrinks to make room for the
     * number, which is what matters in that moment. Once the song starts it
     * takes the middle of the screen back. */
    int n = st.beats_per_bar > 0 ? st.beats_per_bar : 4;
    if (n > 16) n = 16;
    const float cy    = counting ? sz.y * 0.675f : sz.y * 0.540f;
    const float r_max = counting ? sz.y * 0.072f : sz.y * 0.105f;

    /* Size the dots to the bar rather than fixing them: 7/8 has to fit the
     * same width 4/4 does, without either looking apologetic. */
    float gap = (sz.x - pad * 2.0f) / (float)(n + 1);
    float r   = gap * 0.34f;
    if (r > r_max) r = r_max;
    gap = r * 3.1f;

    float total = (n - 1) * gap;
    float cx = (sz.x - total) * 0.5f;

    for (int i = 0; i < n; i++) {
        bool on   = (i == st.beat_in_bar);
        bool down = (i == 0);
        float rr  = on ? r * 1.22f : r;
        ImVec2 c(cx + i * gap, cy);

        if (on) {
            /* A soft ring around the live beat so it reads from a distance
             * as movement, not just a colour change. Kept faint - at full
             * strength it muddies into the dot and the edge is what the eye
             * actually tracks. */
            dl->AddCircleFilled(c, rr * 1.42f, IM_COL32(255, 214, 92, 26), 48);
            dl->AddCircleFilled(c, rr, COL_BEAT_ON, 48);
        } else {
            dl->AddCircleFilled(c, rr, COL_BEAT_OFF, 48);
            /* The one is outlined even when it is not lit, so you can see
             * where the bar starts without waiting for it. */
            if (down) dl->AddCircle(c, rr * 1.28f, COL_DIM, 48, sz.y * 0.004f);
        }
    }

    /* ---- count-in: the number, above the dots, dominant ---------------
     * Sized and placed to clear the metronome rather than land on top of it,
     * which is what the first version of this did. */
    if (counting) {
        char big[16];
        std::snprintf(big, sizeof(big), "%d", st.count_in_left);
        const float big_sz = sz.y * 0.235f;
        float bw = text_w(f, big_sz, big);
        text_at(dl, f, big_sz, ImVec2((sz.x - bw) * 0.5f, sz.y * 0.255f),
                COL_BEAT_ON, big);

        const char *lbl = "COUNT IN";
        float ls = sz.y * 0.038f;
        text_at(dl, f, ls, ImVec2((sz.x - text_w(f, ls, lbl)) * 0.5f,
                                  sz.y * 0.500f), COL_BEAT_ON, lbl);
    }

    /* ---- quiet row: tempo, clock, position ---------------------------- */
    const float small = sz.y * 0.040f;
    char tempo[32];
    std::snprintf(tempo, sizeof(tempo), "%.1f BPM", st.bpm);
    text_at(dl, f, small, ImVec2(pad, sz.y * 0.735f), COL_DIM, tempo);
    (void)0;

    if (st.show_clock) {
        char clock[32];
        fmt_clock(clock, sizeof(clock), st.elapsed_sec);
        text_at(dl, f, small,
                ImVec2(sz.x - pad - text_w(f, small, clock), sz.y * 0.735f),
                COL_DIM, clock);
    }

    if (st.total_sec > 0.0) {
        float t = (float)(st.elapsed_sec / st.total_sec);
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        float py = sz.y * 0.795f;
        dl->AddRectFilled(ImVec2(pad, py), ImVec2(sz.x - pad, py + sz.y * 0.006f),
                          COL_BEAT_OFF);
        dl->AddRectFilled(ImVec2(pad, py),
                          ImVec2(pad + (sz.x - pad * 2) * t, py + sz.y * 0.006f),
                          COL_ACCENT);
    }

    /* ---- what is next: unchanged, it works ---------------------------- */
    const float foot_h = sz.y * 0.155f;
    float fy = sz.y - foot_h;
    dl->AddRectFilled(ImVec2(0, fy), ImVec2(sz.x, sz.y), COL_PANEL);

    const float nl = foot_h * 0.26f;
    text_at(dl, f, nl, ImVec2(pad, fy + foot_h * 0.16f), COL_DIM, "NEXT");

    const bool has_next = st.setlist && st.current + 1 < st.setlist->nsongs;
    if (has_next) {
        const bt_song &nx = st.setlist->song[st.current + 1];
        const float ns = foot_h * 0.42f;
        text_at(dl, f, ns, ImVec2(pad, fy + foot_h * 0.42f), COL_TEXT, nx.title);
        if (nx.artist[0])
            text_at(dl, f, ns * 0.72f,
                    ImVec2(pad + text_w(f, ns, nx.title) + pad * 0.6f,
                           fy + foot_h * 0.50f), COL_DIM, nx.artist);
        /* Where the right-hand end of this strip is spoken for, which the
         * tuning below needs so the two cannot grow into each other. */
        float segue_x = sz.x - pad;
        if (s && s->on_end == BT_ON_END_NEXT) {
            /* A filled badge rather than coloured text. At the back of a
             * stage, under lights, a block of colour reads and a word does
             * not - and this is the one thing on the screen that changes what
             * the band does when the song ends. */
            /* Counting down once it is close. A number is the one part of
             * this that is not a matter of interpretation: the colour says
             * soon, the frame says how soon, and this says exactly. */
            char seg[24] = "SEGUE";
            if (segue_t > 0.0f) {
                int left = (int)(st.segue_bars + 0.999f);
                if (left < 1) left = 1;
                std::snprintf(seg, sizeof(seg), "SEGUE IN %d", left);
            }
            const float ss  = nl * 1.25f;
            const float tw3 = text_w(f, ss, seg);
            const float px  = sz.x - pad - tw3 - ss * 0.55f;
            const float py2 = fy + foot_h * 0.12f;
            dl->AddRectFilled(ImVec2(px, py2),
                              ImVec2(px + tw3 + ss * 1.1f, py2 + ss * 1.5f),
                              COL_SEGUE, ss * 0.30f);
            text_at(dl, f, ss, ImVec2(px + ss * 0.55f, py2 + ss * 0.22f),
                    IM_COL32(26, 18, 8, 255), seg);
            segue_x = px - pad * 0.5f;
        }

        /* The next song's tuning, which is the moment you would reach for a
         * different guitar - so it belongs here rather than only once the
         * song has started.
         *
         * Beside the song it belongs to, and smaller. In the opposite corner
         * it read as the tuning of what is playing now, which is the one
         * thing it must never be mistaken for. It grows into a filled block
         * when it differs from what is being played, because that is the
         * case where it stops being information and becomes something to do
         * - see draw_next_tuning. */
        {
            float tx = pad + text_w(f, ns, nx.title) + pad * 0.6f;
            if (nx.artist[0]) tx += text_w(f, ns * 0.72f, nx.artist) + pad * 0.6f;
            /* The segue badge owns the right end of this line when there
             * is one; segue_x is where it starts, or the margin when there
             * is not. */
            draw_next_tuning(dl, ImVec2(tx, fy + foot_h * 0.54f), ns * 0.60f,
                             segue_x, s ? s->tuning : nullptr, nx.tuning);
        }
    } else {
        text_at(dl, f, foot_h * 0.42f, ImVec2(pad, fy + foot_h * 0.42f), COL_DIM,
                "end of set");
    }

    if (st.xruns) {
        char x[48];
        std::snprintf(x, sizeof(x), "%llu XRUN", (unsigned long long)st.xruns);
        text_at(dl, f, small, ImVec2(sz.x - pad - text_w(f, small, x),
                                     sz.y * 0.675f), COL_WARN, x);
    }

    /* While playing, working audio needs no announcement - you can hear it.
     * Absent audio does. */
    draw_device_badge(dl, st, sz, sz.y * 0.675f, false);

    /* The segue frame, over everything including the footer, because it is
     * a frame around the screen rather than a thing on it.
     *
     * A border and nothing else. Peripheral vision is what anybody playing
     * has to spare, and it is good at edges and movement and poor at a slow
     * wash of colour - so the edge of the screen is exactly where this
     * belongs. A full-screen flash would also wash out the beat dots, which
     * are the one thing being watched at that moment, and a monitor strobing
     * at the tempo is not something to point at a stage. Pulsing on the beat
     * instead of at a rate of its own is what makes it countable - four,
     * three, two, one - rather than an alarm. */
    if (segue_t > 0.0f) {
        const float w = sz.y * (0.005f + 0.013f * segue_t);
        const float a = (0.30f + 0.70f * segue_t) *
                        (0.35f + 0.65f * beat_pulse(st));
        dl->AddRect(ImVec2(w * 0.5f, w * 0.5f),
                    ImVec2(sz.x - w * 0.5f, sz.y - w * 0.5f),
                    IM_COL32(255, 146, 48, (int)(a * 255.0f)), 0.0f, 0, w);
    }
}

} /* namespace */

bt_ui_result bt_ui_draw(const bt_ui_state &st) {
    bt_ui_result res;
    ImGuiIO &io = ImGui::GetIO();
    ImVec2 sz = io.DisplaySize;

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(sz);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("stage", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), sz, COL_BG);

    if (st.playing || st.armed) draw_playing(dl, st, sz);
    else            draw_setlist(dl, st, sz, res);

    ImGui::End();
    ImGui::PopStyleVar(2);
    return res;
}
