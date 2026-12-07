/* Copyright 2026 Gary Lobermier. Licensed under the Apache License, Version 2.0. */
#include "bt_test.h"
#include "backtrack/bt_model.h"

static const char *GOOD =
"{\n"
"  \"version\": 1,\n"
"  \"name\": \"Set List #1\",\n"
"  \"songs\": [\n"
"    {\n"
"      \"title\": \"1985\", \"artist\": \"Bowling for Soup\",\n"
"      \"tempo\": { \"bpm\": 156.0, \"sig\": [4,4], \"downbeat_ms\": 12.5 },\n"
"      \"count_in_bars\": 2, \"on_end\": \"next\",\n"
"      \"tracks\": [\n"
"        { \"name\": \"Click\", \"type\": \"click\", \"bus\": \"inear\" },\n"
"        { \"name\": \"Synth\", \"type\": \"audio\", \"bus\": \"foh\",\n"
"          \"file\": \"1985/synth.wav\", \"gain_db\": -2.0, \"offset_ms\": -15 }\n"
"      ]\n"
"    }\n"
"  ]\n"
"}\n";

static bt_err load(const char *text, bt_setlist **out) {
    int line = 0;
    return bt_setlist_load_mem(text, strlen(text), "", out, &line);
}

static void reject(const char *text, const char *why) {
    bt_setlist *sl = NULL;
    bt_err e = load(text, &sl);
    bt_checks++;
    if (e == BT_OK) {
        bt_fails++;
        fprintf(stderr, "  FAIL accepted bad set list (%s)\n", why);
        bt_setlist_free(sl);
    }
    BT_CHECK(sl == NULL);
}

static void test_good(void) {
    bt_setlist *sl = NULL;
    BT_CHECK_EQI(load(GOOD, &sl), BT_OK);
    if (!sl) return;

    BT_CHECK(strcmp(sl->name, "Set List #1") == 0);
    BT_CHECK_EQI(sl->nsongs, 1);

    const bt_song *s = &sl->song[0];
    BT_CHECK(strcmp(s->title, "1985") == 0);
    BT_CHECK(strcmp(s->artist, "Bowling for Soup") == 0);
    BT_CHECK_EQI(s->count_in_bars, 2);
    BT_CHECK_EQI(s->on_end, BT_ON_END_NEXT);
    BT_CHECK_EQI(s->tempo.nseg, 1);
    BT_CHECK_NEAR(s->tempo.seg[0].bpm, 156.0, 1e-9);
    BT_CHECK_NEAR(s->tempo.downbeat_ms, 12.5, 1e-9);
    BT_CHECK_EQI(s->tempo.sig_num, 4);

    BT_CHECK_EQI(s->ntracks, 2);
    BT_CHECK_EQI(s->track[0].type, BT_TRACK_CLICK);
    BT_CHECK(strcmp(s->track[0].bus, "inear") == 0);
    BT_CHECK_EQI(s->track[1].type, BT_TRACK_AUDIO);
    BT_CHECK(strcmp(s->track[1].file, "1985/synth.wav") == 0);
    BT_CHECK_NEAR(s->track[1].gain_db, -2.0, 1e-9);
    BT_CHECK_EQI(s->track[1].offset_ms, -15);

    bt_setlist_free(sl);
}

static void test_defaults(void) {
    const char *min =
    "{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},"
    "\"tracks\":[{\"type\":\"click\",\"bus\":\"inear\"}]}]}";
    bt_setlist *sl = NULL;
    BT_CHECK_EQI(load(min, &sl), BT_OK);
    if (!sl) return;
    BT_CHECK(strcmp(sl->song[0].title, "Untitled") == 0);
    BT_CHECK_EQI(sl->song[0].on_end, BT_ON_END_STOP);   /* stop is the default */
    BT_CHECK_EQI(sl->song[0].count_in_bars, 1);
    BT_CHECK_EQI(sl->song[0].tempo.sig_num, 4);
    bt_setlist_free(sl);
}

static void test_tempo_map_binding(void) {
    const char *tm =
    "{\"version\":1,\"songs\":[{\"tempo\":{\"map\":["
    "{\"beat\":0,\"bpm\":120},{\"beat\":16,\"bpm\":90}],\"sig\":[3,4]},"
    "\"tracks\":[{\"type\":\"click\",\"bus\":\"inear\"}]}]}";
    bt_setlist *sl = NULL;
    BT_CHECK_EQI(load(tm, &sl), BT_OK);
    if (!sl) return;
    BT_CHECK_EQI(sl->song[0].tempo.nseg, 2);
    BT_CHECK_NEAR(sl->song[0].tempo.seg[1].bpm, 90.0, 1e-9);
    BT_CHECK_EQI(sl->song[0].tempo.seg[1].start_beat, 16);
    BT_CHECK_EQI(sl->song[0].tempo.sig_num, 3);
    bt_setlist_free(sl);
}

static void test_rejects(void) {
    reject("{\"version\":2,\"songs\":[]}", "wrong version");
    reject("{\"version\":1}", "no songs array");
    reject("{\"version\":1,\"songs\":{}}", "songs not an array");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":0},"
           "\"tracks\":[{\"type\":\"click\",\"bus\":\"a\"}]}]}", "bpm zero");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":900},"
           "\"tracks\":[{\"type\":\"click\",\"bus\":\"a\"}]}]}", "bpm absurd");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},\"tracks\":[]}]}",
           "no tracks");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},"
           "\"tracks\":[{\"type\":\"synth\",\"bus\":\"a\"}]}]}", "unknown type");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},"
           "\"tracks\":[{\"type\":\"audio\",\"bus\":\"a\"}]}]}", "audio with no file");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},\"on_end\":\"loop\","
           "\"tracks\":[{\"type\":\"click\",\"bus\":\"a\"}]}]}", "unknown on_end");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"map\":["
           "{\"beat\":4,\"bpm\":120}]},"
           "\"tracks\":[{\"type\":\"click\",\"bus\":\"a\"}]}]}",
           "tempo map not starting at beat 0");
}

/* A stem that carries one sound placed deep inside a song - the gag in the
 * middle eight, the sample that happens once, three minutes in - has an
 * offset measured in minutes, not in the handful of milliseconds a bounce
 * error costs. The bound used to be a minute either way, so a set list with
 * one of those in it was refused outright at load. */
static void test_a_stem_placed_minutes_into_a_song(void) {
    char buf[512];
    const int32_t real[] = { 156000, 160000, 185000, -185000,
                             BT_MAX_OFFSET_MS, -BT_MAX_OFFSET_MS };
    for (size_t i = 0; i < sizeof(real) / sizeof(real[0]); i++) {
        snprintf(buf, sizeof(buf),
                 "{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},"
                 "\"tracks\":[{\"type\":\"audio\",\"bus\":\"foh\","
                 "\"file\":\"1985/stop.mp3\",\"offset_ms\":%d}]}]}",
                 (int)real[i]);
        bt_setlist *sl = NULL;
        BT_CHECK_EQI(load(buf, &sl), BT_OK);
        if (sl) {
            BT_CHECK_EQI(sl->song[0].track[0].offset_ms, real[i]);
            bt_setlist_free(sl);
        }
    }

    /* Past the bound is still refused: it is a guard against a number that
     * is wrong - a seconds/milliseconds mix-up, a stray digit - and not an
     * opinion about what a song may contain.
     *
     * The 1e12 pair is also why the range is checked before the narrowing
     * rather than after it: converting a double that large to an int32_t is
     * undefined behaviour. Checking afterwards happens to reject them on the
     * machines anyone here runs, because the conversion saturates - so what
     * catches that version is not an assertion here but UBSan, which the
     * sanitizer build now treats as fatal. */
    const double absurd[] = { (double)BT_MAX_OFFSET_MS + 1.0,
                              -((double)BT_MAX_OFFSET_MS + 1.0),
                              1e12, -1e12 };
    for (size_t i = 0; i < sizeof(absurd) / sizeof(absurd[0]); i++) {
        snprintf(buf, sizeof(buf),
                 "{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},"
                 "\"tracks\":[{\"type\":\"audio\",\"bus\":\"foh\","
                 "\"file\":\"a.wav\",\"offset_ms\":%.0f}]}]}", absurd[i]);
        reject(buf, "offset past the bound");
    }
}

static void test_path_containment(void) {
    /* A set list folder is meant to be a self-contained unit you copy to the
     * backup laptop - and one day, a file someone else hands you. */
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},"
           "\"tracks\":[{\"type\":\"audio\",\"bus\":\"a\",\"file\":\"/etc/passwd\"}]}]}",
           "absolute unix path");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},"
           "\"tracks\":[{\"type\":\"audio\",\"bus\":\"a\",\"file\":\"C:\\\\x.wav\"}]}]}",
           "absolute windows path");
    reject("{\"version\":1,\"songs\":[{\"tempo\":{\"bpm\":100},"
           "\"tracks\":[{\"type\":\"audio\",\"bus\":\"a\","
           "\"file\":\"../../secrets.wav\"}]}]}", "parent traversal");
}

static void test_device_cfg(void) {
    bt_device_cfg cfg;
    bt_device_cfg_defaults(&cfg);
    /* The stereo fallback most bar bands already own. */
    BT_CHECK_EQI(cfg.nbuses, 2);
    BT_CHECK(bt_device_find_bus(&cfg, "foh")   != NULL);
    BT_CHECK(bt_device_find_bus(&cfg, "inear") != NULL);
    BT_CHECK(bt_device_find_bus(&cfg, "nope")  == NULL);

    /* api is optional and defaults to empty, meaning "pick the best". */
    BT_CHECK_EQI(cfg.api[0], 0);

    const char *dev =
    "{\"device\":\"Focusrite\",\"api\":\"ASIO\",\"sample_rate\":48000,\"buffer_frames\":512,"
    "\"buses\":[{\"name\":\"foh\",\"channels\":[0,1]},"
    "{\"name\":\"inear\",\"channels\":[2,3]}]}";
    int line = 0;
    BT_CHECK_EQI(bt_device_cfg_load_mem(dev, strlen(dev), &cfg, &line), BT_OK);
    BT_CHECK_EQI(cfg.nbuses, 2);
    BT_CHECK_EQI(cfg.buffer_frames, 512);
    BT_CHECK(strcmp(cfg.api, "ASIO") == 0);
    BT_CHECK(strcmp(cfg.device, "Focusrite") == 0);
    const bt_bus *b = bt_device_find_bus(&cfg, "inear");
    BT_CHECK(b != NULL);
    if (b) { BT_CHECK_EQI(b->nch, 2); BT_CHECK_EQI(b->ch[0], 2); BT_CHECK_EQI(b->ch[1], 3); }

    const char *bad = "{\"sample_rate\":1}";
    BT_CHECK(bt_device_cfg_load_mem(bad, strlen(bad), &cfg, &line) != BT_OK);
    const char *badch =
    "{\"buses\":[{\"name\":\"x\",\"channels\":[999]}]}";
    BT_CHECK(bt_device_cfg_load_mem(badch, strlen(badch), &cfg, &line) != BT_OK);

    /* The lighting port is machine-local, like the audio interface, and is
     * absent from a device.json that has none. */
    {
        bt_device_cfg d;
        bt_device_cfg_defaults(&d);
        BT_CHECK(d.midi_out[0] == '\0');
    }
}

static void test_error_strings(void) {
    /* Every code must have a message, and they must be distinguishable - an
     * error the UI renders as "unknown error" is one nobody can act on. */
    const bt_err all[] = {
        BT_OK, BT_ERR_ALLOC, BT_ERR_IO, BT_ERR_PARSE, BT_ERR_SCHEMA,
        BT_ERR_FORMAT, BT_ERR_RATE, BT_ERR_RANGE, BT_ERR_NOT_FOUND, BT_ERR_STATE,
        BT_ERR_EXISTS
    };
    const size_t n = sizeof(all) / sizeof(all[0]);
    for (size_t i = 0; i < n; i++) {
        const char *m = bt_strerror(all[i]);
        BT_CHECK(m != NULL && strlen(m) > 0);
        for (size_t k = i + 1; k < n; k++)
            BT_CHECK(strcmp(m, bt_strerror(all[k])) != 0);
    }
    BT_CHECK(strcmp(bt_strerror((bt_err)9999), "unknown error") == 0);
}


/* A song with no stems - a click to play along to and nothing else - used to
 * have no length at all, so it counted in and stopped on the same frame.
 * This is Holiday in a set where the band plays and only the drummer needs
 * the click. */
static void test_click_only_song_has_a_length(void) {
    bt_song s;
    memset(&s, 0, sizeof(s));
    snprintf(s.title, sizeof(s.title), "Holiday");
    s.tempo.seg[0].bpm = 148.0;
    s.tempo.nseg    = 1;
    s.tempo.sig_num = 4;
    s.tempo.sig_den = 4;
    s.track[0].type = BT_TRACK_CLICK;
    s.ntracks = 1;

    BT_CHECK_EQI(bt_song_length(&s, 48000), 0);      /* the old behaviour */

    /* 64 bars of 4/4 at 148 bpm is 256 beats, a bit over 103 seconds. */
    s.length_bars = 64;
    bt_frame n = bt_song_length(&s, 48000);
    BT_CHECK(n > 0);
    BT_CHECK_NEAR((double)n / 48000.0, 256.0 * 60.0 / 148.0, 0.01);
}

/* A declared length longer than the stems extends the song: the click keeps
 * going for an outro the backing track does not cover. Shorter than the
 * stems, the stems win - truncating audio would be a surprise. */
static void test_declared_length_against_stems(void) {
    bt_song s;
    memset(&s, 0, sizeof(s));
    s.tempo.seg[0].bpm = 120.0;
    s.tempo.nseg    = 1;
    s.tempo.sig_num = 4;
    s.tempo.sig_den = 4;

    static float l[48000 * 10];
    static float *pcm[1] = { l };
    s.track[0].type     = BT_TRACK_AUDIO;
    s.track[0].pcm      = pcm;
    s.track[0].channels = 1;
    s.track[0].frames   = 48000 * 10;          /* ten seconds of stem */
    s.ntracks = 1;

    BT_CHECK_EQI(bt_song_length(&s, 48000), 48000 * 10);

    /* Shorter than the stems now ends the song there: "we play it to bar 114
     * and segue" is an arrangement, not a mistake. This used to let the stems
     * win, which meant the only way to shorten a song was to edit its audio. */
    s.length_bars = 2;                          /* 4 seconds: shorter */
    BT_CHECK_EQI(bt_song_length(&s, 48000), 48000 * 4);

    s.length_bars = 10;                         /* 20 seconds: longer */
    BT_CHECK_EQI(bt_song_length(&s, 48000), 48000 * 20);
}

/* Cutting a stem off mid-note is a click, so a song that ends early fades.
 * One that ends where its stems end does not - there is nothing to fade, and
 * adding one would quietly alter audio that had already finished. */
static void test_fade_only_when_the_song_is_cut_short(void) {
    bt_song s;
    memset(&s, 0, sizeof(s));
    s.tempo.seg[0].bpm = 120.0;
    s.tempo.nseg    = 1;
    s.tempo.sig_num = 4;
    s.tempo.sig_den = 4;

    static float l[48000 * 10];
    static float *pcm[1] = { l };
    s.track[0].type     = BT_TRACK_AUDIO;
    s.track[0].pcm      = pcm;
    s.track[0].channels = 1;
    s.track[0].frames   = 48000 * 10;           /* ten seconds of stem */
    s.ntracks = 1;

    /* No declared length: nothing is cut, so nothing fades. */
    BT_CHECK_EQI(bt_song_fade_frames(&s, 48000), 0);

    /* Declared longer than the stems: still nothing cut. */
    s.length_bars = 10;                          /* 20 seconds */
    BT_CHECK_EQI(bt_song_fade_frames(&s, 48000), 0);

    /* Declared shorter: the stem is still sounding there, so it fades. Two
     * bars is too short to move the fade earlier, so it ends at the ending. */
    s.length_bars = 2;                           /* 4 seconds */
    BT_CHECK_EQI(bt_song_fade_frames(&s, 48000), 48000);
    BT_CHECK_EQI(bt_song_fade_end(&s, 48000), 48000 * 4);

    /* And the fade never swallows the bar you chose to end on. */
    s.length_bars = 1;                           /* 2 seconds */
    BT_CHECK_EQI(bt_song_fade_frames(&s, 48000), 48000 * 2 / 4);
    BT_CHECK_EQI(bt_song_fade_end(&s, 48000), 48000 * 2);
}

/* Ending a song early is for playing the end of it yourself, so the stems are
 * gone a couple of bars before the bar you end on rather than fading onto it.
 * A stem tailing off under the outro riff is the thing being asked for here. */
static void test_the_fade_finishes_before_the_ending_bar(void) {
    bt_song s;
    memset(&s, 0, sizeof(s));
    s.tempo.seg[0].bpm = 120.0;                 /* 4/4 at 120: a bar is 2s */
    s.tempo.nseg    = 1;
    s.tempo.sig_num = 4;
    s.tempo.sig_den = 4;

    static float l[48000 * 30];
    static float *pcm[1] = { l };
    s.track[0].type     = BT_TRACK_AUDIO;
    s.track[0].pcm      = pcm;
    s.track[0].channels = 1;
    s.track[0].frames   = 48000 * 30;           /* thirty seconds of stem */
    s.ntracks = 1;

    s.length_bars = 12;                         /* ends at 24s, cutting it */
    const bt_frame end  = bt_song_length(&s, 48000);
    const bt_frame done = bt_song_fade_end(&s, 48000);

    /* Two whole bars of band-only between the fade and the ending. */
    BT_CHECK_EQI(end, 48000 * 24);
    BT_CHECK_EQI(done, 48000 * 20);
    BT_CHECK_EQI(end - done, 48000 * 2 * BT_FADE_LEAD_BARS);

    /* Still a second of ramp, and it still lies inside the song. */
    const bt_frame fade = bt_song_fade_frames(&s, 48000);
    BT_CHECK_EQI(fade, 48000);
    BT_CHECK(done - fade > 0);

    /* The tempo map decides where a bar is, not 60/bpm from the first beat.
     * A song that speeds up has shorter bars at the end, and a lead measured
     * at the opening tempo would reach silence in the wrong bar. */
    s.tempo.nseg            = 2;
    s.tempo.seg[1].start_beat = 40;             /* bar 11 of 12 */
    s.tempo.seg[1].bpm        = 180.0;
    BT_CHECK_EQI(bt_song_fade_end(&s, 48000), 48000 * 20);
    BT_CHECK_EQI(bt_song_length(&s, 48000) - bt_song_fade_end(&s, 48000),
                 48000 * 4 * 60 / 180 * BT_FADE_LEAD_BARS);
}

/* Reordering tracks must carry everything about a track with it - including
 * the loader's pcm pointer, which is the one that would be silently wrong:
 * a mismatched pointer plays the wrong audio, or frees something twice. */
static void test_move_track_carries_everything(void) {
    bt_song s;
    memset(&s, 0, sizeof(s));
    static float a[4], b[4], c[4];
    static float *pa[1] = { a }, *pb[1] = { b }, *pc[1] = { c };

    snprintf(s.track[0].name, BT_MAX_NAME, "Click");
    s.track[0].type = BT_TRACK_CLICK;
    snprintf(s.track[1].name, BT_MAX_NAME, "Synth");
    s.track[1].type = BT_TRACK_AUDIO; s.track[1].pcm = pa; s.track[1].offset_ms = -300;
    snprintf(s.track[2].name, BT_MAX_NAME, "Bass");
    s.track[2].type = BT_TRACK_AUDIO; s.track[2].pcm = pb; s.track[2].gain_db = -6.0;
    snprintf(s.track[3].name, BT_MAX_NAME, "Pad");
    s.track[3].type = BT_TRACK_AUDIO; s.track[3].pcm = pc; s.track[3].muted = true;
    s.ntracks = 4;

    /* Pad to the top. The rest keep their order, rotated down. */
    BT_CHECK_EQI(bt_song_move_track(&s, 3, 0), BT_OK);
    BT_CHECK(strcmp(s.track[0].name, "Pad")   == 0);
    BT_CHECK(strcmp(s.track[1].name, "Click") == 0);
    BT_CHECK(strcmp(s.track[2].name, "Synth") == 0);
    BT_CHECK(strcmp(s.track[3].name, "Bass")  == 0);

    /* Each track still owns its own audio and its own settings. */
    BT_CHECK(s.track[0].pcm == pc && s.track[0].muted);
    BT_CHECK(s.track[2].pcm == pa);
    BT_CHECK_EQI(s.track[2].offset_ms, -300);
    BT_CHECK(s.track[3].pcm == pb);
    BT_CHECK_NEAR(s.track[3].gain_db, -6.0, 1e-9);

    /* And back down again returns the original order. */
    BT_CHECK_EQI(bt_song_move_track(&s, 0, 3), BT_OK);
    BT_CHECK(strcmp(s.track[0].name, "Click") == 0);
    BT_CHECK(strcmp(s.track[3].name, "Pad")   == 0);
    BT_CHECK(s.track[1].pcm == pa && s.track[2].pcm == pb && s.track[3].pcm == pc);
}

static void test_move_track_rejects_nonsense(void) {
    bt_song s;
    memset(&s, 0, sizeof(s));
    s.ntracks = 2;
    BT_CHECK_EQI(bt_song_move_track(NULL, 0, 1), BT_ERR_RANGE);
    BT_CHECK_EQI(bt_song_move_track(&s, -1, 0),  BT_ERR_RANGE);
    BT_CHECK_EQI(bt_song_move_track(&s, 0, 2),   BT_ERR_RANGE);
    BT_CHECK_EQI(bt_song_move_track(&s, 2, 0),   BT_ERR_RANGE);
    BT_CHECK_EQI(bt_song_move_track(&s, 1, 1),   BT_OK);   /* a no-op is fine */
}


/* The editor shows a tempo through this, so it has to be the truth as typed.
 * 96.515 shown as 96.52 is a different song - about a third of a beat out by
 * beat 1000 - and the file would disagree with the screen. */
static void test_format_number_is_the_truth(void) {
    char b[64];

    bt_format_number(96.515, b, sizeof(b));
    BT_CHECK(strcmp(b, "96.515") == 0);

    bt_format_number(138.78, b, sizeof(b));
    BT_CHECK(strcmp(b, "138.78") == 0);

    /* Whole numbers stay whole rather than growing decimals. */
    bt_format_number(120.0, b, sizeof(b));
    BT_CHECK(strcmp(b, "120") == 0);

    /* And it is shortest-that-round-trips, not longest: no float noise. */
    bt_format_number(0.1, b, sizeof(b));
    BT_CHECK(strcmp(b, "0.1") == 0);

    /* Never scientific notation for anything this model holds. A set list is
     * meant to be readable and editable by hand, and "1.2e+02" is neither -
     * which is what %g produced for a tempo of 120 before this preferred a
     * fixed form. */
    const double plain[] = { 120.0, 93.0, 156.0, 180.0, 1000.0, -6.0, 0.0 };
    for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
        bt_format_number(plain[i], b, sizeof(b));
        BT_CHECK(strchr(b, 'e') == NULL && strchr(b, 'E') == NULL);
    }

    /* Whatever comes out must parse back to the identical double. */
    const double vals[] = { 96.515, 138.78, 120.0, 0.1, 156.37, -12.5, 93.0 };
    for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
        bt_format_number(vals[i], b, sizeof(b));
        BT_CHECK(strtod(b, NULL) == vals[i]);
    }
}


/* A cue is a bar, a channel and a note - what somebody reads off their
 * lighting desk and types in - plus a note to self about what it is.
 * BackingTrackLive never needs to know what the note means. */
static void test_cues_round_trip(void) {
    bt_setlist *sl = NULL;
    BT_CHECK(load(
        "{\"version\":1,\"name\":\"s\",\"songs\":[{\"title\":\"a\","
        "\"tempo\":{\"bpm\":120,\"sig\":[4,4]},"
        "\"tracks\":[{\"type\":\"click\",\"bus\":\"inear\"}],"
        "\"light_cues\":["
        "{\"bar\":1,\"ch\":1,\"note\":0,\"label\":\"warm orange verse\"},"
        "{\"bar\":33,\"ch\":16,\"note\":77,\"type\":\"hit\",\"label\":\"fog\"},"
        "{\"bar\":65,\"ch\":16,\"note\":37,\"type\":\"end\"}]}]}", &sl) == BT_OK);
    BT_CHECK(sl != NULL);

    const bt_song *sg = &sl->song[0];
    BT_CHECK_EQI(sg->nlight_cues, 3);
    BT_CHECK_EQI(sg->light_cue[0].bar, 1);
    BT_CHECK_EQI(sg->light_cue[0].ch, 1);
    BT_CHECK_EQI(sg->light_cue[0].note, 0);
    BT_CHECK(sg->light_cue[0].kind == BT_LIGHT_LOOK);
    BT_CHECK(!strcmp(sg->light_cue[0].label, "warm orange verse"));
    BT_CHECK(sg->light_cue[1].kind == BT_LIGHT_HIT);
    BT_CHECK_EQI(sg->light_cue[1].note, 77);
    BT_CHECK(sg->light_cue[2].kind == BT_LIGHT_END);
    bt_setlist_free(sl);

    /* A cue with no channel is on 1, which is what somebody typing a single
     * cue in by hand will mean. */
    sl = NULL;
    BT_CHECK(load("{\"version\":1,\"name\":\"s\",\"songs\":[{\"title\":\"a\","
                  "\"tempo\":{\"bpm\":120,\"sig\":[4,4]},"
                  "\"tracks\":[{\"type\":\"click\",\"bus\":\"inear\"}],"
                  "\"light_cues\":[{\"bar\":5,\"note\":9}]}]}", &sl) == BT_OK);
    BT_CHECK(sl != NULL);
    BT_CHECK_EQI(sl->song[0].light_cue[0].ch, 1);
    bt_setlist_free(sl);
}

/* Nonsense is refused rather than sent to a lighting desk. */
/* Nonsense is refused rather than sent to a lighting desk. */
static void test_rejects_impossible_cues(void) {
    reject("{\"version\":1,\"name\":\"s\",\"songs\":[{\"title\":\"a\","
           "\"tempo\":{\"bpm\":120,\"sig\":[4,4]},"
           "\"tracks\":[{\"type\":\"click\",\"bus\":\"inear\"}],"
           "\"light_cues\":[{\"bar\":1,\"ch\":0,\"note\":5}]}]}",
           "a cue on channel 0");
    reject("{\"version\":1,\"name\":\"s\",\"songs\":[{\"title\":\"a\","
           "\"tempo\":{\"bpm\":120,\"sig\":[4,4]},"
           "\"tracks\":[{\"type\":\"click\",\"bus\":\"inear\"}],"
           "\"light_cues\":[{\"bar\":1,\"ch\":17,\"note\":5}]}]}",
           "a cue on channel 17");
    reject("{\"version\":1,\"name\":\"s\",\"songs\":[{\"title\":\"a\","
           "\"tempo\":{\"bpm\":120,\"sig\":[4,4]},"
           "\"tracks\":[{\"type\":\"click\",\"bus\":\"inear\"}],"
           "\"light_cues\":[{\"bar\":1,\"ch\":1,\"note\":200}]}]}",
           "a cue on a note that does not exist");
    reject("{\"version\":1,\"name\":\"s\",\"songs\":[{\"title\":\"a\","
           "\"tempo\":{\"bpm\":120,\"sig\":[4,4]},"
           "\"tracks\":[{\"type\":\"click\",\"bus\":\"inear\"}],"
           "\"light_cues\":[{\"bar\":0,\"ch\":1,\"note\":5}]}]}",
           "a cue on bar 0, which does not exist");
}

int main(void) {
    BT_RUN(test_format_number_is_the_truth);
    BT_RUN(test_fade_only_when_the_song_is_cut_short);
    BT_RUN(test_the_fade_finishes_before_the_ending_bar);
    BT_RUN(test_move_track_carries_everything);
    BT_RUN(test_move_track_rejects_nonsense);
    BT_RUN(test_click_only_song_has_a_length);
    BT_RUN(test_declared_length_against_stems);
    BT_RUN(test_good);
    BT_RUN(test_defaults);
    BT_RUN(test_tempo_map_binding);
    BT_RUN(test_rejects);
    BT_RUN(test_a_stem_placed_minutes_into_a_song);
    BT_RUN(test_path_containment);
    BT_RUN(test_device_cfg);
    BT_RUN(test_cues_round_trip);
    BT_RUN(test_rejects_impossible_cues);
    BT_RUN(test_error_strings);
    BT_REPORT();
}
