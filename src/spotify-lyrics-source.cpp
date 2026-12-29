/*
Spotify Lyrics OBS Source Plugin
- Reads current track from Windows System Media Transport Controls (SMTC)
- Falls back to the Spotify desktop window title if SMTC is unavailable
- Fetches lyrics from lrclib.net
- Renders lyrics as a video source in OBS

Copyright (C) 2026
GPLv2 or later
*/
#include <obs-module.h>
#include <util/threading.h>
#include <process.h>
#include <util/platform.h>
#include <util/dstr.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <gdiplus.h>
#include <gdipluspath.h>
#include <math.h>
using namespace Gdiplus;

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>

#include <stdint.h>
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <cwctype>
#include <string>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "windowsapp.lib")

#ifndef min
#define min(a,b) ((a)<(b)?(a):(b))
#endif
#ifndef max
#define max(a,b) ((a)>(b)?(a):(b))
#endif

struct lyric_line {
    int64_t ms;
    char *text;
};

struct spotify_lyrics_source {
    obs_source_t *source;

    /* settings */
    uint32_t width;
    uint32_t height;
    char font_face[128];
    uint32_t font_size;
    uint32_t active_font_size;
    uint32_t color;        /* 0xBBGGRR */
    uint32_t active_color;
    uint32_t background_color;
    int32_t background_transparency; /* percent, 0 = solid */
    int32_t line_spacing;  /* px */
    uint32_t rows;
    uint32_t active_row;   /* 0-based index within visible rows */
    char no_lyrics_text[128];
    char debug_file[512];
    uint32_t poll_ms;
    int32_t offset_ms;
    bool show_next;
    bool enabled;
    bool hide_when_no_track;
    bool estimate_plain_sync;

    /* runtime */
    HANDLE thread;
    volatile LONG thread_running;
    CRITICAL_SECTION mutex;
    uint64_t hide_transition_ms; /* ignore hide until this time */
    uint64_t no_track_since_ms;  /* when Spotify playback was first lost */

    char artist[256];
    char title[256];
    bool have_track;
    bool instrumental;
    uint64_t track_start_ms; /* os time */
    uint64_t paused_at_ms;   /* os time when playback was paused */
    bool paused;
    int64_t track_duration_ms; /* -1 when unknown */
    int64_t api_duration_ms;   /* fallback duration from LRCLIB */
    uint64_t no_lyrics_since_ms; /* when "No Lyrics Found" was confirmed */

    struct lyric_line *lines;
    size_t line_count;
    char *plain;
    bool lyrics_loaded;
    bool fetch_failed;

    /* layout validation */
    uint32_t last_good_width;
    uint32_t last_good_height;
    uint32_t last_good_font_size;
    uint32_t last_good_active_font_size;
    int32_t last_good_line_spacing;
    uint32_t last_good_rows;
    uint32_t last_good_active_row;
    bool layout_overflow;
    uint32_t required_height;

    /* render */
    gs_texture_t *texture;
    uint32_t tex_width;
    uint32_t tex_height;
    uint8_t *bitmap;
    char last_rendered[4096];
    int last_active_row;
    uint32_t last_render_w;
    uint32_t last_render_h;
};

static const char *spotify_lyrics_get_name(void *unused)
{
    UNUSED_PARAMETER(unused);
    return "Spotify Lyrics";
}

static uint64_t now_ms(void)
{
    return os_gettime_ns() / 1000000ULL;
}

static void default_debug_file(char *out, size_t out_sz)
{
    if (out_sz == 0)
        return;

    snprintf(out, out_sz, "E:\\Spotify OBS Plugin\\lyrics_debug.txt");
}

static bool is_old_default_debug_file(const char *path)
{
    char old[512];

    if (!path || !path[0])
        return true;
    if (_stricmp(path, "lyrics_debug.txt") == 0)
        return true;

    DWORD n = GetEnvironmentVariableA("APPDATA", old, (DWORD)sizeof(old));
    if (n == 0 || n >= sizeof(old))
        return false;

    const char *suffix = "\\obs-spotify-lyrics\\lyrics_debug.txt";
    size_t len = strlen(old);
    if (len + strlen(suffix) + 1 > sizeof(old))
        return false;
    snprintf(old + len, sizeof(old) - len, "%s", suffix);
    return _stricmp(path, old) == 0;
}

/* -------------------- string helpers -------------------- */
static void trim(char *s)
{
    char *start = s;
    char *end;
    while (*start && isspace((unsigned char)*start)) start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) { end[-1] = '\0'; end--; }
}

static char *str_dup(const char *s)
{
    size_t n;
    char *r;
    if (!s) return NULL;
    n = strlen(s);
    r = (char *)bmalloc(n + 1);
    memcpy(r, s, n + 1);
    return r;
}

static void to_lower_inplace(char *s)
{
    for (; *s; s++) *s = (char)tolower((unsigned char)*s);
}

struct spotify_track {
    char artist[256];
    char title[256];
    int64_t position_ms; /* -1 when the source does not provide a position */
    int64_t duration_ms; /* -1 when the source does not provide a duration */
    bool playing;       /* false when SMTC reports a paused session */
    bool from_smtc;
};

/* -------------------- Windows System Media Transport Controls -------------------- */
static bool hstring_to_utf8(winrt::hstring const &value, char *out, size_t out_sz)
{
    if (out_sz == 0)
        return false;

    out[0] = '\0';
    if (value.empty())
        return false;

    std::string utf8 = winrt::to_string(value);
    if (utf8.empty())
        return false;

    strncpy(out, utf8.c_str(), out_sz - 1);
    out[out_sz - 1] = '\0';
    trim(out);
    return out[0] != '\0';
}

static bool is_spotify_app_id(std::wstring value)
{
    for (wchar_t &c : value)
        c = (wchar_t)towlower(c);
    return value.find(L"spotify") != std::wstring::npos;
}

static void split_artist_title_if_needed(char *artist, size_t artist_sz,
                                         char *title, size_t title_sz)
{
    if (artist[0] || !title[0])
        return;

    char *sep = strstr(title, " - ");
    if (!sep)
        return;

    *sep = '\0';
    char *a = title;
    char *t = sep + 3;
    trim(a);
    trim(t);
    if (a[0] && t[0]) {
        strncpy(artist, a, artist_sz - 1);
        artist[artist_sz - 1] = '\0';
        strncpy(title, t, title_sz - 1);
        title[title_sz - 1] = '\0';
    } else {
        /* Restore the original title if splitting produced an empty value. */
        snprintf(title, title_sz, "%s - %s", a, t);
    }
}

static bool get_spotify_track_smtc(struct spotify_track *out)
{
    using namespace winrt::Windows::Media::Control;

    try {
        auto manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
        auto sessions = manager.GetSessions();

        spotify_track best = {};
        best.position_ms = -1;
        best.duration_ms = -1;
        best.playing = false;
        int best_rank = -1;

        for (auto const &session : sessions) {
            auto playback = session.GetPlaybackInfo();
            auto status = playback.PlaybackStatus();
            if (status != GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing &&
                status != GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused)
                continue;

            std::wstring app_id;
            try {
                app_id = std::wstring(session.SourceAppUserModelId().c_str());
            } catch (...) {
            }

            bool spotify = is_spotify_app_id(app_id);
            auto props = session.TryGetMediaPropertiesAsync().get();

            char artist[256] = {0};
            char title[256] = {0};
            hstring_to_utf8(props.Artist(), artist, sizeof(artist));
            hstring_to_utf8(props.Title(), title, sizeof(title));
            split_artist_title_if_needed(artist, sizeof(artist), title, sizeof(title));

            if (!artist[0] && !title[0])
                continue;

            int rank = 0;
            if (spotify && status == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing)
                rank = 3;
            else if (spotify)
                rank = 2;
            else if (status == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing)
                rank = 1;

            if (rank <= best_rank)
                continue;

            best_rank = rank;
            strncpy(best.artist, artist, sizeof(best.artist) - 1);
            best.artist[sizeof(best.artist) - 1] = '\0';
            strncpy(best.title, title, sizeof(best.title) - 1);
            best.title[sizeof(best.title) - 1] = '\0';
            best.position_ms = -1;
            best.duration_ms = -1;
            best.playing = (status == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing);

            try {
                auto timeline = session.GetTimelineProperties();
                best.position_ms = (int64_t)(timeline.Position().count() / 10000);
                best.duration_ms = (int64_t)(timeline.MaxSeekTime().count() / 10000);
                if (best.duration_ms < best.position_ms)
                    best.duration_ms = -1;
            } catch (...) {
            }
        }

        if (best_rank < 0)
            return false;

        best.from_smtc = true;
        *out = best;
        return true;
    } catch (...) {
        return false;
    }
}

/* -------------------- Spotify window title fallback (Windows) -------------------- */
struct enum_data {
    DWORD *pids;
    size_t pid_count;
    char artist[256];
    char title[256];
    bool found;
};

static bool pid_matches(struct enum_data *d, DWORD pid)
{
    for (size_t i = 0; i < d->pid_count; i++) {
        if (d->pids[i] == pid) return true;
    }
    return false;
}

static BOOL CALLBACK enum_windows_cb(HWND hwnd, LPARAM lp)
{
    struct enum_data *d = (struct enum_data *)lp;
    DWORD pid = 0;
    wchar_t wtitle[512];
    char title[512];
    int len;
    char *sep;
    char *a;
    char *t;

    if (!IsWindowVisible(hwnd)) return TRUE;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid_matches(d, pid)) return TRUE;
    len = GetWindowTextW(hwnd, wtitle, 512);
    if (len <= 0) return TRUE;
    WideCharToMultiByte(CP_UTF8, 0, wtitle, -1, title, sizeof(title), NULL, NULL);
    trim(title);
    if (title[0] == '\0') return TRUE;
    if (_stricmp(title, "Spotify") == 0 || _stricmp(title, "Spotify Premium") == 0 || _stricmp(title, "Spotify Free") == 0)
        return TRUE;
    /* title format: "Artist - Title" */
    sep = strstr(title, " - ");
    if (!sep) return TRUE;
    *sep = '\0';
    a = title;
    t = sep + 3;
    trim(a); trim(t);
    if (!a[0] || !t[0]) return TRUE;
    strncpy(d->artist, a, sizeof(d->artist) - 1);
    strncpy(d->title, t, sizeof(d->title) - 1);
    d->artist[sizeof(d->artist)-1] = '\0';
    d->title[sizeof(d->title)-1] = '\0';
    d->found = true;
    return FALSE; /* stop */
}

static bool get_spotify_track_window(struct spotify_track *out)
{
    DWORD pids[256];
    size_t pid_count = 0;
    HANDLE snap;
    PROCESSENTRY32W pe;
    struct enum_data d;

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;

    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"Spotify.exe") == 0) {
                if (pid_count < 256)
                    pids[pid_count++] = pe.th32ProcessID;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (pid_count == 0)
        return false;

    memset(&d, 0, sizeof(d));
    d.pids = pids;
    d.pid_count = pid_count;
    EnumWindows(enum_windows_cb, (LPARAM)&d);
    if (!d.found)
        return false;

    strncpy(out->artist, d.artist, sizeof(out->artist) - 1);
    out->artist[sizeof(out->artist) - 1] = '\0';
    strncpy(out->title, d.title, sizeof(out->title) - 1);
    out->title[sizeof(out->title) - 1] = '\0';
    out->position_ms = -1;
    out->duration_ms = -1;
    out->playing = true;
    out->from_smtc = false;
    return true;
}

static bool get_spotify_track(struct spotify_track *out)
{
    memset(out, 0, sizeof(*out));
    out->position_ms = -1;
    out->duration_ms = -1;

    if (get_spotify_track_smtc(out))
        return true;

    return get_spotify_track_window(out);
}
/* -------------------- HTTP/lyrics (WinHTTP + minimal parsing) -------------------- */
static wchar_t *to_wide_utf8(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w;
    if (n <= 0) return NULL;
    w = (wchar_t *)bmalloc(sizeof(wchar_t) * (size_t)n);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static char *url_encode(const char *s)
{
    /* simple percent-encode for query values */
    static const char hex[] = "0123456789ABCDEF";
    size_t len = strlen(s);
    char *out = (char *)bmalloc(len * 3 + 1);
    char *p = out;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            *p++ = (char)c;
        } else if (c == ' ') {
            *p++ = '+';
        } else {
            *p++ = '%'; *p++ = hex[(c >> 4) & 0xF]; *p++ = hex[c & 0xF];
        }
    }
    *p = '\0';
    return out;
}

static char *http_get(const wchar_t *host, const wchar_t *path, DWORD *out_status)
{
    HINTERNET hSession = NULL, hConnect = NULL, hRequest = NULL;
    BOOL bResults = FALSE;
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    char *buffer = NULL;
    size_t cap = 0, len = 0;

    if (out_status) *out_status = 0;
    hSession = WinHttpOpen(L"obs-spotify-lyrics/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) goto done;
    hConnect = WinHttpConnect(hSession, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) goto done;
    hRequest = WinHttpOpenRequest(hConnect, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hRequest) goto done;
    bResults = WinHttpSendRequest(hRequest, L"Accept: application/json\r\nUser-Agent: obs-spotify-lyrics/1.0\r\n",
                                  (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (bResults) bResults = WinHttpReceiveResponse(hRequest, NULL);
    if (bResults) {
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (out_status) *out_status = status;
    }
    if (bResults) {
        for (;;) {
            DWORD avail = 0, read = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail)) break;
            if (avail == 0) break;
            if (len + avail + 1 > cap) {
                size_t newcap = cap ? cap * 2 : 4096;
                while (newcap < len + avail + 1) newcap *= 2;
                buffer = (char *)brealloc(buffer, newcap);
                cap = newcap;
            }
            if (!WinHttpReadData(hRequest, buffer + len, avail, &read)) break;
            len += read;
        }
    }
    if (buffer) buffer[len] = '\0';

done:
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    if (hSession) WinHttpCloseHandle(hSession);
    return buffer;
}

/* very small JSON string extractor: finds "key":"value" (naive but ok for lrclib) */
static char *json_get_string(const char *json, const char *key)
{
    char needle[256];
    const char *p;
    const char *start;
    struct dstr out;

    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(json, needle);
    if (!p) return NULL;
    p += strlen(needle);
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != ':') return NULL;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == 'n') return NULL; /* null */
    if (*p != '"') return NULL;
    p++;
    start = p;
    dstr_init(&out);
    while (*p) {
        if (*p == '\\') {
            p++;
            if (*p == 'n') dstr_cat_ch(&out, '\n');
            else if (*p == 'r') dstr_cat_ch(&out, '\r');
            else if (*p == 't') dstr_cat_ch(&out, '\t');
            else if (*p == '"') dstr_cat_ch(&out, '"');
            else if (*p == '\\') dstr_cat_ch(&out, '\\');
            else if (*p) dstr_cat_ch(&out, *p);
            if (*p) p++;
        } else if (*p == '"') {
            break;
        } else {
            /* copy utf-8 byte */
            dstr_cat_ch(&out, *p);
            p++;
        }
    }
    return out.array; /* caller frees with bfree */
}

static void ensure_parent_directory(const char *path)
{
    char dir[MAX_PATH];
    size_t len = strlen(path);

    if (len == 0 || len >= sizeof(dir))
        return;

    memcpy(dir, path, len + 1);
    char *slash = strrchr(dir, '\\');
    if (!slash)
        return;
    *slash = '\0';

    for (char *p = dir; *p; p++) {
        if (*p == '\\') {
            char saved = *p;
            *p = '\0';
            if (dir[0])
                CreateDirectoryA(dir, NULL);
            *p = saved;
        }
    }
    CreateDirectoryA(dir, NULL);
}

static void write_lyrics_debug(struct spotify_lyrics_source *s,
                               const char *artist, const char *title,
                               const char *stage, const char *url,
                               DWORD status, const char *raw,
                               const char *synced, const char *plain,
                               bool instrumental, bool ok)
{
    char path[512];

    EnterCriticalSection(&s->mutex);
    strncpy(path, s->debug_file, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    LeaveCriticalSection(&s->mutex);

    if (!path[0])
        return;

    ensure_parent_directory(path);

    bool clear_file = stage && strcmp(stage, "track-start") == 0;
    FILE *f = fopen(path, clear_file ? "w" : "a");
    if (!f)
        return;

    if (!clear_file)
        fprintf(f, "\n");
    fprintf(f, "===== %s | t=%llu =====\n", stage ? stage : "lyrics",
            (unsigned long long)now_ms());
    fprintf(f, "Track: %s - %s\n", artist ? artist : "", title ? title : "");
    if (url)
        fprintf(f, "URL: %s\n", url);
    fprintf(f, "Status: %lu\n", (unsigned long)status);
    fprintf(f, "Result: %s\n", ok ? "OK" : "FAILED");
    fprintf(f, "Instrumental: %s\n", instrumental ? "true" : "false");

    if (raw) {
        size_t raw_len = strlen(raw);
        if (raw_len > 65536)
            raw_len = 65536;
        fprintf(f, "Raw response (%zu bytes shown):\n", raw_len);
        fwrite(raw, 1, raw_len, f);
        fprintf(f, "\n");
    } else {
        fprintf(f, "Raw response: (none)\n");
    }

    fprintf(f, "Parsed syncedLyrics:\n%s\n\n", synced ? synced : "(null)");
    fprintf(f, "Parsed plainLyrics:\n%s\n\n", plain ? plain : "(null)");
    fclose(f);
}

static bool json_get_bool(const char *json, const char *key, bool def)
{
    char needle[256];
    const char *p;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(json, needle);
    if (!p) return def;
    p += strlen(needle);
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != ':') return def;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "true", 4) == 0) return true;
    if (strncmp(p, "false", 5) == 0) return false;
    return def;
}

static const char *json_object_end(const char *start, const char *end)
{
    int depth = 0;
    bool in_string = false;
    bool escaped = false;

    for (const char *p = start; p && p < end; p++) {
        char c = *p;

        if (in_string) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                in_string = false;
            continue;
        }

        if (c == '"')
            in_string = true;
        else if (c == '{')
            depth++;
        else if (c == '}') {
            depth--;
            if (depth == 0)
                return p + 1;
        }
    }
    return NULL;
}

static char *json_get_string_range(const char *json, const char *end, const char *key)
{
    char needle[256];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    size_t needle_len = strlen(needle);

    const char *p = json;
    while (p && p < end) {
        p = strstr(p, needle);
        if (!p || p >= end)
            return NULL;

        const char *q = p + needle_len;
        while (q < end && isspace((unsigned char)*q)) q++;
        if (q >= end || *q != ':') {
            p = q + 1;
            continue;
        }
        q++;
        while (q < end && isspace((unsigned char)*q)) q++;
        if (q >= end || *q != '"') {
            p = q + 1;
            continue;
        }
        q++;

        struct dstr out;
        dstr_init(&out);
        while (q < end) {
            if (*q == '\\') {
                q++;
                if (q >= end)
                    break;
                char c = *q;
                if (c == 'n') dstr_cat_ch(&out, '\n');
                else if (c == 'r') dstr_cat_ch(&out, '\r');
                else if (c == 't') dstr_cat_ch(&out, '\t');
                else dstr_cat_ch(&out, c);
                q++;
            } else if (*q == '"') {
                break;
            } else {
                dstr_cat_ch(&out, *q);
                q++;
            }
        }
        return out.array;
    }
    return NULL;
}

static bool json_get_bool_range(const char *json, const char *end, const char *key, bool def)
{
    char needle[256];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    size_t needle_len = strlen(needle);

    const char *p = strstr(json, needle);
    if (!p || p >= end)
        return def;

    const char *q = p + needle_len;
    while (q < end && isspace((unsigned char)*q)) q++;
    if (q >= end || *q != ':')
        return def;
    q++;
    while (q < end && isspace((unsigned char)*q)) q++;

    size_t remaining = (size_t)(end - q);
    if (remaining >= 4 && strncmp(q, "true", 4) == 0)
        return true;
    if (remaining >= 5 && strncmp(q, "false", 5) == 0)
        return false;
    return def;
}

static double json_get_number_range(const char *json, const char *end, const char *key, double def)
{
    char needle[256];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    size_t needle_len = strlen(needle);

    const char *p = strstr(json, needle);
    if (!p || p >= end)
        return def;

    const char *q = p + needle_len;
    while (q < end && isspace((unsigned char)*q)) q++;
    if (q >= end || *q != ':')
        return def;
    q++;
    while (q < end && isspace((unsigned char)*q)) q++;

    char *ep = NULL;
    double v = strtod(q, &ep);
    if (ep == q)
        return def;
    return v;
}

static double json_get_number(const char *json, const char *key, double def)
{
    return json ? json_get_number_range(json, json + strlen(json), key, def) : def;
}

/* Search results: prefer any synced result; use plain only if none has synced lyrics. */
static void parse_search_payload(const char *body, char **synced_out, char **plain_out,
                                 bool *instrumental_out, double *duration_out)
{
    const char *end = body + strlen(body);
    const char *p = body;
    char *fallback_plain = NULL;
    bool fallback_instrumental = false;
    double fallback_duration = -1.0;

    while (p && p < end) {
        p = strchr(p, '{');
        if (!p || p >= end)
            break;

        const char *obj_end = json_object_end(p, end);
        if (!obj_end)
            break;

        char *synced = json_get_string_range(p, obj_end, "syncedLyrics");
        char *plain = json_get_string_range(p, obj_end, "plainLyrics");
        bool instrumental = json_get_bool_range(p, obj_end, "instrumental", false);
        double duration = json_get_number_range(p, obj_end, "duration", -1.0);

        if (instrumental)
            fallback_instrumental = true;

        if (synced && synced[0]) {
            if (*synced_out)
                bfree(*synced_out);
            *synced_out = synced;
            if (plain)
                bfree(plain);
            if (fallback_plain) {
                bfree(fallback_plain);
                fallback_plain = NULL;
            }
            if (*plain_out) {
                bfree(*plain_out);
                *plain_out = NULL;
            }
            *instrumental_out = false;
            if (duration_out && duration > 0)
                *duration_out = duration;
            return;
        }

        if (plain && plain[0]) {
            if (!fallback_plain) {
                fallback_plain = plain;
                if (duration > 0)
                    fallback_duration = duration;
            } else {
                bfree(plain);
            }
        } else if (plain) {
            bfree(plain);
        }

        p = obj_end;
    }

    if (!*synced_out && fallback_plain) {
        *plain_out = fallback_plain;
        if (duration_out && fallback_duration > 0)
            *duration_out = fallback_duration;
    }
    if (!*synced_out && !*plain_out && fallback_instrumental)
        *instrumental_out = true;
}

static void free_lyrics(struct spotify_lyrics_source *s)
{
    if (s->lines) {
        for (size_t i = 0; i < s->line_count; i++) bfree(s->lines[i].text);
        bfree(s->lines);
        s->lines = NULL;
    }
    s->line_count = 0;
    if (s->plain) { bfree(s->plain); s->plain = NULL; }
    s->api_duration_ms = -1;
    s->no_lyrics_since_ms = 0;
    s->lyrics_loaded = false;
    s->instrumental = false;
    s->fetch_failed = false;
}

static int64_t parse_lrc_timestamp(const char *p, const char **out_end)
{
    /* mm:ss.xx or mm:ss.xxx */
    int mm=0, ss=0, frac=0, frac_len=0;
    const char *q = p;
    if (!isdigit((unsigned char)q[0]) || !isdigit((unsigned char)q[1]) || q[2] != ':' ) return -1;
    mm = (q[0]-'0')*10 + (q[1]-'0');
    q += 3;
    if (!isdigit((unsigned char)q[0]) || !isdigit((unsigned char)q[1])) return -1;
    ss = (q[0]-'0')*10 + (q[1]-'0');
    q += 2;
    if (*q == '.' || *q == ':') {
        q++;
        while (isdigit((unsigned char)*q) && frac_len < 3) { frac = frac*10 + (*q - '0'); frac_len++; q++; }
        while (isdigit((unsigned char)*q)) q++; /* skip extra */
        if (frac_len == 1) frac *= 100;
        else if (frac_len == 2) frac *= 10;
    }
    if (*q == ']') q++;
    if (out_end) *out_end = q;
    return (int64_t)mm*60000 + (int64_t)ss*1000 + frac;
}

static int compare_lyric_lines(const void *a, const void *b)
{
    const struct lyric_line *la = (const struct lyric_line *)a;
    const struct lyric_line *lb = (const struct lyric_line *)b;

    if (la->ms < lb->ms)
        return -1;
    if (la->ms > lb->ms)
        return 1;
    return 0;
}

static void parse_synced_lyrics(struct spotify_lyrics_source *s, const char *lrc)
{
    const char *p = lrc;
    size_t cap = 0;
    while (*p) {
        const char *line_end = p;
        while (*line_end && *line_end != '\n' && *line_end != '\r') line_end++;
        /* process line p..line_end */
        if (*p == '[' && isdigit((unsigned char)p[1])) {
            const char *after = NULL;
            int64_t ms = parse_lrc_timestamp(p+1, &after);
            if (ms >= 0 && after) {
                /* skip leading spaces; keep only real lyric text */
                while (*after == ' ') after++;
                size_t tlen = (size_t)(line_end - after);
                char *txt = (char *)bmalloc(tlen + 1);
                memcpy(txt, after, tlen); txt[tlen] = '\0';
                trim(txt);
                if (txt[0]) {
                    if (s->line_count + 1 > cap) {
                        cap = cap ? cap * 2 : 64;
                        s->lines = (struct lyric_line *)brealloc(s->lines, cap * sizeof(struct lyric_line));
                    }
                    s->lines[s->line_count].ms = ms;
                    s->lines[s->line_count].text = txt;
                    s->line_count++;
                } else {
                    bfree(txt);
                }
            }
        }
        p = line_end;
        while (*p == '\r' || *p == '\n') p++;
    }

    /* LRC timestamps are the sync base; keep them in chronological order. */
    if (s->line_count > 1)
        qsort(s->lines, s->line_count, sizeof(*s->lines), compare_lyric_lines);
}

static void clean_title(const char *in, char *out, size_t out_sz)
{
    size_t n = strlen(in);
    if (n >= out_sz) n = out_sz - 1;
    memcpy(out, in, n); out[n] = '\0';
    /* remove trailing " - Remaster..." or " (Remaster...)" */
    char *pos = strstr(out, " - Remaster");
    if (pos) { *pos = '\0'; }
    pos = strstr(out, " (Remaster");
    if (pos) { *pos = '\0'; }
    trim(out);
    if (!out[0]) { strncpy(out, in, out_sz-1); out[out_sz-1]='\0'; }
}

static bool fetch_lyrics_for(struct spotify_lyrics_source *s, const char *artist, const char *title)
{
    char clean[256];
    char *aenc = NULL, *tenc = NULL;
    char path[1024];
    wchar_t wpath[1024];
    DWORD status = 0;
    DWORD last_status = 0;
    char *body = NULL;
    char *synced = NULL, *plain = NULL;
    bool instrumental = false;
    bool ok = false;
    bool saw_instrumental = false;
    double api_duration_s = -1.0;

    clean_title(title, clean, sizeof(clean));
    write_lyrics_debug(s, artist, title, "track-start", NULL, 0, NULL, NULL, NULL,
                       false, false);

    /* Try /api/get */
    aenc = url_encode(artist);
    tenc = url_encode(clean);
    snprintf(path, sizeof(path), "/api/get?artist_name=%s&track_name=%s", aenc, tenc);
    bfree(aenc);
    bfree(tenc);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024);
    status = 0;
    body = http_get(L"lrclib.net", wpath, &status);
    last_status = status;
    if (body && status == 200) {
        synced = json_get_string(body, "syncedLyrics");
        plain = json_get_string(body, "plainLyrics");
        instrumental = json_get_bool(body, "instrumental", false);
        api_duration_s = json_get_number(body, "duration", -1.0);
        if ((synced && synced[0]) || (plain && plain[0])) {
            ok = true;
            instrumental = false;
        } else if (instrumental) {
            /* Don't trust instrumental until we verify there are no lyrics. */
            saw_instrumental = true;
            instrumental = false;
        }
    }
    write_lyrics_debug(s, artist, title, "api/get", path, status, body, synced, plain,
                       instrumental || saw_instrumental, ok);
    blog(LOG_INFO, "Spotify Lyrics: LRCLIB /get HTTP %lu, synced=%zu, plain=%zu%s",
         (unsigned long)status, synced ? strlen(synced) : 0, plain ? strlen(plain) : 0,
         saw_instrumental && !ok ? ", instrumental reported (verifying)" : "");
    if (body)
        bfree(body);
    body = NULL;

    if (!ok) {
        /* Search fallback / instrumental verification. */
        if (synced) {
            bfree(synced);
            synced = NULL;
        }
        if (plain) {
            bfree(plain);
            plain = NULL;
        }
        instrumental = false;

        char q[512];
        char *qenc;
        snprintf(q, sizeof(q), "%s %s", artist, clean);
        qenc = url_encode(q);
        snprintf(path, sizeof(path), "/api/search?q=%s", qenc);
        bfree(qenc);
        MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024);
        status = 0;
        body = http_get(L"lrclib.net", wpath, &status);
        last_status = status;
        if (body && status == 200) {
            /* Prefer synced lyrics from any result; fall back to plain lyrics. */
            synced = NULL;
            plain = NULL;
            instrumental = false;
            parse_search_payload(body, &synced, &plain, &instrumental, &api_duration_s);
            if ((synced && synced[0]) || (plain && plain[0])) {
                ok = true;
                instrumental = false;
            } else if (instrumental) {
                saw_instrumental = true;
                instrumental = false;
            }
        }
        write_lyrics_debug(s, artist, title,
                           saw_instrumental ? "api/search (verify instrumental)" : "api/search",
                           path, status, body, synced, plain,
                           instrumental || (saw_instrumental && !ok), ok);
        blog(LOG_INFO, "Spotify Lyrics: LRCLIB /search HTTP %lu, synced=%zu, plain=%zu",
             (unsigned long)status, synced ? strlen(synced) : 0, plain ? strlen(plain) : 0);
        if (body)
            bfree(body);
        body = NULL;
    }

    /* Only declare instrumental after lyrics lookup found no usable lyrics. */
    if (!ok && saw_instrumental) {
        instrumental = true;
        ok = true;
    }

    /* Synced lyrics always win. Plain lyrics are kept only when no synced LRC exists. */
    if (synced && synced[0] && plain) {
        bfree(plain);
        plain = NULL;
    }

    write_lyrics_debug(s, artist, title, "result", NULL, last_status, NULL, synced, plain,
                       instrumental, ok);

    EnterCriticalSection(&s->mutex);
    /* only apply if track still matches */
    if (s->have_track && _stricmp(s->artist, artist) == 0 && _stricmp(s->title, title) == 0) {
        free_lyrics(s);
        s->instrumental = instrumental;
        if (api_duration_s > 0)
            s->api_duration_ms = (int64_t)(api_duration_s * 1000.0);
        if (synced && synced[0])
            parse_synced_lyrics(s, synced);
        if (plain && plain[0])
            s->plain = str_dup(plain);
        /* Fall back to the last LRC timestamp when SMTC gives no duration. */
        if (s->track_duration_ms <= 0 && s->line_count > 0)
            s->track_duration_ms = s->lines[s->line_count - 1].ms + 5000;
        s->lyrics_loaded = true;
        s->fetch_failed = !ok && !instrumental;

        bool has_lyrics = (s->line_count > 0) || (s->plain && s->plain[0]);
        if (!has_lyrics && !s->instrumental && (s->lyrics_loaded || s->fetch_failed)) {
            if (s->no_lyrics_since_ms == 0)
                s->no_lyrics_since_ms = now_ms();
        } else {
            s->no_lyrics_since_ms = 0;
        }
    }
    LeaveCriticalSection(&s->mutex);

    if (synced)
        bfree(synced);
    if (plain)
        bfree(plain);
    return ok;
}
/* -------------------- render selection -------------------- */
static void build_display_text(struct spotify_lyrics_source *s, char *out, size_t out_sz,
                               int *active_row_out)
{
    char no_lyrics[128];
    struct lyric_line *lines_copy = NULL;
    size_t count = 0;
    char *plain = NULL;
    bool have_track=false;
    bool instrumental=false, loaded=false, failed=false;
    bool hide_when_no_track=false, estimate_plain_sync=true;
    uint64_t hide_transition_ms=0;
    uint64_t no_track_since_ms=0;
    uint64_t start_ms=0;
    uint64_t paused_at_ms=0;
    bool paused=false;
    int64_t duration_ms=-1;
    int64_t api_duration_ms=-1;
    uint64_t no_lyrics_since_ms=0;
    int offset_ms=0;
    uint32_t rows=2;
    uint32_t active_row=0;

    /* No track or hidden state => no text; playing with no lyrics => status text. */
    out[0] = '\0';
    if (active_row_out)
        *active_row_out = 0;

    EnterCriticalSection(&s->mutex);
    strncpy(no_lyrics, s->no_lyrics_text, sizeof(no_lyrics)-1);
    no_lyrics[sizeof(no_lyrics)-1] = '\0';
    have_track = s->have_track;
    instrumental = s->instrumental;
    loaded = s->lyrics_loaded;
    failed = s->fetch_failed;
    start_ms = s->track_start_ms;
    paused = s->paused;
    paused_at_ms = s->paused_at_ms;
    duration_ms = s->track_duration_ms;
    api_duration_ms = s->api_duration_ms;
    no_lyrics_since_ms = s->no_lyrics_since_ms;
    offset_ms = s->offset_ms;
    rows = s->rows;
    active_row = s->active_row;
    hide_when_no_track = s->hide_when_no_track;
    estimate_plain_sync = s->estimate_plain_sync;
    hide_transition_ms = s->hide_transition_ms;
    no_track_since_ms = s->no_track_since_ms;
    if (s->line_count > 0) {
        count = s->line_count;
        lines_copy = (struct lyric_line *)bmalloc(sizeof(struct lyric_line)*count);
        for (size_t i=0;i<count;i++) {
            lines_copy[i].ms = s->lines[i].ms;
            lines_copy[i].text = str_dup(s->lines[i].text);
        }
    }
    if (s->plain)
        plain = str_dup(s->plain);
    LeaveCriticalSection(&s->mutex);

    /*
     * Hide real lyrics five seconds after playback is lost, but never
     * earlier than five seconds after a properties update.
     */
    uint64_t current_ms = now_ms();
    bool playback_lost = no_track_since_ms != 0 &&
                         current_ms >= no_track_since_ms &&
                         (current_ms - no_track_since_ms) >= 5000;
    bool hide_now = hide_when_no_track && playback_lost &&
                    current_ms >= hide_transition_ms;

    uint64_t clock_ms = paused ? paused_at_ms : current_ms;
    int64_t elapsed = (int64_t)clock_ms - (int64_t)start_ms + (int64_t)offset_ms;
    if (elapsed < 0)
        elapsed = 0;
    int64_t effective_duration = duration_ms > 0 ? duration_ms : api_duration_ms;
    if (effective_duration > 0 && elapsed > effective_duration)
        elapsed = effective_duration;

    static uint64_t last_sync_log_ms = 0;
    if (current_ms >= last_sync_log_ms && (current_ms - last_sync_log_ms) >= 5000) {
        last_sync_log_ms = current_ms;
        blog(LOG_INFO,
             "Spotify Lyrics: sync elapsed=%lldms lines=%zu rows=%u track=%d hide=%d",
             (long long)elapsed, count, rows, have_track ? 1 : 0, hide_now ? 1 : 0);
    }

    if (hide_now) {
        /* Keep the last real lyrics for 5 seconds, then show nothing. */
        goto cleanup;
    }
    if (!hide_when_no_track && !have_track) {
        /* Without the hide option, lost playback shows no text immediately. */
        goto cleanup;
    }

    /*
     * A detected track is playing but has no usable lyrics. Wait until the
     * lookup has finished, then show an explicit status. "No Lyrics Found"
     * stays visible for 15 seconds, then the source becomes transparent.
     */
    if (have_track && count == 0 && (!plain || !plain[0])) {
        if (instrumental) {
            snprintf(out, out_sz, "Instrumental");
        } else if (loaded || failed) {
            if (no_lyrics_since_ms != 0 &&
                current_ms >= no_lyrics_since_ms &&
                (current_ms - no_lyrics_since_ms) >= 15000) {
                goto cleanup;
            }
            snprintf(out, out_sz, "%s", no_lyrics[0] ? no_lyrics : "No Lyrics Found");
        }
        goto cleanup;
    }

    if (rows == 0)
        rows = 1;
    if (active_row >= rows)
        active_row = 0;

    if (count > 0) {
        /*
         * Synced lyrics are rendered directly from the parsed LRC timestamps.
         * Always show previous / current / next real lyric line, with the
         * current line highlighted as the middle row. Timestamps are never
         * copied into the displayed text.
         */
        long long idx = -1;
        for (size_t i=0;i<count;i++) {
            if (lines_copy[i].ms <= elapsed)
                idx = (long long)i;
            else
                break;
        }

        long long cur = idx >= 0 ? idx : 0;
        long long prev = cur > 0 ? cur - 1 : -1;
        long long next = (cur + 1 < (long long)count) ? cur + 1 : -1;
        const long long visible[3] = {prev, cur, next};

        struct dstr ds;
        dstr_init(&ds);
        for (int r=0; r<3; r++) {
            long long li = visible[r];
            const char *txt = (li >= 0 && (size_t)li < count) ? lines_copy[li].text : "";
            if (r > 0)
                dstr_cat(&ds, "\n");
            if (txt && txt[0])
                dstr_cat(&ds, txt);
            else
                dstr_cat(&ds, " ");
        }

        if (active_row_out)
            *active_row_out = 1;

        strncpy(out, ds.array ? ds.array : "", out_sz-1);
        out[out_sz-1] = '\0';
        dstr_free(&ds);

        static uint64_t last_synced_log_ms = 0;
        if (current_ms >= last_synced_log_ms &&
            (current_ms - last_synced_log_ms) >= 5000) {
            last_synced_log_ms = current_ms;
            char log_text[600];
            strncpy(log_text, out, sizeof(log_text)-1);
            log_text[sizeof(log_text)-1] = '\0';
            for (char *q=log_text; *q; q++) {
                if (*q == '\n')
                    *q = '|';
            }
            blog(LOG_INFO, "Spotify Lyrics: synced idx=%lld elapsed=%lldms show=[%s]",
                 (long long)cur, (long long)elapsed, log_text);
        }
        goto cleanup;
    }

    if (plain && plain[0]) {
        struct dstr ds;
        dstr_init(&ds);
        char *copy = str_dup(plain);
        char *lines_arr[512];
        int nlines = 0;
        char *ctx = NULL;
        char *tok = strtok_s(copy, "\r\n", &ctx);
        while (tok && nlines < 512) {
            trim(tok);
            if (tok[0])
                lines_arr[nlines++] = tok;
            tok = strtok_s(NULL, "\r\n", &ctx);
        }

        if (nlines > 0) {
            long long idx = 0;
            int64_t plain_duration = effective_duration;
            if (estimate_plain_sync) {
                if (plain_duration <= 0)
                    plain_duration = (int64_t)nlines * 3500; /* rough fallback */

                /*
                 * Use the track length as a base, with a small lead so plain
                 * lyrics appear slightly ahead instead of lagging behind.
                 */
                int64_t usable = plain_duration - 1500;
                if (usable < plain_duration / 2)
                    usable = plain_duration;
                if (usable < 1)
                    usable = 1;

                int64_t sync_elapsed = elapsed + 1200;
                if (sync_elapsed < 0)
                    sync_elapsed = 0;
                if (sync_elapsed > usable)
                    sync_elapsed = usable;

                /* Weight by line length so longer lines get more time. */
                int weights[512];
                int total_weight = 0;
                for (int i=0; i<nlines; i++) {
                    int w = (int)strlen(lines_arr[i]);
                    if (w < 8)
                        w = 8;
                    weights[i] = w;
                    total_weight += w;
                }
                if (total_weight <= 0)
                    total_weight = nlines;

                int64_t acc = 0;
                idx = nlines - 1;
                for (int i=0; i<nlines; i++) {
                    acc += weights[i];
                    if (sync_elapsed * total_weight < acc * usable) {
                        idx = i;
                        break;
                    }
                }
            }
            long long prev = idx > 0 ? idx - 1 : -1;
            long long next = (idx + 1 < nlines) ? idx + 1 : -1;
            const long long visible[3] = {prev, idx, next};

            for (int r=0; r<3; r++) {
                long long li = visible[r];
                const char *txt = (li >= 0 && li < nlines) ? lines_arr[li] : "";
                if (r > 0)
                    dstr_cat(&ds, "\n");
                if (txt && txt[0])
                    dstr_cat(&ds, txt);
                else
                    dstr_cat(&ds, " ");
            }

            if (active_row_out)
                *active_row_out = 1;

            if (ds.array && ds.array[0]) {
                strncpy(out, ds.array, out_sz-1);
                out[out_sz-1] = '\0';
            }
        }

        bfree(copy);
        dstr_free(&ds);
        goto cleanup;
    }

cleanup:
    if (lines_copy) {
        for (size_t i=0;i<count;i++)
            bfree(lines_copy[i].text);
        bfree(lines_copy);
    }
    if (plain)
        bfree(plain);
}

/* Determine which visible row index is the active one (for styling) */
static int get_active_visible_row(struct spotify_lyrics_source *s)
{
    int ar = 0;
    EnterCriticalSection(&s->mutex);
    ar = (int)s->active_row;
    LeaveCriticalSection(&s->mutex);
    return ar;
}
/* -------------------- GDI+ text rendering helpers -------------------- */
struct line_layout {
    wchar_t *wline;
    float draw_size;
    float margin;
    float text_w;
    bool shrunk;
    bool has_visible;
};

static void fit_lyrics_line(Graphics &g, const wchar_t *face, float size, uint32_t max_width,
                            const char *line_text, struct line_layout *out)
{
    out->wline = NULL;
    out->draw_size = size;
    out->margin = 18.0f;
    out->text_w = 0.0f;
    out->shrunk = false;
    out->has_visible = false;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, line_text, -1, NULL, 0);
    out->wline = (wchar_t *)bmalloc(sizeof(wchar_t) * (wlen > 0 ? wlen : 1));
    if (wlen > 0)
        MultiByteToWideChar(CP_UTF8, 0, line_text, -1, out->wline, wlen);
    else
        out->wline[0] = 0;

    for (const wchar_t *p = out->wline; *p; p++) {
        if (!iswspace(*p)) {
            out->has_visible = true;
            break;
        }
    }

    float min_margin = 4.0f;
    float avail_w = (float)max_width - out->margin * 2.0f;
    if (avail_w < 10.0f)
        avail_w = (float)max_width - 4.0f;
    if (avail_w < 1.0f)
        avail_w = 1.0f;

    FontFamily family(face);
    bool family_ok = (family.GetLastStatus() == Ok);
    StringFormat measure_fmt;
    measure_fmt.SetAlignment(StringAlignmentNear);
    measure_fmt.SetLineAlignment(StringAlignmentNear);
    measure_fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    measure_fmt.SetTrimming(StringTrimmingNone);

    auto measure = [&](float fs, float &w_out) {
        Font *measure_font = family_ok
            ? new Font(&family, fs, FontStyleRegular, UnitPixel)
            : new Font(L"Arial", fs, FontStyleRegular, UnitPixel);
        RectF measure_rect(0.0f, 0.0f, 100000.0f, 100000.0f);
        RectF bounds(0.0f, 0.0f, 0.0f, 0.0f);
        g.MeasureString(out->wline, -1, measure_font, measure_rect, &measure_fmt, &bounds);
        delete measure_font;
        w_out = bounds.Width;
    };

    if (out->has_visible) {
        for (int pass = 0; pass < 8; pass++) {
            measure(out->draw_size, out->text_w);
            if (out->text_w <= avail_w || out->draw_size <= 10.0f)
                break;

            float scale = avail_w / out->text_w;
            if (scale > 0.98f)
                scale = 0.98f;
            float next = floorf(out->draw_size * scale);
            if (next < 10.0f)
                next = 10.0f;
            if (next >= out->draw_size)
                next = out->draw_size - 1.0f;
            out->draw_size = next;
            out->shrunk = true;

            if (out->margin > min_margin) {
                out->margin -= 4.0f;
                if (out->margin < min_margin)
                    out->margin = min_margin;
                avail_w = (float)max_width - out->margin * 2.0f;
                if (avail_w < 1.0f)
                    avail_w = 1.0f;
            }
        }
        measure(out->draw_size, out->text_w);
    } else {
        out->text_w = 0.0f;
        out->margin = 8.0f;
    }
}

static void draw_lyrics_line(Graphics &g, const wchar_t *face, uint32_t obs_color,
                             float y, uint32_t width, int32_t line_spacing,
                             const struct line_layout *line, float row_height)
{
    BYTE rr = (BYTE)((obs_color >> 0) & 0xFF);
    BYTE gg = (BYTE)((obs_color >> 8) & 0xFF);
    BYTE bb = (BYTE)((obs_color >> 16) & 0xFF);
    SolidBrush brush(Color(255, rr, gg, bb));

    /* Long rows that shrink get bold for readability; other rows stay normal. */
    FontStyle style = line->shrunk ? FontStyleBold : FontStyleRegular;
    FontFamily family(face);
    bool family_ok = (family.GetLastStatus() == Ok);
    Font *font = family_ok
        ? new Font(&family, line->draw_size, style, UnitPixel)
        : new Font(L"Arial", line->draw_size, style, UnitPixel);

    RectF layout(line->margin, y, (REAL)width - line->margin * 2.0f,
                 row_height + (REAL)line_spacing + 2.0f);
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentCenter);
    fmt.SetLineAlignment(StringAlignmentNear);
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    fmt.SetTrimming(StringTrimmingNone);
    g.DrawString(line->wline, -1, font, layout, &fmt, &brush);

    delete font;
}

static uint32_t calc_required_lyrics_height(uint32_t width, uint32_t rows,
                                             uint32_t font_size, uint32_t active_font_size,
                                             int32_t line_spacing, uint32_t active_row,
                                             const char *font_face)
{
    if (rows == 0)
        rows = 1;
    if (active_row >= rows)
        active_row = 0;
    if (width < 16)
        width = 16;

    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    uint32_t needed = 16;
    if (GdiplusStartup(&token, &gsi, NULL) != Ok)
        return needed;

    {
        Bitmap bitmap((INT)width, 4, PixelFormat32bppARGB);
        Graphics g(&bitmap);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);

        wchar_t wface[128];
        MultiByteToWideChar(CP_UTF8, 0, font_face && font_face[0] ? font_face : "Arial", -1, wface, 128);
        FontFamily family(wface);
        bool family_ok = (family.GetLastStatus() == Ok);

        StringFormat measure_fmt;
        measure_fmt.SetAlignment(StringAlignmentNear);
        measure_fmt.SetLineAlignment(StringAlignmentNear);
        measure_fmt.SetFormatFlags(StringFormatFlagsNoWrap);
        measure_fmt.SetTrimming(StringTrimmingNone);

        const wchar_t *sample = L"Agjpy|TÉЙД한ग";
        float total_h = 0.0f;
        for (uint32_t i = 0; i < rows; i++) {
            float fs = (i == active_row) ? (float)active_font_size : (float)font_size;
            Font *font = family_ok
                ? new Font(&family, fs, FontStyleRegular, UnitPixel)
                : new Font(L"Arial", fs, FontStyleRegular, UnitPixel);
            RectF measure_rect(0.0f, 0.0f, 100000.0f, 100000.0f);
            RectF bounds(0.0f, 0.0f, 0.0f, fs);
            g.MeasureString(sample, -1, font, measure_rect, &measure_fmt, &bounds);
            delete font;

            float line_h = bounds.Height;
            if (line_h < fs)
                line_h = fs;
            total_h += line_h + (float)line_spacing;
        }
        if (total_h > 0)
            total_h -= (float)line_spacing;
        needed = (uint32_t)ceilf(total_h + 4.0f);
        if (needed < 16)
            needed = 16;
    }

    GdiplusShutdown(token);
    return needed;
}

static void draw_rounded_background(Graphics &g, uint32_t width, uint32_t height,
                                    uint32_t obs_color, int32_t transparency)
{
    if (transparency >= 100)
        return;

    BYTE rr = (BYTE)((obs_color >> 0) & 0xFF);
    BYTE gg = (BYTE)((obs_color >> 8) & 0xFF);
    BYTE bb = (BYTE)((obs_color >> 16) & 0xFF);
    BYTE alpha = (BYTE)(255 * (100 - transparency) / 100);

    REAL radius = 12.0f;
    if (radius > (REAL)width / 2.0f)
        radius = (REAL)width / 2.0f;
    if (radius > (REAL)height / 2.0f)
        radius = (REAL)height / 2.0f;
    if (radius <= 0.0f)
        return;

    REAL w = (REAL)width;
    REAL h = (REAL)height;
    REAL d = radius * 2.0f;

    GraphicsPath path;
    path.AddArc(0.0f, 0.0f, d, d, 180.0f, 90.0f);
    path.AddArc(w - d, 0.0f, d, d, 270.0f, 90.0f);
    path.AddArc(w - d, h - d, d, d, 0.0f, 90.0f);
    path.AddArc(0.0f, h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();

    SolidBrush brush(Color(alpha, rr, gg, bb));
    g.FillPath(&brush, &path);
}

static void render_text_bitmap(struct spotify_lyrics_source *s)
{
    char text[4096];
    char font_face[128];
    uint32_t width, height, font_size, active_font_size, color, active_color;
    uint32_t background_color;
    int32_t background_transparency;
    int32_t line_spacing;
    int active_row = 0;

    build_display_text(s, text, sizeof(text), &active_row);

    EnterCriticalSection(&s->mutex);
    width = s->width;
    height = s->height;
    font_size = s->font_size;
    active_font_size = s->active_font_size;
    color = s->color;
    active_color = s->active_color;
    background_color = s->background_color;
    background_transparency = s->background_transparency;
    line_spacing = s->line_spacing;
    strncpy(font_face, s->font_face, sizeof(font_face) - 1);
    font_face[sizeof(font_face) - 1] = '\0';
    if (s->bitmap && s->last_render_w == width && s->last_render_h == height &&
        s->last_active_row == active_row &&
        strcmp(s->last_rendered, text) == 0) {
        LeaveCriticalSection(&s->mutex);
        return;
    }
    LeaveCriticalSection(&s->mutex);

    if (width < 16)
        width = 16;
    if (height < 16)
        height = 16;

    int text_lines = 1;
    for (const char *q=text; *q; q++) {
        if (*q == '\n')
            text_lines++;
    }
    if (active_row < 0 || active_row >= text_lines)
        active_row = text_lines - 1;

    /* Empty text means a fully transparent bitmap: do not invoke GDI+ at all. */
    if (text[0] == '\0') {
        uint8_t *empty_bmp = (uint8_t *)bzalloc((size_t)width * (size_t)height * 4);
        EnterCriticalSection(&s->mutex);
        if (s->bitmap)
            bfree(s->bitmap);
        s->bitmap = empty_bmp;
        s->tex_width = width;
        s->tex_height = height;
        s->last_rendered[0] = '\0';
        s->last_active_row = active_row;
        s->last_render_w = width;
        s->last_render_h = height;
        LeaveCriticalSection(&s->mutex);
        return;
    }

    uint8_t *bmp = (uint8_t *)bzalloc((size_t)width * (size_t)height * 4);

    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    if (GdiplusStartup(&token, &gsi, NULL) == Ok) {
        {
            Bitmap bitmap((INT)width, (INT)height, (INT)width * 4, PixelFormat32bppARGB, bmp);
            Graphics g(&bitmap);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
            g.Clear(Color(0, 0, 0, 0));

            char *copy = str_dup(text);
            char *lines_arr[32];
            int nlines = 0;
            char *ctx = NULL;
            char *tok = strtok_s(copy, "\n", &ctx);
            while (tok && nlines < 32) {
                lines_arr[nlines++] = tok;
                tok = strtok_s(NULL, "\n", &ctx);
            }
            if (nlines == 0)
                lines_arr[nlines++] = (char *)"";

            float total_h = 0.0f;
            for (int i = 0; i < nlines; i++) {
                float fs = (i == active_row) ? (float)active_font_size : (float)font_size;
                total_h += fs + (float)line_spacing;
            }
            if (total_h > 0)
                total_h -= (float)line_spacing;
            float y = ((float)height - total_h) / 2.0f;
            if (y < 0)
                y = 0;

            wchar_t wface[128];
            MultiByteToWideChar(CP_UTF8, 0, font_face[0] ? font_face : "Arial", -1, wface, 128);

            struct line_layout layouts[32];
            memset(layouts, 0, sizeof(layouts));

            float max_content_w = 0.0f;
            for (int i = 0; i < nlines; i++) {
                bool active = (i == active_row);
                float fs = active ? (float)active_font_size : (float)font_size;
                fit_lyrics_line(g, wface, fs, width, lines_arr[i], &layouts[i]);
                float need = layouts[i].text_w + layouts[i].margin * 2.0f;
                if (need > max_content_w)
                    max_content_w = need;
            }

            /* Fit source width to the widest visible row, capped by configured width. */
            uint32_t content_w = (uint32_t)ceilf(max_content_w);
            if (content_w < 16)
                content_w = 16;
            if (content_w > width)
                content_w = width;

            /* Draw background sized to content (hugs lyrics). */
            draw_rounded_background(g, content_w, height, background_color, background_transparency);

            for (int i = 0; i < nlines; i++) {
                bool active = (i == active_row);
                float fs = active ? (float)active_font_size : (float)font_size;
                uint32_t c = active ? active_color : color;
                draw_lyrics_line(g, wface, c, y, content_w, line_spacing, &layouts[i], fs);
                y += fs + (float)line_spacing;
            }

            /* Crop bitmap to fitted width; render will center it in configured width. */
            if (content_w < width) {
                size_t new_stride = (size_t)content_w * 4;
                uint8_t *cropped = (uint8_t *)bzalloc(new_stride * (size_t)height);
                for (uint32_t row = 0; row < height; row++) {
                    memcpy(cropped + (size_t)row * new_stride,
                           bmp + (size_t)row * (size_t)width * 4,
                           new_stride);
                }
                bfree(bmp);
                bmp = cropped;
                width = content_w;
            }

            for (int i = 0; i < nlines; i++) {
                if (layouts[i].wline)
                    bfree(layouts[i].wline);
            }
            bfree(copy);
        }
        GdiplusShutdown(token);
    }

    /* PixelFormat32bppARGB is memory-order BGRA on little-endian, matching OBS GS_BGRA. */
    EnterCriticalSection(&s->mutex);
    if (s->bitmap)
        bfree(s->bitmap);
    s->bitmap = bmp;
    s->tex_width = width;
    s->tex_height = height;
    strncpy(s->last_rendered, text, sizeof(s->last_rendered) - 1);
    s->last_rendered[sizeof(s->last_rendered) - 1] = '\0';
    s->last_active_row = active_row;
    s->last_render_w = width;
    s->last_render_h = height;
    LeaveCriticalSection(&s->mutex);
}
/* -------------------- background thread -------------------- */
static unsigned __stdcall lyrics_thread(void *data)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data;
    char last_artist[256] = {0};
    char last_title[256] = {0};
    int64_t last_position_ms = -1;
    int64_t last_known_position_ms = -1;
    bool was_playing = false;
    bool apartment_initialized = false;

    /* C++/WinRT must be initialized before calling Windows Runtime APIs. */
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartment_initialized = true;
    } catch (...) {
        apartment_initialized = false;
    }

    while ((InterlockedCompareExchange(&s->thread_running, 0, 0) != 0)) {
        bool enabled;
        uint32_t poll_ms;
        EnterCriticalSection(&s->mutex);
        enabled = s->enabled;
        poll_ms = s->poll_ms;
        LeaveCriticalSection(&s->mutex);

        if (enabled) {
            struct spotify_track track;
            bool got = get_spotify_track(&track);

            if (got) {
                const char *artist = track.artist;
                const char *title = track.title;
                uint64_t tick_ms = now_ms();

                bool have_track_now=false, paused_now=false;
                int64_t internal_pos = -1;
                int64_t duration = -1;
                EnterCriticalSection(&s->mutex);
                have_track_now = s->have_track;
                paused_now = s->paused;
                if (have_track_now) {
                    uint64_t clock_ms = paused_now ? s->paused_at_ms : tick_ms;
                    internal_pos = (int64_t)clock_ms - (int64_t)s->track_start_ms;
                    duration = s->track_duration_ms;
                }
                LeaveCriticalSection(&s->mutex);

                bool changed = (_stricmp(artist, last_artist) != 0 ||
                                _stricmp(title, last_title) != 0);
                bool resume = have_track_now && paused_now && track.playing;
                bool restart = have_track_now && duration > 0 &&
                               internal_pos >= duration + 1000;

                /*
                 * Only an explicit position jump is a seek. Do not re-anchor the
                 * internal timer to every SMTC poll: stale positions made the
                 * lyrics jump backwards even while the song kept playing.
                 */
                bool seeked = false;
                int64_t position_delta = 0;
                if (track.position_ms >= 0 && last_position_ms >= 0) {
                    position_delta = track.position_ms - last_position_ms;
                    if (position_delta > 3000) {
                        seeked = true;
                        restart = false;
                    } else if (position_delta < -3000) {
                        if (duration <= 0 || last_position_ms >= duration - 10000)
                            restart = true;
                        else
                            seeked = true;
                    }
                }
                if (resume)
                    restart = false;

                /* Pause freezes the internal timer; resume shifts it forward. */
                EnterCriticalSection(&s->mutex);
                if (track.playing) {
                    s->no_track_since_ms = 0;
                    if (have_track_now && paused_now) {
                        uint64_t paused_for = tick_ms > s->paused_at_ms ?
                                              tick_ms - s->paused_at_ms : 0;
                        s->track_start_ms += paused_for;
                        s->paused = false;
                        s->paused_at_ms = 0;
                    }
                } else {
                    if (s->no_track_since_ms == 0)
                        s->no_track_since_ms = tick_ms;
                    if (have_track_now && !paused_now) {
                        s->paused = true;
                        s->paused_at_ms = tick_ms;
                    }
                }
                LeaveCriticalSection(&s->mutex);

                if (changed) {
                    blog(LOG_INFO, "Spotify Lyrics: track from %s: %s - %s",
                         track.from_smtc ? "system media controls" : "window title",
                         artist, title);
                    strncpy(last_artist, artist, sizeof(last_artist) - 1);
                    last_artist[sizeof(last_artist) - 1] = '\0';
                    strncpy(last_title, title, sizeof(last_title) - 1);
                    last_title[sizeof(last_title) - 1] = '\0';
                }

                /*
                 * Anchor the internal timer to the media position only when the
                 * song changed, was seeked, or ended. This is the clock used
                 * against the LRC timestamps when selecting a row.
                 */
                if (changed || seeked || restart) {
                    int64_t anchor_pos = track.position_ms;
                    if (anchor_pos < 0)
                        anchor_pos = last_known_position_ms;
                    if (anchor_pos < 0 || restart)
                        anchor_pos = 0;

                    EnterCriticalSection(&s->mutex);
                    if (changed) {
                        strncpy(s->artist, artist, sizeof(s->artist) - 1);
                        s->artist[sizeof(s->artist) - 1] = '\0';
                        strncpy(s->title, title, sizeof(s->title) - 1);
                        s->title[sizeof(s->title) - 1] = '\0';
                        s->have_track = true;
                        s->paused = !track.playing;
                        s->paused_at_ms = track.playing ? 0 : tick_ms;
                        free_lyrics(s); /* clear old lyrics */
                    }
                    if (track.duration_ms > 0)
                        s->track_duration_ms = track.duration_ms;
                    s->track_start_ms = tick_ms - (uint64_t)anchor_pos;
                    LeaveCriticalSection(&s->mutex);

                    if (changed) {
                        /* fetch new lyrics (blocking in this thread, fine) */
                        fetch_lyrics_for(s, artist, title);
                    } else if (restart) {
                        blog(LOG_INFO, "Spotify Lyrics: song ended; sync timer reset");
                    }
                }

                if (track.position_ms >= 0)
                    last_known_position_ms = track.position_ms;
                last_position_ms = track.position_ms;
                was_playing = track.playing;
            } else {
                last_position_ms = -1;
                last_known_position_ms = -1;
                was_playing = false;
                EnterCriticalSection(&s->mutex);
                if (s->no_track_since_ms == 0)
                    s->no_track_since_ms = now_ms();
                LeaveCriticalSection(&s->mutex);
                if (last_artist[0] || last_title[0]) {
                    last_artist[0] = 0;
                    last_title[0] = 0;
                    EnterCriticalSection(&s->mutex);
                    s->artist[0] = 0;
                    s->title[0] = 0;
                    s->have_track = false;
                    s->paused = false;
                    s->paused_at_ms = 0;
                    /* Keep cached lyrics so the hide option can delay hiding. */
                    LeaveCriticalSection(&s->mutex);
                }
            }
        }

        /* sleep in small chunks so we can exit quickly */
        uint32_t slept = 0;
        uint32_t step = 200;
        if (poll_ms < 250)
            poll_ms = 250;
        while ((InterlockedCompareExchange(&s->thread_running, 0, 0) != 0) &&
               slept < poll_ms) {
            os_sleep_ms(step);
            slept += step;
        }
    }

    if (apartment_initialized) {
        try {
            winrt::uninit_apartment();
        } catch (...) {
        }
    }
    return 0;
}

/* -------------------- OBS source callbacks -------------------- */
static void *spotify_lyrics_create(obs_data_t *settings, obs_source_t *source)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)bzalloc(sizeof(struct spotify_lyrics_source));
    s->source = source;
    InitializeCriticalSection(&s->mutex);
    s->width = 1200; s->height = 200; s->font_size = 48; s->active_font_size = 64;
    s->color = 0xFFFFFF; s->active_color = 0xFFFFFF;
    s->background_color = 0x000000; s->background_transparency = 50;
    s->line_spacing = 4; s->rows = 2; s->active_row = 0;
    s->last_good_width = s->width;
    s->last_good_height = s->height;
    s->last_good_font_size = s->font_size;
    s->last_good_active_font_size = s->active_font_size;
    s->last_good_line_spacing = s->line_spacing;
    s->last_good_rows = s->rows;
    s->last_good_active_row = s->active_row;
    s->layout_overflow = false;
    s->required_height = s->height;
    strcpy(s->font_face, "Arial");
    strcpy(s->no_lyrics_text, "No Lyrics Found");
    default_debug_file(s->debug_file, sizeof(s->debug_file));
    s->track_duration_ms = -1;
    s->api_duration_ms = -1;
    s->no_lyrics_since_ms = 0;
    s->paused = false;
    s->paused_at_ms = 0;
    s->hide_transition_ms = 0;
    s->no_track_since_ms = now_ms();
    s->poll_ms = 1000; s->offset_ms = 0; s->show_next = true; s->enabled = true;
    s->hide_when_no_track = false; s->estimate_plain_sync = true;

    /* apply settings */
    obs_source_update(source, settings);

    InterlockedExchange(&s->thread_running, 1);
    s->thread = (HANDLE)_beginthreadex(NULL, 0, lyrics_thread, s, 0, NULL);
    return s;
}

static void spotify_lyrics_destroy(void *data)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data;
    if (!s) return;
    InterlockedExchange(&s->thread_running, 0);
    if (s->thread) { WaitForSingleObject(s->thread, INFINITE); CloseHandle(s->thread); s->thread = NULL; }

    obs_enter_graphics();
    if (s->texture) { gs_texture_destroy(s->texture); s->texture = NULL; }
    obs_leave_graphics();

    EnterCriticalSection(&s->mutex);
    free_lyrics(s);
    if (s->bitmap) bfree(s->bitmap);
    LeaveCriticalSection(&s->mutex);
    DeleteCriticalSection(&s->mutex);
    bfree(s);
}

static void spotify_lyrics_update(void *data, obs_data_t *settings)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data;
    EnterCriticalSection(&s->mutex);
    s->width = (uint32_t)obs_data_get_int(settings, "width");
    s->height = (uint32_t)obs_data_get_int(settings, "height");
    const char *ff = obs_data_get_string(settings, "font_face");
    strncpy(s->font_face, ff ? ff : "Arial", sizeof(s->font_face)-1); s->font_face[sizeof(s->font_face)-1]=0;
    s->font_size = (uint32_t)obs_data_get_int(settings, "font_size");
    s->active_font_size = (uint32_t)obs_data_get_int(settings, "active_font_size");
    s->color = (uint32_t)obs_data_get_int(settings, "font_color");
    s->active_color = (uint32_t)obs_data_get_int(settings, "active_font_color");
    s->background_color = (uint32_t)obs_data_get_int(settings, "background_color");
    s->background_transparency = (int32_t)obs_data_get_int(settings, "background_transparency");
    if (s->background_transparency < 0)
        s->background_transparency = 0;
    if (s->background_transparency > 100)
        s->background_transparency = 100;
    s->line_spacing = (int32_t)obs_data_get_int(settings, "line_spacing");
    s->rows = (uint32_t)obs_data_get_int(settings, "rows");
    s->active_row = (uint32_t)obs_data_get_int(settings, "active_row");

    uint32_t required_h = calc_required_lyrics_height(
        s->width, s->rows, s->font_size, s->active_font_size,
        s->line_spacing, s->active_row, s->font_face);
    s->required_height = required_h;
    if ((uint32_t)required_h > s->height) {
        s->layout_overflow = true;
    } else {
        s->layout_overflow = false;
        s->last_good_width = s->width;
        s->last_good_height = s->height;
        s->last_good_font_size = s->font_size;
        s->last_good_active_font_size = s->active_font_size;
        s->last_good_line_spacing = s->line_spacing;
        s->last_good_rows = s->rows;
        s->last_good_active_row = s->active_row;
    }
    const char *nl = obs_data_get_string(settings, "no_lyrics_text");
    if (!nl || !*nl || strcmp(nl, "No lyrics Found") == 0)
        nl = "No Lyrics Found";
    strncpy(s->no_lyrics_text, nl, sizeof(s->no_lyrics_text)-1);
    s->no_lyrics_text[sizeof(s->no_lyrics_text)-1] = 0;
    const char *df = obs_data_get_string(settings, "debug_file");
    if (df && *df && !is_old_default_debug_file(df)) {
        strncpy(s->debug_file, df, sizeof(s->debug_file)-1);
    } else {
        default_debug_file(s->debug_file, sizeof(s->debug_file));
    }
    s->debug_file[sizeof(s->debug_file)-1] = 0;
    s->poll_ms = (uint32_t)obs_data_get_int(settings, "poll_ms");
    s->offset_ms = (int32_t)obs_data_get_int(settings, "offset_ms");
    s->show_next = obs_data_get_bool(settings, "show_next");
    s->enabled = obs_data_get_bool(settings, "enabled");
    s->hide_when_no_track = obs_data_get_bool(settings, "hide_when_no_track");
    s->estimate_plain_sync = obs_data_get_bool(settings, "estimate_plain_sync");
    /* Any properties update restarts the 5-second hide grace period. */
    s->hide_transition_ms = now_ms() + 5000;
    /* force re-render */
    s->last_rendered[0] = '\0';
    LeaveCriticalSection(&s->mutex);
}

static void spotify_lyrics_defaults(obs_data_t *settings)
{
    obs_data_set_default_int(settings, "width", 1200);
    obs_data_set_default_int(settings, "height", 200);
    obs_data_set_default_string(settings, "font_face", "Arial");
    obs_data_set_default_int(settings, "font_size", 48);
    obs_data_set_default_int(settings, "active_font_size", 64);
    obs_data_set_default_int(settings, "font_color", 0xFFFFFF);
    obs_data_set_default_int(settings, "active_font_color", 0xFFFFFF);
    obs_data_set_default_int(settings, "background_color", 0x000000);
    obs_data_set_default_int(settings, "background_transparency", 50);
    obs_data_set_default_int(settings, "line_spacing", 4);
    obs_data_set_default_int(settings, "rows", 2);
    obs_data_set_default_int(settings, "active_row", 0);
    obs_data_set_default_string(settings, "no_lyrics_text", "No Lyrics Found");
    char debug_path[512];
    default_debug_file(debug_path, sizeof(debug_path));
    obs_data_set_default_string(settings, "debug_file", debug_path);
    obs_data_set_default_int(settings, "poll_ms", 1000);
    obs_data_set_default_int(settings, "offset_ms", 0);
    obs_data_set_default_bool(settings, "show_next", true);
    obs_data_set_default_bool(settings, "enabled", true);
    obs_data_set_default_bool(settings, "hide_when_no_track", false);
    obs_data_set_default_bool(settings, "estimate_plain_sync", true);
}

static bool layout_revert_clicked(obs_properties_t *props, obs_property_t *property, void *data)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data;
    UNUSED_PARAMETER(property);
    if (!s)
        return false;

    obs_data_t *settings = obs_source_get_settings(s->source);
    EnterCriticalSection(&s->mutex);
    obs_data_set_int(settings, "width", s->last_good_width);
    obs_data_set_int(settings, "height", s->last_good_height);
    obs_data_set_int(settings, "font_size", s->last_good_font_size);
    obs_data_set_int(settings, "active_font_size", s->last_good_active_font_size);
    obs_data_set_int(settings, "line_spacing", s->last_good_line_spacing);
    obs_data_set_int(settings, "rows", s->last_good_rows);
    obs_data_set_int(settings, "active_row", s->last_good_active_row);
    s->layout_overflow = false;
    LeaveCriticalSection(&s->mutex);
    obs_source_update(s->source, settings);
    obs_data_release(settings);

    obs_property_t *warn = obs_properties_get(props, "layout_warning");
    if (warn)
        obs_property_set_visible(warn, false);
    obs_property_t *revert = obs_properties_get(props, "layout_revert");
    if (revert)
        obs_property_set_visible(revert, false);
    obs_property_t *extend = obs_properties_get(props, "layout_extend_height");
    if (extend)
        obs_property_set_visible(extend, false);
    return true;
}

static bool layout_extend_clicked(obs_properties_t *props, obs_property_t *property, void *data)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data;
    UNUSED_PARAMETER(property);
    if (!s)
        return false;

    obs_data_t *settings = obs_source_get_settings(s->source);
    EnterCriticalSection(&s->mutex);
    uint32_t needed = s->required_height ? s->required_height : s->height;
    if (needed < 40)
        needed = 40;
    obs_data_set_int(settings, "height", (int)needed);
    s->layout_overflow = false;
    LeaveCriticalSection(&s->mutex);
    obs_source_update(s->source, settings);
    obs_data_release(settings);

    obs_property_t *warn = obs_properties_get(props, "layout_warning");
    if (warn)
        obs_property_set_visible(warn, false);
    obs_property_t *revert = obs_properties_get(props, "layout_revert");
    if (revert)
        obs_property_set_visible(revert, false);
    obs_property_t *extend = obs_properties_get(props, "layout_extend_height");
    if (extend)
        obs_property_set_visible(extend, false);
    return true;
}

static void populate_font_list(obs_property_t *list)
{
    ULONG_PTR token = 0;
    GdiplusStartupInput gsi;
    if (GdiplusStartup(&token, &gsi, NULL) != Ok)
        return;

    InstalledFontCollection col;
    int count = col.GetFamilyCount();
    if (count > 0) {
        FontFamily *families = new FontFamily[count];
        int got = 0;
        if (col.GetFamilies(count, families, &got) == Ok) {
            for (int i = 0; i < got; i++) {
                WCHAR name[LF_FACESIZE];
                if (families[i].GetFamilyName(name) != Ok)
                    continue;

                char utf8[256];
                int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, (int)sizeof(utf8), NULL, NULL);
                if (n <= 1 || utf8[0] == '\0')
                    continue;

                obs_property_list_add_string(list, utf8, utf8);
            }
        }
        delete[] families;
    }

    GdiplusShutdown(token);
}

static obs_properties_t *spotify_lyrics_properties(void *data)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data;
    obs_properties_t *p = obs_properties_create();
    obs_properties_add_int(p, "width", "Source width (px)", 100, 3840, 10);
    obs_properties_add_int(p, "height", "Source height (px)", 40, 2160, 10);

    obs_property_t *font_list = obs_properties_add_list(
        p, "font_face", "Font",
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    populate_font_list(font_list);

    obs_properties_add_int(p, "font_size", "Font size (normal)", 8, 200, 1);
    obs_properties_add_int(p, "active_font_size", "Active row font size (default larger)", 8, 240, 1);
    obs_properties_add_color(p, "font_color", "Font color");
    obs_properties_add_color(p, "active_font_color", "Active row font color");
    obs_properties_add_color(p, "background_color", "Background color");
    obs_properties_add_int_slider(p, "background_transparency",
                                  "Background transparency (%)", 0, 100, 1);
    obs_properties_add_int(p, "line_spacing", "Line spacing (px)", -20, 100, 1);
    obs_properties_add_int(p, "rows", "Visible rows", 1, 10, 1);
    obs_properties_add_int(p, "active_row", "Preferred current-row position (0 = top)", 0, 9, 1);

    obs_property_t *warn = obs_properties_add_text(
        p, "layout_warning",
        "Text does not fit the current source height. Use a button below to fix it.",
        OBS_TEXT_INFO);
    obs_property_t *revert = obs_properties_add_button2(
        p, "layout_revert", "Revert to last fitting configuration", layout_revert_clicked, s);
    obs_property_t *extend = obs_properties_add_button2(
        p, "layout_extend_height", "Extend source height to fit text", layout_extend_clicked, s);

    bool overflow = false;
    if (s) {
        EnterCriticalSection(&s->mutex);
        overflow = s->layout_overflow;
        LeaveCriticalSection(&s->mutex);
    }
    obs_property_set_visible(warn, overflow);
    obs_property_set_visible(revert, overflow);
    obs_property_set_visible(extend, overflow);

    obs_properties_add_text(p, "no_lyrics_text", "Text while playing when no lyrics are available",
                            OBS_TEXT_DEFAULT);
    obs_properties_add_path(p, "debug_file",
                            "Lyrics debug file (blank = E:\\Spotify OBS Plugin\\lyrics_debug.txt)",
                            OBS_PATH_FILE_SAVE, "Text files (*.txt)", NULL);
    obs_properties_add_int(p, "poll_ms", "Poll interval (ms)", 250, 5000, 250);
    obs_properties_add_int(p, "offset_ms", "Timing offset (ms)", -10000, 10000, 100);
    obs_properties_add_bool(p, "show_next", "Synced lyrics mode");
    obs_properties_add_bool(p, "estimate_plain_sync", "Estimate timing for unsynced lyrics");
    obs_properties_add_bool(p, "hide_when_no_track", "Hide text when no Spotify track is playing");
    obs_properties_add_bool(p, "enabled", "Enabled");
    return p;
}

static void spotify_lyrics_tick(void *data, float seconds)
{
    UNUSED_PARAMETER(seconds);
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data;
    /* render/update bitmap on tick (CPU) - lightweight when unchanged */
    render_text_bitmap(s);
}

static void spotify_lyrics_render(void *data, gs_effect_t *effect)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data;
    if (!s)
        return;
    EnterCriticalSection(&s->mutex);
    uint32_t w = s->tex_width;
    uint32_t h = s->tex_height;
    uint32_t configured_w = s->width;
    uint8_t *bmp = s->bitmap;
    if (bmp && w > 0 && h > 0) {
        const uint8_t *data_ptr = bmp;
        if (!s->texture || gs_texture_get_width(s->texture) != w || gs_texture_get_height(s->texture) != h) {
            if (s->texture)
                gs_texture_destroy(s->texture);
            /* Dynamic is required for gs_texture_set_image() to update it. */
            s->texture = gs_texture_create(w, h, GS_BGRA, 1, &data_ptr, GS_DYNAMIC);
        } else {
            gs_texture_set_image(s->texture, bmp, w * 4, false);
        }
    }

    if (s->texture) {
        /* Center the fitted content within the configured source width. */
        float x_off = 0.0f;
        if (configured_w > w)
            x_off = ((float)configured_w - (float)w) / 2.0f;

        gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_DEFAULT);
        gs_eparam_t *image = gs_effect_get_param_by_name(e, "image");
        gs_effect_set_texture(image, s->texture);

        gs_matrix_push();
        gs_matrix_translate3f(x_off, 0.0f, 0.0f);
        while (gs_effect_loop(e, "Draw"))
            gs_draw_sprite(s->texture, 0, w, h);
        gs_matrix_pop();
    }
    LeaveCriticalSection(&s->mutex);
    UNUSED_PARAMETER(effect);
}

static uint32_t spotify_lyrics_get_width(void *data)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data; uint32_t w; EnterCriticalSection(&s->mutex); w=s->width; LeaveCriticalSection(&s->mutex); return w;
}
static uint32_t spotify_lyrics_get_height(void *data)
{
    struct spotify_lyrics_source *s = (struct spotify_lyrics_source *)data; uint32_t h; EnterCriticalSection(&s->mutex); h=s->height; LeaveCriticalSection(&s->mutex); return h;
}

extern "C" struct obs_source_info spotify_lyrics_source_info = {
    .id = "spotify_lyrics_source",
    .type = OBS_SOURCE_TYPE_INPUT,
    .output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
    .get_name = spotify_lyrics_get_name,
    .create = spotify_lyrics_create,
    .destroy = spotify_lyrics_destroy,
    .get_width = spotify_lyrics_get_width,
    .get_height = spotify_lyrics_get_height,
    .get_defaults = spotify_lyrics_defaults,
    .get_properties = spotify_lyrics_properties,
    .update = spotify_lyrics_update,
    .video_tick = spotify_lyrics_tick,
    .video_render = spotify_lyrics_render,
};











