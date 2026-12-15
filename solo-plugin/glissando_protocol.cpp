//=========================================================================
// Name:            glissando_protocol.cpp
// Purpose:         Glissando as a Solo protocol plugin (Solo's plugin ABI v1,
//                  solo_abi/solo/protocol_plugin.h): keyboard chat, CQ and
//                  group broadcasts, and pings, sung as Glissando melodies and
//                  wire compatible with the Glissando app's chat.
//
// How Solo's model maps onto Glissando's, which has no connections:
//
// - A session is a conversation with one station. connect() opens it at
//   once, with nothing sent; each line written becomes a chat message to the
//   peer, acknowledged and retried by the app's protocol, and each message
//   from the peer is read back as a line. tx_bytes() counts bytes the peer
//   acknowledged. disconnect() waits for what is outstanding, then closes.
// - Called: a message addressed to us is a call. Watched by Solo's
//   dispatcher, probe_idle() reports it, and activate_from_idle() opens the
//   session with its sender and lets the acknowledgement go. Until then a
//   frame that would be answered is held back, so nothing is acknowledged
//   for a session Solo never starts.
// - Broadcast: the Chat tab's payloads (CQ <CALL> [<GRID>][: <TEXT>],
//   #<GROUP> <CALL> [<GRID>]: <TEXT>) go out as Glissando broadcasts, their
//   text and grid square carried the way the app carries them; broadcasts
//   heard come back in the same grammar.
// - Ping is the app's ping. Its result must come within 60 s
//   (SOLO_PING_MAX_S), which a ping and its answer take at Allegro or faster.
// - No file transfer (SOLO_PROTO_CAP_NO_FILE_TRANSFER): at 1 to 11 bit/s
//   files are hopeless.
//
// Licence: LGPL-2.1, since it includes the app's chat layer.
//=========================================================================

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <new>
#include <string>
#include <vector>

#include "FrameCodec.h"
#include "GlissandoStation.h"
#include "glissando_icon_png.h"
#include "solo/protocol_plugin.h"

using GlissandoSolo::ChatEvent;
using GlissandoSolo::PingEvent;
using GlissandoSolo::Station;

namespace
{

constexpr const char* NAME = "glissando";
#ifndef GLISSANDO_PLUGIN_VERSION
#define GLISSANDO_PLUGIN_VERSION "0.0.0"
#endif
constexpr const char* VERSION = GLISSANDO_PLUGIN_VERSION;

// A line left unfinished (no CR or LF) goes out once nothing more has been
// written to it for this long.
constexpr uint64_t LINE_IDLE_MS = 1500;

// What the ping contract allows, less a margin for the host's tick.
constexpr uint64_t PING_LIMIT_MS = (SOLO_PING_MAX_S - 2) * 1000ULL;

constexpr size_t MAX_TEXT = (size_t)TextMessaging::MAX_MESSAGE_TEXT_BYTES;

// The app's icon (the glissando sign in the console's porthole, with Queen
// Arachnia), embedded at build time and wrapped in an SVG, as icon_svg asks.
std::string iconSvg()
{
    static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string b64;
    b64.reserve((kGlissandoIconPngSize + 2) / 3 * 4);
    for (size_t i = 0; i < kGlissandoIconPngSize; i += 3)
    {
        const size_t left = kGlissandoIconPngSize - i;
        const uint32_t v = (uint32_t)kGlissandoIconPng[i] << 16 |
                           (left > 1 ? (uint32_t)kGlissandoIconPng[i + 1] << 8 : 0) |
                           (left > 2 ? (uint32_t)kGlissandoIconPng[i + 2] : 0);
        b64 += B64[(v >> 18) & 63];
        b64 += B64[(v >> 12) & 63];
        b64 += left > 1 ? B64[(v >> 6) & 63] : '=';
        b64 += left > 2 ? B64[v & 63] : '=';
    }
    return "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 128 128\" width=\"128\" height=\"128\">"
           "<image width=\"128\" height=\"128\" href=\"data:image/png;base64," + b64 + "\"/></svg>";
}

const std::string ICON_SVG = iconSvg();

const char* OPTIONS_SCHEMA =
    "[{\"key\":\"gear\",\"type\":\"enum\",\"values\":[\"auto\",\"1\",\"2\",\"3\",\"4\",\"5\"],"
    "\"default\":\"auto\",\"description\":\"Tempo: auto follows the path, 1 Adagio .. 4 Presto, 5 Presto duet\"},"
    "{\"key\":\"scale\",\"type\":\"enum\",\"values\":[\"pentatonic\",\"wholetone\",\"diminished\",\"diabolus\"],"
    "\"default\":\"pentatonic\",\"description\":\"The scale we sing in; every scale is heard\"},"
    "{\"key\":\"tuning_offset_hz\",\"type\":\"number\",\"default\":\"0\",\"description\":\"Audio tuning offset\"},"
    "{\"key\":\"chords\",\"type\":\"bool\",\"default\":\"1\",\"description\":\"Open and close each keying with a chord\"},"
    "{\"key\":\"listen_all_gears\",\"type\":\"bool\",\"default\":\"1\","
    "\"description\":\"Listen at every tempo (off: our own only, less CPU)\"},"
    "{\"key\":\"grid\",\"type\":\"string\",\"default\":\"\",\"description\":\"Grid square sent as a locator\"}]";

struct HeardBroadcast
{
    std::string call;
    std::string group;      // "" when the payload names it
    std::string payload;    // the Chat tab's grammar
    std::string submode;
    bool hasSnr = false;
    double snr = 0.0;
};

std::string upper(std::string s)
{
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

std::string trim(const std::string& s)
{
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool isGrid(const std::string& s)
{
    if (s.size() != 4 && s.size() != 6) return false;
    const std::string u = upper(s);
    if (u[0] < 'A' || u[0] > 'R' || u[1] < 'A' || u[1] > 'R') return false;
    if (!std::isdigit((unsigned char)u[2]) || !std::isdigit((unsigned char)u[3])) return false;
    return s.size() == 4 || (u[4] >= 'A' && u[4] <= 'X' && u[5] >= 'A' && u[5] <= 'X');
}

std::string modeName(int gear)
{
    return "glissando-g" + std::to_string(gear);
}

// 0 for auto, 1..5, or -1 if it is not one of ours.
int gearOfMode(const char* mode)
{
    if (mode == nullptr || mode[0] == '\0' || std::strcmp(mode, "robust") == 0) return 0;
    const std::string m(mode);
    if (m == "glissando-auto") return 0;
    if (m.size() == 12 && m.compare(0, 11, "glissando-g") == 0 && m[11] >= '1' && m[11] <= '5') return m[11] - '0';
    return -1;
}

// A Chat tab payload: CQ <CALL> [<GRID>][: <TEXT>], BEACON ..., or
// #<GROUP> <CALL> [<GRID>]: <TEXT>. Anything else is sent as it is.
struct Parsed
{
    std::string kind;   // "cq", "beacon", "chat", or "raw"
    std::string group;
    std::string grid;
    std::string text;
};

Parsed parsePayload(const std::string& raw)
{
    Parsed p;
    const std::string line = trim(raw);
    std::string head = line;
    std::string text;
    const size_t colon = line.find(": ");
    if (colon != std::string::npos)
    {
        head = line.substr(0, colon);
        text = trim(line.substr(colon + 2));
    }
    else if (!line.empty() && line.back() == ':')
    {
        head = line.substr(0, line.size() - 1);
    }
    std::vector<std::string> words;
    for (size_t at = 0; at < head.size();)
    {
        const size_t sp = head.find(' ', at);
        const std::string w = head.substr(at, sp == std::string::npos ? std::string::npos : sp - at);
        if (!w.empty()) words.push_back(w);
        if (sp == std::string::npos) break;
        at = sp + 1;
    }
    const bool shaped = words.size() == 2 || (words.size() == 3 && isGrid(words[2]));
    if (shaped && (words[0] == "CQ" || words[0] == "BEACON"))
    {
        p.kind = words[0] == "CQ" ? "cq" : "beacon";
        p.group = words[0];
    }
    else if (shaped && words[0].size() > 1 && words[0][0] == '#' && colon != std::string::npos)
    {
        p.kind = "chat";
        p.group = upper(words[0].substr(1));
    }
    else
    {
        p.kind = "raw";
        p.text = line;
        return p;
    }
    if (words.size() == 3) p.grid = upper(words[2].substr(0, 4));
    p.text = text;
    return p;
}

// What a Glissando station sees: the text alone, since its own header
// says who sent it.
std::string airText(const Parsed& p)
{
    if (p.kind == "cq") return p.text.empty() ? "CQ" : "CQ " + p.text;
    if (p.kind == "beacon") return p.text.empty() ? "BEACON" : "BEACON " + p.text;
    if (p.kind == "chat" && p.group != "ALL") return "#" + p.group + " " + p.text;
    return p.text;
}

// And back: a Glissando broadcast in the Chat tab's grammar.
std::string chatPayload(const std::string& call, const std::string& grid, const std::string& airText,
                        std::string& groupOut)
{
    const std::string who = call + (grid.empty() ? "" : " " + grid);
    const std::string t = trim(airText);
    auto word = [&t](const char* w) {
        const size_t n = std::strlen(w);
        return t.size() >= n && upper(t.substr(0, n)) == w && (t.size() == n || t[n] == ' ');
    };
    if (word("CQ"))
    {
        groupOut = "CQ";
        const std::string rest = trim(t.substr(2));
        return "CQ " + who + (rest.empty() ? "" : ": " + rest);
    }
    if (word("BEACON"))
    {
        groupOut = "BEACON";
        const std::string rest = trim(t.substr(6));
        return "BEACON " + who + (rest.empty() ? "" : ": " + rest);
    }
    if (t.size() > 2 && t[0] == '#')
    {
        const size_t sp = t.find(' ');
        std::string g = upper(t.substr(1, sp == std::string::npos ? std::string::npos : sp - 1));
        bool ok = !g.empty() && g.size() <= 6;
        for (char c : g) ok = ok && std::isalnum((unsigned char)c);
        if (ok)
        {
            groupOut = g;
            return "#" + g + " " + who + ": " + (sp == std::string::npos ? "" : trim(t.substr(sp + 1)));
        }
    }
    groupOut = "ALL";
    return "#ALL " + who + ": " + t;
}

struct Plugin
{
    explicit Plugin(const SoloProtocolHost* h)
    {
        if (h != nullptr) host = *h;
    }

    SoloProtocolHost host{};
    Station station;
    std::string myCall;

    int state = SOLO_PROTO_STATE_IDLE;
    bool listening = false;
    std::string peer;
    std::deque<std::string> events;

    // Session bytes: written and not yet a message, in flight as messages,
    // acknowledged, and received.
    std::string line;
    uint64_t lineAtMs = 0;
    std::map<int64_t, size_t> inFlight;
    int64_t txBytes = 0;
    int64_t rxBytes = 0;
    std::string rxBuf;

    // A call heard while watching: who, and whether it was a ping.
    std::string callFrom;
    bool callIsPing = false;
    bool answeringPing = false;     // activated to answer one

    // Broadcast.
    std::map<std::string, int> groups;
    int nextKey = 1;
    std::map<int64_t, int64_t> burstOfMessage;
    std::deque<int64_t> sent;
    int64_t nextBurst = 1;
    std::deque<HeardBroadcast> heard;

    // Ping.
    bool pinging = false;
    uint64_t pingDeadlineMs = 0;
    std::string pingPeer;
    std::deque<SoloProtocolPingResult> pingResults;

    std::deque<GlissandoSolo::HeardFrame> frames;
    bool probing = false;  // fed by probe_idle(), not step()
    std::vector<double> probeRx;  // the last probe's samples
    bool probeUnplayed = false;   // and no step has followed it yet

    void log(int level, const std::string& msg)
    {
        if (host.log != nullptr) host.log(host.ctx, level, msg.c_str());
    }

    int bandwidthHz() const
    {
        const auto s = station.settings();
        return (int)std::lround(Glissando::signalWidthHz(s.scale, station.transmitGear()));
    }

    bool inSession() const
    {
        return state == SOLO_PROTO_STATE_CONNECTING || state == SOLO_PROTO_STATE_CONNECTED ||
               state == SOLO_PROTO_STATE_DISCONNECTING;
    }

    size_t inFlightBytes() const
    {
        size_t n = 0;
        for (const auto& m : inFlight) n += m.second;
        return n;
    }

    void openSession(const std::string& with, bool weCalled)
    {
        state = SOLO_PROTO_STATE_CONNECTED;
        peer = with;
        line.clear();
        inFlight.clear();
        txBytes = rxBytes = 0;
        rxBuf.clear();
        char ev[96];
        std::snprintf(ev, sizeof ev, "CONNECTED %s %s %d", peer.c_str(), myCall.c_str(), bandwidthHz());
        events.push_back(ev);
        log(SOLO_LOG_INFO, std::string("session with ") + peer + (weCalled ? " (we called)" : " (called us)"));
    }

    void endSession(const char* reason)
    {
        state = SOLO_PROTO_STATE_CLOSED;
        line.clear();
        inFlight.clear();
        events.push_back(std::string("DISCONNECTED ") + reason);
    }

    // A line for the peer, cut to what one message carries.
    void queueLine(const std::string& text, size_t bytes)
    {
        std::string rest = text;
        size_t owed = bytes;
        while (!rest.empty())
        {
            const std::string part = rest.substr(0, MAX_TEXT);
            rest = rest.size() > MAX_TEXT ? rest.substr(MAX_TEXT) : std::string();
            const size_t partBytes = rest.empty() ? owed : part.size();
            owed -= partBytes;
            std::string err;
            const int64_t id = station.sendMessage(part, peer, 0, err);
            if (id == 0)
            {
                log(SOLO_LOG_WARNING, "message not sent: " + err);
                txBytes += (int64_t)partBytes;  // nothing will acknowledge it; don't hold the session on it
                continue;
            }
            inFlight[id] = partBytes;
        }
    }

    // Complete lines of `line` go out; an unfinished one after LINE_IDLE_MS.
    void flushLines(bool force)
    {
        for (;;)
        {
            const size_t eol = line.find_first_of("\r\n");
            if (eol == std::string::npos) break;
            size_t end = eol + 1;
            if (line[eol] == '\r' && end < line.size() && line[end] == '\n') end++;
            const std::string text = line.substr(0, eol);
            line.erase(0, end);
            if (trim(text).empty())
                txBytes += (int64_t)end;
            else
                queueLine(text, end);
        }
        if (!line.empty() && (force || station.nowMs() - lineAtMs >= LINE_IDLE_MS))
        {
            const std::string text = line;
            line.clear();
            if (trim(text).empty())
                txBytes += (int64_t)text.size();
            else
                queueLine(text, text.size());
        }
    }

    // After each tick: what the station heard and what became of ours.
    void process()
    {
        for (const ChatEvent& ev : station.takeChatEvents()) onChat(ev);
        for (const PingEvent& ev : station.takePingEvents()) onPing(ev);
        for (auto& f : station.takeHeardFrames())
        {
            char line[160];
            std::snprintf(line, sizeof line, "decoded a G%d frame, voice %d: %.1f dB, %+.1f Hz (%s, %lld samples in)",
                          f.gear, f.voice, f.snrDb, f.offsetHz, probing ? "watching" : "selected",
                          (long long)station.samplesFed());
            log(SOLO_LOG_DEBUG, line);
            if (frames.size() >= 32) frames.pop_front();
            frames.push_back(f);
        }

        if (pinging && station.nowMs() >= pingDeadlineMs)
        {
            station.cancelPing();
            pushPing(SOLO_PING_NO_ANSWER, pingPeer);
        }
        if (state == SOLO_PROTO_STATE_CONNECTED) flushLines(false);
        if (state == SOLO_PROTO_STATE_DISCONNECTING)
        {
            flushLines(true);
            if (inFlight.empty() && !station.busy()) endSession("LOCAL");
        }
        if (answeringPing && !station.busy())
        {
            answeringPing = false;
            state = SOLO_PROTO_STATE_IDLE;  // the radio goes back to the host
        }
    }

    void onChat(const ChatEvent& ev)
    {
        switch (ev.kind)
        {
        case ChatEvent::Kind::Received:
            if (ev.broadcast)
            {
                HeardBroadcast hb;
                hb.call = ev.from;
                hb.payload = chatPayload(ev.from, station.stationLocator(ev.from), ev.text, hb.group);
                hb.submode = modeName(ev.gear != 0 ? ev.gear : station.transmitGear());
                hb.hasSnr = true;
                hb.snr = ev.snr;
                if (heard.size() >= 64) heard.pop_front();
                heard.push_back(hb);
                return;
            }
            if (state == SOLO_PROTO_STATE_LISTEN && listening)
            {
                openSession(ev.from, false);  // called while we are the protocol in use
            }
            if (inSession() && TextMessaging::FrameCodec::normalizeCallsign(ev.from) ==
                                   TextMessaging::FrameCodec::normalizeCallsign(peer))
            {
                rxBuf += ev.text + "\r";
                rxBytes += (int64_t)ev.text.size() + 1;
            }
            else
            {
                log(SOLO_LOG_INFO, "message from " + ev.from + " outside the session: " + ev.text);
            }
            return;
        case ChatEvent::Kind::Delivered:
        case ChatEvent::Kind::Failed:
        {
            if (auto b = burstOfMessage.find(ev.id); b != burstOfMessage.end())
            {
                sent.push_back(b->second);
                burstOfMessage.erase(b);
                return;
            }
            auto it = inFlight.find(ev.id);
            if (it == inFlight.end()) return;
            if (ev.kind == ChatEvent::Kind::Delivered)
            {
                txBytes += (int64_t)it->second;
            }
            else
            {
                // The bytes are gone either way; the session reports it.
                txBytes += (int64_t)it->second;
                events.push_back("DELIVERY_FAILED " + std::to_string(it->second));
                log(SOLO_LOG_WARNING, "a message to " + peer + " was not acknowledged");
            }
            inFlight.erase(it);
            return;
        }
        }
    }

    void pushPing(int outcome, const std::string& who, const PingEvent* ev = nullptr)
    {
        SoloProtocolPingResult r{};
        r.struct_size = sizeof r;
        r.outcome = outcome;
        std::snprintf(r.peer, sizeof r.peer, "%s", who.c_str());
        r.tries = outcome == SOLO_PING_HEARD ? 0 : 1;
        if (ev != nullptr)
        {
            r.has_snr_here = 1;
            r.snr_here_db = ev->snrHereDb;
            r.has_offset = 1;
            r.offset_hz = ev->offsetHz;
            if (ev->hasSnrThere)
            {
                r.has_snr_there = 1;
                r.snr_there_db = ev->snrThereDb;
            }
        }
        pingResults.push_back(r);
        if (outcome != SOLO_PING_HEARD)
        {
            pinging = false;
            pingPeer.clear();
        }
    }

    void onPing(const PingEvent& ev)
    {
        switch (ev.kind)
        {
        case PingEvent::Kind::Answered:
            if (pinging) pushPing(SOLO_PING_ANSWERED, pingPeer, &ev);
            break;
        case PingEvent::Kind::NoAnswer:
            if (pinging) pushPing(SOLO_PING_NO_ANSWER, pingPeer);
            break;
        case PingEvent::Kind::Heard:
            pushPing(SOLO_PING_HEARD, ev.peer, &ev);
            break;
        }
    }
};

Plugin* P(void* state)
{
    return *static_cast<Plugin**>(state);
}

const Plugin* P(const void* state)
{
    return *static_cast<Plugin* const*>(state);
}

size_t copyOut(const std::string& s, char* out, size_t cap)
{
    if (out == nullptr || cap == 0) return 0;
    const size_t n = std::min(s.size(), cap - 1);
    std::memcpy(out, s.data(), n);
    out[n] = '\0';
    return n;
}

// --- Broadcast ---

int bcastOpenGroup(void* state, const char* group, const char*)
{
    Plugin* p = P(state);
    std::string g = upper(group != nullptr ? group : "");
    if (!g.empty() && g[0] == '#') g.erase(0, 1);
    if (g.empty()) return -1;
    auto it = p->groups.find(g);
    if (it != p->groups.end()) return it->second;
    const int key = p->nextKey++;
    p->groups[g] = key;
    return key;
}

void bcastCloseGroup(void* state, int key)
{
    Plugin* p = P(state);
    for (auto it = p->groups.begin(); it != p->groups.end(); ++it)
    {
        if (it->second == key)
        {
            p->groups.erase(it);
            return;
        }
    }
}

size_t bcastCapacity(const void*, const char* mode)
{
    return gearOfMode(mode) < 0 ? 0 : MAX_TEXT;
}

int64_t bcastSubmit(void* state, int key, const char* mode, const uint8_t* const* frames, const size_t* lens,
                    size_t n, int)
{
    Plugin* p = P(state);
    const int gear = gearOfMode(mode);
    if (gear < 0 || n == 0) return -1;
    std::string groupOfKey;
    for (const auto& g : p->groups)
    {
        if (g.second == key) groupOfKey = g.first;
    }
    const int64_t burst = p->nextBurst++;
    int queued = 0;
    for (size_t i = 0; i < n; i++)
    {
        Parsed parsed = parsePayload(std::string(reinterpret_cast<const char*>(frames[i]), lens[i]));
        if (parsed.kind == "raw" && !groupOfKey.empty() && groupOfKey != "ALL" && groupOfKey != "CQ")
        {
            parsed.kind = "chat";
            parsed.group = groupOfKey;
        }
        if (!parsed.grid.empty()) p->station.setLocator(parsed.grid);
        const std::string text = airText(parsed).substr(0, MAX_TEXT);
        if (trim(text).empty()) continue;
        std::string err;
        const int64_t id = p->station.sendMessage(text, std::string(), gear, err);
        if (id == 0)
        {
            p->log(SOLO_LOG_WARNING, "broadcast not sent: " + err);
            continue;
        }
        p->burstOfMessage[id] = burst;
        queued++;
    }
    if (queued == 0) return -1;
    // One burst ID for the lot: reported sent with the last of them.
    int seen = 0;
    for (auto it = p->burstOfMessage.begin(); it != p->burstOfMessage.end();)
    {
        if (it->second == burst && ++seen < queued)
            it = p->burstOfMessage.erase(it);
        else
            ++it;
    }
    return burst;
}

size_t bcastTakeSent(void* state, int64_t* ids, size_t cap)
{
    Plugin* p = P(state);
    size_t n = 0;
    while (n < cap && !p->sent.empty())
    {
        ids[n++] = p->sent.front();
        p->sent.pop_front();
    }
    return n;
}

int bcastTakeHeard(void* state, SoloProtocolHeardBurst* out)
{
    Plugin* p = P(state);
    if (p->heard.empty() || out == nullptr) return 0;
    const HeardBroadcast hb = p->heard.front();
    if (out->frame_data_out == nullptr || out->frame_lens_out == nullptr || out->frame_lens_cap == 0 ||
        out->frame_data_cap < hb.payload.size())
    {
        return 0;
    }
    p->heard.pop_front();
    auto g = p->groups.find(hb.group);
    out->has_key = g != p->groups.end() ? 1 : 0;
    out->key = g != p->groups.end() ? g->second : 0;
    std::snprintf(out->call, sizeof out->call, "%s", hb.call.c_str());
    std::snprintf(out->submode, sizeof out->submode, "%s", hb.submode.c_str());
    out->n_cw = 1;
    out->lost = 0;
    out->has_snr = hb.hasSnr ? 1 : 0;
    out->snr_db = hb.snr;
    std::memcpy(out->frame_data_out, hb.payload.data(), hb.payload.size());
    out->frame_lens_out[0] = hb.payload.size();
    out->n_frames = 1;
    return 1;
}

void bcastSetAccess(void*, int, double)
{
    // The chat protocol has its own channel access: carrier sense on what the
    // receiver hears, turnarounds and jitter, as the app.
}

const SoloProtocolBroadcastVTable BROADCAST = {
    bcastOpenGroup, bcastCloseGroup, bcastCapacity, bcastSubmit, bcastTakeSent, bcastTakeHeard, bcastSetAccess,
};

// --- Ping ---

int pingSend(void* state, const char* call, int)
{
    Plugin* p = P(state);
    if (p->pinging || p->inSession() || p->station.transmitting()) return SOLO_PING_ERR_BUSY;
    const std::string to = TextMessaging::FrameCodec::normalizeCallsign(call != nullptr ? call : "");
    if (to.empty()) return SOLO_PING_ERR_CALL;
    std::string err;
    if (!p->station.sendPing(to, err))
    {
        p->log(SOLO_LOG_WARNING, "ping not sent: " + err);
        return SOLO_PING_ERR_BUSY;
    }
    p->pinging = true;
    p->pingPeer = to;
    p->pingDeadlineMs = p->station.nowMs() + PING_LIMIT_MS;
    return SOLO_PING_OK;
}

int pingTakeResult(void* state, SoloProtocolPingResult* out)
{
    Plugin* p = P(state);
    if (p->pingResults.empty() || out == nullptr) return 0;
    SoloProtocolPingResult r = p->pingResults.front();
    p->pingResults.pop_front();
    // Write no field that ends past the host's struct.
    const uint32_t hostSize = out->struct_size != 0 ? out->struct_size : (uint32_t)sizeof r;
    r.struct_size = hostSize;
    std::memcpy(out, &r, std::min<size_t>(hostSize, sizeof r));
    return 1;
}

void pingSetAnswer(void* state, int on)
{
    P(state)->station.setAnswerPings(on != 0);
}

const SoloProtocolPingVTable PING = {
    (uint32_t)sizeof(SoloProtocolPingVTable), pingSend, pingTakeResult, pingSetAnswer,
};

// --- The protocol ---

size_t stateSize()
{
    return sizeof(Plugin*);
}

int init(void* state, size_t bytes, const SoloProtocolHost* host)
{
    if (state == nullptr || bytes < sizeof(Plugin*)) return -1;
    Plugin* p = new (std::nothrow) Plugin(host);
    if (p == nullptr) return -1;
    *static_cast<Plugin**>(state) = p;
    return 0;
}

void destroy(void* state)
{
    if (state == nullptr) return;
    delete P(state);
    *static_cast<Plugin**>(state) = nullptr;
}

void resetIdleProbe(void* state)
{
    Plugin* p = P(state);
    p->station.dropHeld();
    p->callFrom.clear();
}

void setCallFrom(Plugin* p, const char* call)
{
    if (call == nullptr || call[0] == '\0') return;
    const std::string c(call);
    if (c == p->myCall) return;
    if (p->station.setCallsign(c))
        p->myCall = p->station.callsign();
    else
        p->log(SOLO_LOG_WARNING, "callsign " + c + " cannot be sent in Glissando");
}

void probeIdle(void* state, const double* rx, size_t n, const char* myCall, const char* const*, size_t,
               SoloProtocolProbeResult* out)
{
    Plugin* p = P(state);
    if (out != nullptr) *out = SoloProtocolProbeResult{};
    setCallFrom(p, myCall);
    // What was held for a call the host did not take is stale by now.
    p->station.dropHeld();
    p->callFrom.clear();
    p->station.setHoldAddressed(true);
    p->probing = true;
    p->station.feed(rx, n, false);
    p->process();
    // The step that may follow in this tick (see step()) knows itself by these samples.
    if (rx != nullptr) p->probeRx.assign(rx, rx + n);
    p->probeUnplayed = rx != nullptr;

    for (const auto& f : p->station.takeHeardChatFrames())
    {
        if (out == nullptr) continue;
        const bool call = f.toUs && (f.type == TextMessaging::FrameType::Message ||
                                     f.type == TextMessaging::FrameType::Ping);
        if (out->crc_verified && (out->addressed_to_me || !call)) continue;
        out->crc_verified = 1;
        std::snprintf(out->peer_call, sizeof out->peer_call, "%s", f.from.c_str());
        if (call)
        {
            out->addressed_to_me = 1;
            p->callFrom = f.from;
            p->callIsPing = f.type == TextMessaging::FrameType::Ping;
        }
    }
}

void activateFromIdle(void* state, const double*, size_t)
{
    // The station has been listening all along, so the replay has nothing new.
    Plugin* p = P(state);
    p->station.setHoldAddressed(false);
    p->station.setAutoReply(true);
    const std::string from = p->callFrom;
    const bool ping = p->callIsPing;
    p->callFrom.clear();
    if (from.empty())
    {
        p->station.releaseHeld();
        p->process();
        return;
    }
    if (ping)
    {
        p->state = SOLO_PROTO_STATE_LISTEN;
        p->answeringPing = true;
    }
    else
    {
        p->openSession(from, false);
    }
    p->station.releaseHeld();
    p->process();
}

void step(void* state, const double* rx, size_t n, double* tx)
{
    Plugin* p = P(state);
    const bool followsProbe = p->probeUnplayed && rx != nullptr && n == p->probeRx.size() &&
                              std::equal(rx, rx + n, p->probeRx.begin());
    p->probeUnplayed = false;
    if (followsProbe)
    {
        // The broadcast owner on an idle station: Solo probes it and then steps it in the same tick, with the same
        // samples. They have been heard once already, and the station is still only watching: no answers to calls
        // go out, but its own broadcasts may.
        p->station.serviceTransmit();
        p->process();
        p->station.takeTransmit(tx, n);
        return;
    }
    p->station.setHoldAddressed(false);
    p->station.releaseHeld();
    p->probing = false;
    p->station.feed(rx, n, true);
    p->process();
    p->station.takeTransmit(tx, n);
}

void setCall(void* state, const char* call, const char* const*, size_t)
{
    setCallFrom(P(state), call);
}

void listen(void* state, int on)
{
    Plugin* p = P(state);
    p->listening = on != 0;
    if (!p->inSession()) p->state = on ? SOLO_PROTO_STATE_LISTEN : SOLO_PROTO_STATE_IDLE;
    p->station.setAutoReply(on != 0 || p->inSession());
}

void connect(void* state, const char* peer, int, int)
{
    Plugin* p = P(state);
    const std::string to = TextMessaging::FrameCodec::normalizeCallsign(peer != nullptr ? peer : "");
    if (to.empty() || p->myCall.empty())
    {
        p->events.push_back(to.empty() ? "DISCONNECTED BAD_CALLSIGN" : "DISCONNECTED NO_CALLSIGN");
        p->state = SOLO_PROTO_STATE_CLOSED;
        return;
    }
    if (p->pinging)
    {
        p->station.cancelPing();
        p->pushPing(SOLO_PING_ABORTED, p->pingPeer);
    }
    p->station.setAutoReply(true);
    p->openSession(to, true);
}

void disconnect(void* state)
{
    Plugin* p = P(state);
    if (p->state == SOLO_PROTO_STATE_CONNECTED) p->state = SOLO_PROTO_STATE_DISCONNECTING;
}

void abortSession(void* state)
{
    Plugin* p = P(state);
    p->station.abort();
    if (p->pinging) p->pushPing(SOLO_PING_ABORTED, p->pingPeer);
    p->answeringPing = false;
    if (p->inSession())
        p->endSession("ABORTED");
    else
        p->state = p->listening ? SOLO_PROTO_STATE_LISTEN : SOLO_PROTO_STATE_IDLE;
}

void write(void* state, const uint8_t* data, size_t len)
{
    Plugin* p = P(state);
    if (p->state != SOLO_PROTO_STATE_CONNECTED || data == nullptr || len == 0) return;
    p->line.append(reinterpret_cast<const char*>(data), len);
    p->lineAtMs = p->station.nowMs();
}

size_t read(void* state, uint8_t* out, size_t cap)
{
    Plugin* p = P(state);
    const size_t n = std::min(cap, p->rxBuf.size());
    if (n == 0 || out == nullptr) return 0;
    std::memcpy(out, p->rxBuf.data(), n);
    p->rxBuf.erase(0, n);
    return n;
}

int sessionState(const void* state)
{
    return P(state)->state;
}

const char* peerOf(const void* state)
{
    return P(state)->peer.c_str();
}

const char* txSubmode(const void* state)
{
    static thread_local std::string mode;
    mode = modeName(P(state)->station.transmitGear());
    return mode.c_str();
}

int channelBusy(const void* state)
{
    return P(state)->station.channelBusy() ? 1 : 0;
}

int64_t bufferedBytes(const void* state)
{
    const Plugin* p = P(state);
    return (int64_t)(p->line.size() + p->inFlightBytes());
}

int64_t txBytes(const void* state)
{
    return P(state)->txBytes;
}

int64_t rxBytes(const void* state)
{
    return P(state)->rxBytes;
}

size_t takeEvent(void* state, char* out, size_t cap)
{
    Plugin* p = P(state);
    if (p->events.empty()) return 0;
    const size_t n = copyOut(p->events.front(), out, cap);
    p->events.pop_front();
    return n;
}

int sessionSnr(const void* state, double* snr)
{
    double v = 0.0;
    if (!P(state)->station.lastSnr(v) || snr == nullptr) return 0;
    *snr = v;
    return 1;
}

int takeRxBurst(void* state, SoloProtocolBurstInfo* out)
{
    Plugin* p = P(state);
    if (p->frames.empty() || out == nullptr) return 0;
    const GlissandoSolo::HeardFrame f = p->frames.front();
    p->frames.pop_front();
    std::snprintf(out->mode, sizeof out->mode, "%s", modeName(f.gear).c_str());
    out->n_cw = 1;
    out->decoded = 1;
    out->failed = 0;
    out->lost = 0;
    out->has_snr = 1;
    out->snr_db = f.snrDb;
    out->cfo_hz = f.offsetHz;
    // The tone wheel: the melody decoded, one note per symbol.
    out->tone_rows = 0;
    out->tone_cols = 0;
    const size_t cells = (size_t)Glissando::SYMBOLS_PER_FRAME * Glissando::NOTES;
    if (out->tone_shares_out != nullptr && out->tone_shares_cap >= cells)
    {
        std::fill(out->tone_shares_out, out->tone_shares_out + cells, 0.0);
        for (int s = 0; s < Glissando::SYMBOLS_PER_FRAME; s++)
        {
            out->tone_shares_out[(size_t)s * Glissando::NOTES + (size_t)f.melody[(size_t)s]] = 1.0;
        }
        out->tone_rows = (size_t)Glissando::SYMBOLS_PER_FRAME;
        out->tone_cols = (size_t)Glissando::NOTES;
    }
    out->eq_syms_count = 0;
    return 1;
}

size_t listModes(const void*, int, char* out, size_t cap)
{
    std::string modes = "glissando-auto";
    for (int g = Glissando::MIN_GEAR; g <= Glissando::MAX_GEAR; g++) modes += "\n" + modeName(g);
    return copyOut(modes, out, cap);
}

bool truthy(const std::string& v)
{
    return v == "1" || v == "true" || v == "on" || v == "yes";
}

int setOption(void* state, const char* key, const char* value)
{
    Plugin* p = P(state);
    const std::string k = key != nullptr ? key : "";
    const std::string v = value != nullptr ? value : "";
    Station::Settings s = p->station.settings();
    if (k == "gear")
    {
        if (v == "auto" || v == "0")
        {
            s.autoGear = true;
        }
        else
        {
            const int g = std::atoi(v.c_str());
            if (g < Glissando::MIN_GEAR || g > Glissando::MAX_GEAR) return -1;
            s.gear = g;
            s.autoGear = false;
        }
    }
    else if (k == "scale")
    {
        if (!Glissando::scaleFromName(v, s.scale)) return -1;
    }
    else if (k == "tuning_offset_hz")
    {
        s.tuningOffsetHz = std::atof(v.c_str());
    }
    else if (k == "chords")
    {
        s.chords = truthy(v);
    }
    else if (k == "listen_all_gears")
    {
        s.listenAllGears = truthy(v);
    }
    else if (k == "grid")
    {
        p->station.setLocator(v);
        return 0;
    }
    else if (k == "sync_rx")
    {
        p->station.setSyncReceive(truthy(v));
        return 0;
    }
    else if (k == "chat" || k == "idle_nak")
    {
        return 0;  // nothing to pace or to say: accepted, and no different
    }
    else if (k == "farewell")
    {
        return 0;  // nothing is owed to a peer after an abort
    }
    else
    {
        // listen_cap among them: Glissando is about 560 Hz wide whatever it
        // is told, so it cannot be held to a 500 Hz session.
        return -1;
    }
    p->station.setSettings(s);
    return 0;
}

size_t getOption(const void* state, const char* key, char* out, size_t cap)
{
    const Plugin* p = P(state);
    const std::string k = key != nullptr ? key : "";
    const Station::Settings s = p->station.settings();
    if (k == "broadcast_default_mode") return copyOut("glissando-auto", out, cap);
    if (k == "gear") return copyOut(s.autoGear ? "auto" : std::to_string(s.gear), out, cap);
    if (k == "scale") return copyOut(Glissando::scaleName(s.scale), out, cap);
    if (k == "farewell") return copyOut("0", out, cap);
    return 0;
}

SoloProtocolVTable makeVTable()
{
    SoloProtocolVTable vt{};
    vt.abi_version = SOLO_PROTOCOL_ABI_VERSION;
    vt.struct_size = (uint32_t)sizeof(SoloProtocolVTable);
    vt.protocol_name = NAME;
    vt.display_name = "Glissando";
    vt.version = VERSION;
    vt.license = "LGPL-2.1-only";
    vt.description = "Glissando: weak-signal keyboard chat sung as melodic chirps; chats with the Glissando app";
    vt.icon_svg = ICON_SVG.c_str();
    vt.capabilities = SOLO_PROTO_CAP_ARQ | SOLO_PROTO_CAP_BROADCAST | SOLO_PROTO_CAP_CHAT |
                      SOLO_PROTO_CAP_IDLE_PROBE | SOLO_PROTO_CAP_CONSTELLATION | SOLO_PROTO_CAP_PING |
                      SOLO_PROTO_CAP_NO_FILE_TRANSFER;
    vt.options_schema_json = OPTIONS_SCHEMA;
    vt.state_size = stateSize;
    vt.init = init;
    vt.destroy = destroy;
    vt.reset_idle_probe = resetIdleProbe;
    vt.probe_idle = probeIdle;
    vt.activate_from_idle = activateFromIdle;
    vt.step = step;
    vt.set_call = setCall;
    vt.listen = listen;
    vt.connect = connect;
    vt.disconnect = disconnect;
    vt.abort = abortSession;
    vt.write = write;
    vt.read = read;
    vt.session_state = sessionState;
    vt.peer = peerOf;
    vt.tx_submode = txSubmode;
    vt.channel_busy = channelBusy;
    vt.buffered_bytes = bufferedBytes;
    vt.tx_bytes = txBytes;
    vt.rx_bytes = rxBytes;
    vt.take_event = takeEvent;
    vt.session_snr = sessionSnr;
    vt.take_rx_burst = takeRxBurst;
    vt.take_rx_preview = nullptr;
    vt.list_modes = listModes;
    vt.set_option = setOption;
    vt.get_option = getOption;
    vt.broadcast = &BROADCAST;
    vt.take_tx_chunk = nullptr;
    vt.ping = &PING;
    return vt;
}

const SoloProtocolVTable VTABLE = makeVTable();

} // namespace

extern "C" SOLO_PLUGIN_EXPORT const SoloProtocolVTable* solo_protocol_register(uint32_t hostAbiVersion)
{
    if (hostAbiVersion != SOLO_PROTOCOL_ABI_VERSION) return nullptr;
    return &VTABLE;
}
