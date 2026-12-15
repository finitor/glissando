// Two Glissando plugins joined by simulated air, each loaded as Solo loads a
// protocol plugin: dlopen, solo_protocol_register, a zeroed state buffer of
// state_size() bytes, 80 samples (10 ms) of 8 kHz audio a tick, step() for
// the protocol in use and probe_idle() for one only watched. The air adds a
// little white noise and nothing else.
//
// Usage: glissando_plugin_loopback <path to libglissando_protocol>

#include <dlfcn.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "solo/protocol_plugin.h"

namespace
{

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s: %s\n", ok ? "pass" : "FAIL", what);
    if (!ok) failures++;
}

void hostLog(void*, int level, const char* msg)
{
    if (level >= SOLO_LOG_WARNING) std::printf("  [plugin] %s\n", msg);
}

constexpr size_t TICK = 80;
constexpr int TICKS_PER_S = 100;

struct Instance
{
    const SoloProtocolVTable* vt = nullptr;
    std::vector<unsigned char> state;
    bool watched = false;   // probe_idle() instead of step()
    bool owner = false;     // and then step() with the same samples, as an idle station's broadcast owner
    std::vector<double> tx = std::vector<double>(TICK, 0.0);
    std::vector<std::string> events;
    std::string rx;

    Instance(const SoloProtocolVTable* v, const char* call)
        : vt(v), state(v->state_size(), 0)
    {
        static SoloProtocolHost host{nullptr, nullptr, nullptr, hostLog};
        vt->init(state.data(), state.size(), &host);
        vt->set_call(state.data(), call, nullptr, 0);
        vt->set_option(state.data(), "sync_rx", "1");
        vt->set_option(state.data(), "gear", "4");
        vt->set_option(state.data(), "listen_all_gears", "0");
        vt->listen(state.data(), 1);
    }
    ~Instance() { vt->destroy(state.data()); }

    void* s() { return state.data(); }

    // One tick; returns the probe's result when watched.
    SoloProtocolProbeResult tick(const std::vector<double>& in, const char* call)
    {
        SoloProtocolProbeResult r{};
        if (watched)
        {
            vt->probe_idle(s(), in.data(), TICK, call, nullptr, 0, &r);
            if (owner)
                vt->step(s(), in.data(), TICK, tx.data());
            else
                std::fill(tx.begin(), tx.end(), 0.0);
        }
        else
        {
            vt->step(s(), in.data(), TICK, tx.data());
        }
        char ev[128];
        while (size_t n = vt->take_event(s(), ev, sizeof ev)) events.push_back(std::string(ev, n));
        unsigned char buf[256];
        while (size_t n = vt->read(s(), buf, sizeof buf)) rx.append(reinterpret_cast<char*>(buf), n);
        return r;
    }

    bool sawEvent(const char* prefix) const
    {
        for (const auto& e : events)
            if (e.rfind(prefix, 0) == 0) return true;
        return false;
    }
};

struct Air
{
    Instance& a;
    Instance& b;
    std::mt19937 rng{1234};
    std::normal_distribution<double> noise{0.0, 0.01};
    double seconds = 0.0;
    std::function<void(const SoloProtocolProbeResult&)> onProbeB;

    Air(Instance& x, Instance& y) : a(x), b(y) {}

    // Runs until done() or the time runs out; true if done.
    bool run(double limitSeconds, const std::function<bool()>& done)
    {
        std::vector<double> toA(TICK), toB(TICK);
        const int ticks = (int)(limitSeconds * TICKS_PER_S);
        for (int i = 0; i < ticks; i++)
        {
            for (size_t k = 0; k < TICK; k++)
            {
                toA[k] = b.tx[k] + noise(rng);
                toB[k] = a.tx[k] + noise(rng);
            }
            a.tick(toA, "W1AW");
            const SoloProtocolProbeResult r = b.tick(toB, "K2XYZ");
            if (b.watched && r.crc_verified && onProbeB) onProbeB(r);
            seconds += 1.0 / TICKS_PER_S;
            if (done()) return true;
        }
        return false;
    }
};

std::string heardPayload(Instance& in)
{
    std::vector<uint8_t> data(1024);
    size_t lens[8] = {};
    SoloProtocolHeardBurst hb{};
    hb.frame_data_out = data.data();
    hb.frame_data_cap = data.size();
    hb.frame_lens_out = lens;
    hb.frame_lens_cap = 8;
    if (!in.vt->broadcast->take_heard(in.s(), &hb) || hb.n_frames == 0) return "";
    return std::string(reinterpret_cast<char*>(data.data()), lens[0]);
}

void testRegistration(const SoloProtocolVTable* vt)
{
    check(vt->abi_version == SOLO_PROTOCOL_ABI_VERSION && vt->struct_size == sizeof(SoloProtocolVTable),
          "registers ABI v1 with the full vtable");
    check(std::strcmp(vt->protocol_name, "glissando") == 0, "protocol name is glissando");
    check((vt->capabilities & SOLO_PROTO_CAP_NO_FILE_TRANSFER) != 0, "says it carries no files");
    check((vt->capabilities & SOLO_PROTO_CAP_PING) != 0 && vt->ping != nullptr, "offers ping with its table");
    check(vt->broadcast != nullptr, "offers broadcast");
    const char* icon = vt->icon_svg != nullptr ? vt->icon_svg : "";
    check(std::strncmp(icon, "<svg", 4) == 0 && std::strstr(icon, "data:image/png;base64,iVBORw0KGgo") != nullptr,
          "its icon is the app's, as a PNG in an SVG");
}

void testBroadcast(const SoloProtocolVTable* vt)
{
    Instance a(vt, "W1AW"), b(vt, "K2XYZ");
    Air air(a, b);
    const int key = vt->broadcast->open_group(a.s(), "CQ", "W1AW");
    const std::string cq = "CQ W1AW FN31: hello from glissando";
    const uint8_t* frames[] = {reinterpret_cast<const uint8_t*>(cq.data())};
    const size_t lens[] = {cq.size()};
    const int64_t id = vt->broadcast->submit(a.s(), key, "glissando-g4", frames, lens, 1, 0);
    check(id >= 0, "a CQ is accepted for broadcast");

    std::string heard;
    int64_t sentId = -1;
    const bool done = air.run(90.0, [&] {
        if (heard.empty()) heard = heardPayload(b);
        int64_t ids[4];
        if (vt->broadcast->take_sent(a.s(), ids, 4) > 0) sentId = ids[0];
        return !heard.empty() && sentId >= 0;
    });
    std::printf("  heard \"%s\" after %.1f s\n", heard.c_str(), air.seconds);
    check(done, "the CQ is heard and reported sent");
    check(sentId == id, "take_sent names the burst submitted");
    check(heard.rfind("CQ W1AW", 0) == 0 && heard.find("hello from glissando") != std::string::npos,
          "it comes back in the Chat tab's grammar, with the sender's call");
}

// Solo labels a heard broadcast with its tempo: the tempo it came in, not the
// last one heard, and a duet's even when its low voice (a frame at the
// one-voice tempo too) completes it.
void testBroadcastTempo(const SoloProtocolVTable* vt)
{
    Instance a(vt, "W1AW"), b(vt, "K2XYZ");
    vt->set_option(b.s(), "listen_all_gears", "1");
    Air air(a, b);
    const int key = vt->broadcast->open_group(a.s(), "CQ", "W1AW");
    auto send = [&](const char* mode, const std::string& cq) {
        const uint8_t* frames[] = {reinterpret_cast<const uint8_t*>(cq.data())};
        const size_t lens[] = {cq.size()};
        vt->broadcast->submit(a.s(), key, mode, frames, lens, 1, 0);
        std::vector<uint8_t> data(1024);
        size_t flens[8] = {};
        SoloProtocolHeardBurst hb{};
        hb.frame_data_out = data.data();
        hb.frame_data_cap = data.size();
        hb.frame_lens_out = flens;
        hb.frame_lens_cap = 8;
        bool heard = false;
        air.run(90.0, [&] { return heard = vt->broadcast->take_heard(b.s(), &hb) != 0 && hb.n_frames > 0; });
        air.run(3.0, [] { return false; });
        std::printf("  heard %s as %s\n", cq.c_str(), heard ? hb.submode : "nothing");
        return heard ? std::string(hb.submode) : std::string();
    };
    check(send("glissando-g3", "CQ W1AW: at allegro") == "glissando-g3", "a G3 CQ is labelled G3");
    check(send("glissando-g5", "CQ W1AW: in a duet") == "glissando-g5", "a G5 duet after it is labelled G5");
}

void testSession(const SoloProtocolVTable* vt)
{
    Instance a(vt, "W1AW"), b(vt, "K2XYZ");
    Air air(a, b);
    vt->connect(a.s(), "K2XYZ", 0, 1);
    check(vt->session_state(a.s()) == SOLO_PROTO_STATE_CONNECTED, "connect() opens the conversation at once");
    const std::string line = "good morning\r";
    vt->write(a.s(), reinterpret_cast<const uint8_t*>(line.data()), line.size());

    bool ok = air.run(120.0, [&] { return b.rx.find("good morning") != std::string::npos && vt->tx_bytes(a.s()) >= (int64_t)line.size(); });
    std::printf("  delivered after %.1f s\n", air.seconds);
    double snrB = 0.0;
    if (vt->session_snr(b.s(), &snrB)) std::printf("  K2XYZ (selected) heard W1AW at %.1f dB\n", snrB);
    check(ok, "the line arrives and is acknowledged");
    check(b.sawEvent("CONNECTED W1AW K2XYZ"), "the called station reports the session, caller first");
    check(vt->buffered_bytes(a.s()) == 0, "nothing left buffered once acknowledged");

    const std::string reply = "gm, 559 here\r";
    vt->write(b.s(), reinterpret_cast<const uint8_t*>(reply.data()), reply.size());
    ok = air.run(120.0, [&] { return a.rx.find("gm, 559 here") != std::string::npos; });
    check(ok, "the reply comes back");

    vt->disconnect(a.s());
    ok = air.run(30.0, [&] { return vt->session_state(a.s()) == SOLO_PROTO_STATE_CLOSED; });
    check(ok && a.sawEvent("DISCONNECTED"), "disconnect() closes once nothing is outstanding");
}

void testCalledWhileWatched(const SoloProtocolVTable* vt)
{
    Instance a(vt, "W1AW"), b(vt, "K2XYZ");
    b.watched = true;
    Air air(a, b);
    bool morphed = false;
    air.onProbeB = [&](const SoloProtocolProbeResult& r) {
        if (!r.addressed_to_me || morphed) return;
        // What ProtocolDispatcher does: activate, then step.
        vt->activate_from_idle(b.s(), nullptr, 0);
        b.watched = false;
        morphed = true;
        check(std::strcmp(r.peer_call, "W1AW") == 0, "the probe names the caller");
    };
    vt->connect(a.s(), "K2XYZ", 0, 1);
    const std::string line = "are you there\r";
    vt->write(a.s(), reinterpret_cast<const uint8_t*>(line.data()), line.size());
    const bool ok = air.run(120.0, [&] {
        return b.rx.find("are you there") != std::string::npos && vt->tx_bytes(a.s()) >= (int64_t)line.size();
    });
    std::printf("  called and acknowledged after %.1f s\n", air.seconds);
    double snrB = 0.0;
    if (vt->session_snr(b.s(), &snrB)) std::printf("  K2XYZ (watching) heard W1AW at %.1f dB\n", snrB);
    check(morphed, "a message to a watching station is reported as a call");
    check(ok, "after activation the message is read and acknowledged");
}

void testHeldWhenNotTaken(const SoloProtocolVTable* vt)
{
    // Watched and never activated (Auto-Accept off): nothing goes back.
    Instance a(vt, "W1AW"), b(vt, "K2XYZ");
    b.watched = true;
    Air air(a, b);
    bool keyed = false;
    vt->connect(a.s(), "K2XYZ", 0, 1);
    const std::string line = "anyone\r";
    vt->write(a.s(), reinterpret_cast<const uint8_t*>(line.data()), line.size());
    air.run(45.0, [&] {
        for (double v : b.tx) keyed = keyed || v != 0.0;
        return false;
    });
    check(!keyed && vt->tx_bytes(a.s()) == 0, "a station not taken does not acknowledge");
}

// On an idle station Solo probes the broadcast owner and then steps it, in the same tick with the same samples: each
// sample must be heard once, calls must still wait to be taken, and the owner's own broadcasts must go out.
void testBroadcastOwner(const SoloProtocolVTable* vt)
{
    Instance a(vt, "W1AW"), b(vt, "K2XYZ");
    b.watched = b.owner = true;
    Air air(a, b);

    const int key = vt->broadcast->open_group(a.s(), "CQ", "W1AW");
    const std::string cq = "CQ W1AW: owner test";
    const uint8_t* frames[] = {reinterpret_cast<const uint8_t*>(cq.data())};
    const size_t lens[] = {cq.size()};
    vt->broadcast->submit(a.s(), key, "glissando-g4", frames, lens, 1, 0);
    std::string heard;
    air.run(60.0, [&] {
        if (heard.empty()) heard = heardPayload(b);
        return !heard.empty();
    });
    SoloProtocolBurstInfo info{};
    std::vector<double> shares(2048);
    info.tone_shares_out = shares.data();
    info.tone_shares_cap = shares.size();
    const bool burst = vt->take_rx_burst(b.s(), &info) != 0;
    std::printf("  the owner heard \"%s\" as %s at %.1f dB, %+.1f Hz\n", heard.c_str(), info.mode, info.snr_db, info.cfo_hz);
    check(heard.find("owner test") != std::string::npos, "the broadcast owner hears a CQ");
    check(burst && std::strcmp(info.mode, "glissando-g4") == 0 && info.snr_db > -4.0,
          "at the tempo it was sent, at full strength: each sample heard once");

    const int bkey = vt->broadcast->open_group(b.s(), "CQ", "K2XYZ");
    const std::string bcq = "CQ K2XYZ: from the owner";
    const uint8_t* bframes[] = {reinterpret_cast<const uint8_t*>(bcq.data())};
    const size_t blens[] = {bcq.size()};
    vt->broadcast->submit(b.s(), bkey, "glissando-g4", bframes, blens, 1, 0);
    std::string back;
    air.run(60.0, [&] {
        if (back.empty()) back = heardPayload(a);
        return !back.empty();
    });
    check(back.find("from the owner") != std::string::npos, "the owner's own CQ goes out");

    bool keyed = false;
    vt->connect(a.s(), "K2XYZ", 0, 1);
    const std::string line = "anyone\r";
    vt->write(a.s(), reinterpret_cast<const uint8_t*>(line.data()), line.size());
    air.run(45.0, [&] {
        for (double v : b.tx) keyed = keyed || v != 0.0;
        return false;
    });
    check(!keyed && vt->tx_bytes(a.s()) == 0, "the owner does not acknowledge a call it was not given");
}

void testPing(const SoloProtocolVTable* vt)
{
    Instance a(vt, "W1AW"), b(vt, "K2XYZ");
    Air air(a, b);
    check(vt->ping->send(a.s(), "K2XYZ", 1) == SOLO_PING_OK, "a ping is accepted");
    check(vt->ping->send(a.s(), "K2XYZ", 1) == SOLO_PING_ERR_BUSY, "a second ping waits for the first");
    SoloProtocolPingResult r{};
    r.struct_size = sizeof r;
    SoloProtocolPingResult heard{};
    heard.struct_size = sizeof heard;
    bool got = false, bHeard = false;
    const bool ok = air.run((double)SOLO_PING_MAX_S, [&] {
        if (!bHeard && vt->ping->take_result(b.s(), &heard)) bHeard = heard.outcome == SOLO_PING_HEARD;
        if (!got && vt->ping->take_result(a.s(), &r)) got = true;
        return got;
    });
    std::printf("  answered after %.1f s: here %.1f dB, there %.1f dB\n", air.seconds, r.snr_here_db, r.snr_there_db);
    check(ok && r.outcome == SOLO_PING_ANSWERED, "the ping is answered within SOLO_PING_MAX_S");
    check(r.has_snr_here && r.has_snr_there, "it reports the SNR both ways");
    check(bHeard && std::strcmp(heard.peer, "W1AW") == 0, "the pinged station reports who pinged it");
}

void testFileTransferFlag(const SoloProtocolVTable* vt)
{
    char modes[256];
    const size_t n = vt->list_modes(nullptr, 2, modes, sizeof modes);
    check(n > 0 && std::strstr(modes, "glissando-g4") != nullptr, "lists its tempos as modes");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s <libglissando_protocol>\n", argv[0]);
        return 2;
    }
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr)
    {
        std::fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }
    auto reg = reinterpret_cast<SoloProtocolRegisterFn>(dlsym(lib, SOLO_PROTOCOL_PLUGIN_ENTRY));
    if (reg == nullptr)
    {
        std::fprintf(stderr, "no %s\n", SOLO_PROTOCOL_PLUGIN_ENTRY);
        return 1;
    }
    check(reg(SOLO_PROTOCOL_ABI_VERSION + 1) == nullptr, "refuses another ABI version");
    const SoloProtocolVTable* vt = reg(SOLO_PROTOCOL_ABI_VERSION);
    if (vt == nullptr) return 1;

    testRegistration(vt);
    testFileTransferFlag(vt);
    testBroadcast(vt);
    testBroadcastTempo(vt);
    testSession(vt);
    testCalledWhileWatched(vt);
    testHeldWhenNotTaken(vt);
    testBroadcastOwner(vt);
    testPing(vt);

    std::printf("%s (%d failure%s)\n", failures == 0 ? "PASS" : "FAIL", failures, failures == 1 ? "" : "s");
    return failures == 0 ? 0 : 1;
}
