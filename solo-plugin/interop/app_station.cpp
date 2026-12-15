// app_station: the Glissando app's own chat stack, headless, on a Solo
// host's pipe audio. It runs the app's TextMessagingModem,
// TextMessagingTransport, transmit queue and TextMessagingSession unchanged,
// wired the way MainFrame wires them (startTextMessaging_(),
// applyGlissandoToModem_()), with the console's default settings. Only the
// sound card, the radio and the windows are replaced: audio comes from and
// goes to two named pipes, raw float32 mono at 8 kHz, which is what
// solo-host --audio-io pipe:IN,OUT reads and writes. So a plugin heard and
// answered here is heard and answered by the app.
//
//   app_station --call K2XYZ --grid FN20 --rx SOLO_OUT --tx SOLO_IN [--db FILE]
//               [--gear N] [--manual] [--snr DB]
//
// Commands, one per line on standard input:
//   cq TEXT            a broadcast (the app's chat with no destination)
//   msg CALL TEXT      a message, acknowledged
//   ping CALL
//   gear N             the gear chosen by hand (1-5)
//   auto on|off        automatic shifting
//   snr DB|off         white noise on both directions, SNR in 2500 Hz for
//                      the -6 dBFS signal both ends send
//   rxmute DELAY DUR   silence what we hear for DUR s, starting DELAY s on
//   txmute DELAY DUR   silence what we send likewise
//   arm rx|tx DELAY DUR  the same, DELAY s after the next signal starts:
//                      the next one heard (rx), or our next keying (tx).
//                      For knocking one frame out of a keying.
//   quit
//
// Everything the chat window would show is printed, one line per event.

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <random>
#include <signal.h>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "pipeline/TextMessagingModem.h"
#include "pipeline/TextMessagingTransport.h"
#include "pipeline/TextMessagingTxQueue.h"
#include "text_messaging/TextMessagingSession.h"
#include "util/logging/ulog.h"

namespace
{

using Clock = std::chrono::steady_clock;
const Clock::time_point START = Clock::now();

double secondsNow() { return std::chrono::duration<double>(Clock::now() - START).count(); }

std::mutex printMutex;

void say(const char* format, ...)
{
    std::lock_guard<std::mutex> lock(printMutex);
    std::printf("[%7.2f] ", secondsNow());
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::printf("\n");
    std::fflush(stdout);
}

bool verbose = false;

const char* statusName(TextMessaging::MessageStatus s)
{
    using S = TextMessaging::MessageStatus;
    switch (s)
    {
        case S::Queued: return "queued";
        case S::Transmitting: return "transmitting";
        case S::AwaitingAck: return "awaiting-ack";
        case S::Retrying: return "retrying";
        case S::Acknowledged: return "acknowledged";
        case S::Failed: return "failed";
        case S::Sent: return "sent";
        case S::Received: return "received";
        case S::NotSent: return "not-sent";
        case S::Aborted: return "aborted";
    }
    return "?";
}

class Printer : public TextMessaging::ITextMessagingObserver
{
public:
    void onMessageAdded(const TextMessaging::TextMessage& m) override { print("added", m); }
    void onMessageUpdated(const TextMessaging::TextMessage& m) override { print("updated", m); }
    void onStationsChanged() override {}

private:
    static void print(const char* what, const TextMessaging::TextMessage& m)
    {
        const bool system = m.kind == TextMessaging::MessageKind::System;
        say("MSG %s #%lld %s %s from=%s to=%s status=%s snr=%.1f frag=%d/%d text=\"%s\"", what, (long long)m.id,
            system ? "system" : "chat",
            m.direction == TextMessaging::MessageDirection::Sent ? "sent" : "received", m.originCallsign.c_str(),
            m.broadcast ? "(all)" : m.destCallsign.c_str(), statusName(m.status), m.snr, m.fragmentsConfirmed,
            m.fragmentCount, m.text.c_str());
    }
};

struct Settings
{
    std::string call;
    std::string grid;
    int gear = 3;          // the console's default
    bool autoGear = true;  // the console's default
};

std::mutex settingsMutex;
Settings settings;
TextMessaging::AirTiming appliedTiming;
bool timingApplied = false;

// MainFrame::applyGlissandoToModem_(true), with the defaults of
// FreeDVConfiguration.cpp for everything the console would have set.
std::mutex applyMutex;

void applyGlissandoToModem()
{
    std::lock_guard<std::mutex> applying(applyMutex);
    Settings s;
    {
        std::lock_guard<std::mutex> lock(settingsMutex);
        s = settings;
    }
    TextMessagingModem::GlissandoConfig c;
    c.enabled = true;
    c.gear = s.gear;
    c.autoGear = s.autoGear;
    c.scale = Glissando::Scale::Pentatonic;
    c.tuningOffsetHz = 0.0;
    c.listenAllGears = true;
    c.chords = true;
    c.tail = TextMessagingModem::GlissandoConfig::Tail::Cw;
    c.cwText = TextMessagingModem::cwTailText("Gliss de <MYCALL>", s.call);
    c.cwWpm = 20;
    c.cwIdMinutes = 10;
    textMessagingModem().setGlissando(c);

    TextMessaging::AirTiming timing = textMessagingModem().airTiming();
    if (!timingApplied || std::memcmp(&timing, &appliedTiming, sizeof(timing)) != 0)
    {
        TextMessaging::TextMessagingSession::instance().protocol().setAirTiming(timing);
        appliedTiming = timing;
        timingApplied = true;
        say("TIMING ack %d ms, fragment %d ms", timing.ackTimeoutMs, timing.textFragmentAirMs);
    }
}

std::atomic<bool> ptt{false};
std::atomic<bool> quitting{false};

struct Window
{
    double from = 0.0, to = 0.0;
    bool contains(double t) const { return t >= from && t < to; }
};
std::mutex channelMutex;
Window rxMute, txMute;
struct Armed
{
    bool on = false;
    double delay = 0.0, dur = 0.0;
};
Armed rxArmed, txArmed;
double noiseSigma = 0.0;  // float scale, 0 for none

double sigmaForSnr(double snrDb)
{
    // The -6 dBFS constant-envelope signal has power 0.5^2 / 2; white noise
    // of variance s^2 over 4 kHz puts s^2 * 2500 / 4000 in 2500 Hz.
    return std::sqrt(0.125 / (0.625 * std::pow(10.0, snrDb / 10.0)));
}

void commandLoop()
{
    std::string line;
    while (std::getline(std::cin, line))
    {
        std::istringstream in(line);
        std::string cmd;
        in >> cmd;
        auto rest = [&in]() {
            std::string r;
            std::getline(in, r);
            const size_t b = r.find_first_not_of(' ');
            return b == std::string::npos ? std::string() : r.substr(b);
        };
        auto& protocol = TextMessaging::TextMessagingSession::instance().protocol();
        std::string err;
        if (cmd == "cq")
        {
            const std::string text = rest();
            say("CMD cq \"%s\" -> %s %s", text.c_str(), protocol.sendMessage(text, "", err) ? "ok" : "refused",
                err.c_str());
        }
        else if (cmd == "msg")
        {
            std::string to;
            in >> to;
            const std::string text = rest();
            say("CMD msg %s \"%s\" -> %s %s", to.c_str(), text.c_str(),
                protocol.sendMessage(text, to, err) ? "ok" : "refused", err.c_str());
        }
        else if (cmd == "ping")
        {
            std::string to;
            in >> to;
            say("CMD ping %s -> %s %s", to.c_str(), protocol.sendPing(to, err) ? "ok" : "refused", err.c_str());
        }
        else if (cmd == "gear")
        {
            int g = 0;
            in >> g;
            {
                std::lock_guard<std::mutex> lock(settingsMutex);
                settings.gear = std::min(Glissando::MAX_GEAR, std::max(Glissando::MIN_GEAR, g));
            }
            applyGlissandoToModem();
            say("CMD gear %d", g);
        }
        else if (cmd == "auto")
        {
            std::string v;
            in >> v;
            {
                std::lock_guard<std::mutex> lock(settingsMutex);
                settings.autoGear = v == "on";
            }
            applyGlissandoToModem();
            say("CMD auto %s", v.c_str());
        }
        else if (cmd == "snr")
        {
            std::string v;
            in >> v;
            std::lock_guard<std::mutex> lock(channelMutex);
            noiseSigma = v == "off" ? 0.0 : sigmaForSnr(std::atof(v.c_str()));
            say("CMD snr %s", v.c_str());
        }
        else if (cmd == "rxmute" || cmd == "txmute")
        {
            double delay = 0.0, dur = 0.0;
            in >> delay >> dur;
            std::lock_guard<std::mutex> lock(channelMutex);
            Window& w = cmd == "rxmute" ? rxMute : txMute;
            w.from = secondsNow() + delay;
            w.to = w.from + dur;
            say("CMD %s %.1f..%.1f", cmd.c_str(), w.from, w.to);
        }
        else if (cmd == "arm")
        {
            std::string dir;
            double delay = 0.0, dur = 0.0;
            in >> dir >> delay >> dur;
            std::lock_guard<std::mutex> lock(channelMutex);
            Armed& a = dir == "rx" ? rxArmed : txArmed;
            a.on = true;
            a.delay = delay;
            a.dur = dur;
            say("CMD arm %s %.1f %.1f", dir.c_str(), delay, dur);
        }
        else if (cmd == "quit")
        {
            break;
        }
        else if (!cmd.empty())
        {
            say("CMD unknown: %s", line.c_str());
        }
    }
    quitting.store(true);
}

bool readAll(int fd, void* buf, size_t n)
{
    char* p = static_cast<char*>(buf);
    while (n > 0)
    {
        const ssize_t got = ::read(fd, p, n);
        if (got <= 0) return false;
        p += got;
        n -= (size_t)got;
    }
    return true;
}

bool writeAll(int fd, const void* buf, size_t n)
{
    const char* p = static_cast<const char*>(buf);
    while (n > 0)
    {
        const ssize_t put = ::write(fd, p, n);
        if (put <= 0) return false;
        p += put;
        n -= (size_t)put;
    }
    return true;
}

} // namespace

// The app's logger (backend/src/util/logging/ulog.c), to standard error.
extern "C" void ulog_log(int level, const char* file, int line, const char*, const char* message, ...)
{
    if (level < LOG_INFO && !verbose) return;
    static const char* names[] = {"TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL"};
    const char* base = std::strrchr(file, '/');
    std::lock_guard<std::mutex> lock(printMutex);
    std::fprintf(stderr, "[%7.2f] %s %s:%d ", secondsNow(), level >= 0 && level <= 5 ? names[level] : "?",
                 base != nullptr ? base + 1 : file, line);
    va_list args;
    va_start(args, message);
    std::vfprintf(stderr, message, args);
    va_end(args);
    std::fprintf(stderr, "\n");
}

int main(int argc, char** argv)
{
    std::string rxPath, txPath, dbPath = "app_station.db";
    double snrDb = NAN;
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--call") settings.call = next();
        else if (a == "--grid") settings.grid = next();
        else if (a == "--rx") rxPath = next();
        else if (a == "--tx") txPath = next();
        else if (a == "--db") dbPath = next();
        else if (a == "--gear") settings.gear = std::atoi(next().c_str());
        else if (a == "--manual") settings.autoGear = false;
        else if (a == "--snr") snrDb = std::atof(next().c_str());
        else if (a == "-v") verbose = true;
        else
        {
            std::fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    if (settings.call.empty() || rxPath.empty() || txPath.empty())
    {
        std::fprintf(stderr, "usage: app_station --call CALL [--grid GRID] --rx PIPE --tx PIPE [--db FILE] "
                             "[--gear N] [--manual] [--snr DB] [-v]\n");
        return 2;
    }
    if (!std::isnan(snrDb)) noiseSigma = sigmaForSnr(snrDb);
    signal(SIGPIPE, SIG_IGN);

    // MainFrame::startTextMessaging_().
    if (!textMessagingModem().open())
    {
        std::fprintf(stderr, "the chat modems could not be opened\n");
        return 1;
    }
    TextMessagingTransport transport(&textMessagingModem());
    transport.setPttFunction([](bool keyed) {
        if (keyed) textMessagingTxQueue().setOwnsTransmitter(true);
        ptt.store(keyed);
        if (!keyed) textMessagingTxQueue().setOwnsTransmitter(false);
        say("PTT %s", keyed ? "on" : "off");
    });
    transport.setVoiceTransmitCheck([]() { return ptt.load(); });
    transport.setTransmitAllowedCheck([]() { return true; });
    transport.setKeyingLimitFunction([]() { return 180 * 1000; });

    Printer printer;
    textMessagingModem().setFrameCallback([](const TextMessaging::Frame& frame, float snr) {
        auto& session = TextMessaging::TextMessagingSession::instance();
        session.snoop().onFrame(frame, snr, std::time(nullptr));
        say("FRAME type=0x%02x from=%s air=%u frag=%u/%u snr=%.1f", (unsigned)frame.type,
            frame.originCallsign.c_str(), (unsigned)frame.airId, (unsigned)frame.fragmentIndex + 1,
            (unsigned)frame.fragmentCount, snr);
        session.protocol().onFrameReceived(frame, snr);
    });

    std::remove(dbPath.c_str());
    auto& session = TextMessaging::TextMessagingSession::instance();
    if (!session.start(dbPath, &transport))
    {
        std::fprintf(stderr, "could not start chat: %s\n", session.lastError().c_str());
        return 1;
    }
    session.protocol().setObserver(&printer);
    session.protocol().setMyCallsign(settings.call);
    session.snoop().setMyCallsign(session.protocol().myCallsign());
    session.protocol().setMyLocator(settings.grid, !settings.grid.empty()); // applyChatSettings_()
    applyGlissandoToModem();
    say("READY %s %s, gear %d %s", settings.call.c_str(), settings.grid.c_str(), settings.gear,
        settings.autoGear ? "auto" : "manual");

    // Solo opens both its pipe ends on threads of their own, so the order
    // here cannot deadlock.
    const int rxFd = ::open(rxPath.c_str(), O_RDONLY);
    const int txFd = ::open(txPath.c_str(), O_WRONLY);
    if (rxFd < 0 || txFd < 0)
    {
        std::perror("open pipes");
        return 1;
    }
    say("AUDIO joined");

    std::thread commands(commandLoop);
    commands.detach();

    // TxRxThread: receive every block, and send from the chat queue while
    // keyed (transmitTextMessagingAudio_()), silence otherwise. Solo's output
    // runs at real time, so answering each block with one keeps ours at real
    // time too.
    constexpr int BLOCK = 256;
    std::vector<float> in(BLOCK), out(BLOCK);
    std::vector<short> shorts(BLOCK);
    std::mt19937 rng(12345);
    std::normal_distribution<double> gauss(0.0, 1.0);
    bool txInProgress = false;
    int sinceApply = 0;
    auto& queue = textMessagingTxQueue();
    while (!quitting.load())
    {
        if (!readAll(rxFd, in.data(), BLOCK * sizeof(float))) break;
        const double now = secondsNow();
        double sigma;
        Window rm, tm;
        {
            std::lock_guard<std::mutex> lock(channelMutex);
            sigma = noiseSigma;
            rm = rxMute;
            tm = txMute;
        }

        // A radio hears nothing of the band while it transmits.
        const bool keyed = ptt.load();
        {
            double energy = 0.0;
            for (int i = 0; i < BLOCK; i++) energy += (double)in[i] * in[i];
            std::lock_guard<std::mutex> lock(channelMutex);
            if (rxArmed.on && !keyed && std::sqrt(energy / BLOCK) > 0.02)
            {
                rxArmed.on = false;
                rxMute.from = now + rxArmed.delay;
                rxMute.to = rxMute.from + rxArmed.dur;
                rm = rxMute;
                say("MUTE rx %.2f..%.2f", rxMute.from, rxMute.to);
            }
        }
        for (int i = 0; i < BLOCK; i++)
        {
            double v = keyed || rm.contains(now) ? 0.0 : in[i];
            if (!keyed && sigma > 0.0) v += sigma * gauss(rng);
            v = std::min(std::max(v, -1.0), 1.0);
            shorts[i] = (short)std::lround(v * 32767.0);
        }
        textMessagingModem().demodulate(shorts.data(), BLOCK);

        int got = 0;
        if (queue.ownsTransmitter() || txInProgress)
        {
            if (txInProgress && !queue.isTransmitting() && queue.isEmpty()) txInProgress = false;
            if (ptt.load())
            {
                if (!txInProgress && !queue.isEmpty())
                {
                    txInProgress = true;
                    queue.setTransmitting(true);
                }
                got = std::max(queue.read(shorts.data(), BLOCK), 0);
                if (queue.isEmpty())
                {
                    txInProgress = false;
                    queue.setTransmitting(false);
                }
            }
        }
        if (got > 0)
        {
            std::lock_guard<std::mutex> lock(channelMutex);
            if (txArmed.on)
            {
                txArmed.on = false;
                txMute.from = now + txArmed.delay;
                txMute.to = txMute.from + txArmed.dur;
                tm = txMute;
                say("MUTE tx %.2f..%.2f", txMute.from, txMute.to);
            }
        }
        for (int i = 0; i < BLOCK; i++)
        {
            double v = i < got && !tm.contains(now) ? shorts[i] / 32768.0 : 0.0;
            if (sigma > 0.0) v += sigma * gauss(rng);
            out[i] = (float)std::min(std::max(v, -1.0), 1.0);
        }
        if (!writeAll(txFd, out.data(), BLOCK * sizeof(float))) break;

        if (++sinceApply >= 8) // about 250 ms, as the console polls
        {
            sinceApply = 0;
            applyGlissandoToModem();
            // The console's visi-scope feed: one line per frame, its tempo.
            for (const auto& h : textMessagingModem().takeGlissandoHeard())
                say("HEARD G%d voice %d snr %.1f dB", h.gear, h.voice, h.snrDb);
            for (const auto& t : textMessagingModem().takeGlissandoSent())
                say("SENT G%d voice %d", t.gear, t.voice);
        }
    }

    say("STOP");
    session.stop();
    textMessagingModem().close();
    ::close(rxFd);
    ::close(txFd);
    return 0;
}
