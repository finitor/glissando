//=========================================================================
// Name:            GlissandoStation.h
// Purpose:         A Glissando chat station with no user interface: the
//                  modem (modem/), the link layer that cuts chat frames into
//                  77 bit segments (GlissandoLink.h) and the app's chat
//                  protocol (TextMessagingProtocol), driven by 10 ms ticks of
//                  8 kHz audio. The Solo plugin (glissando_protocol.cpp) puts
//                  Solo's interface on it.
//
// On the air it is the Glissando app's chat, unchanged: the same frames,
// acknowledgements, retries, pings and locators, so it talks to the app.
// What it leaves out is the console's: the visi-scope, the map, the CW tail
// and the codec2 fallback.
//
// Time is counted in samples fed, not read from a clock, so a station runs
// the same in real time and in a simulation run faster than it.
//
// Everything is called from one thread, the one that ticks it. The
// receiver searches on a thread of its own; what it decodes waits in a
// queue for the next tick.
//=========================================================================

#ifndef GLISSANDO_SOLO__GLISSANDO_STATION_H
#define GLISSANDO_SOLO__GLISSANDO_STATION_H

#include <cstdint>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "AnswerTempo.h"
#include "GlissandoLink.h"
#include "GlissandoModem.h"
#include "GlissandoReceiver.h"
#include "HeardStationList.h"
#include "MessageStore.h"
#include "PartialCopies.h"
#include "TextMessagingProtocol.h"

namespace GlissandoSolo
{

constexpr int SAMPLE_RATE_HZ = Glissando::SAMPLE_RATE_HZ;

// Peak level of what the station transmits, of full scale. Glissando is
// constant envelope, so this is its level too: -6 dBFS, as the app sends.
constexpr double TX_PEAK = 0.5;

// A chat line the station heard or sent, as the protocol reports it.
struct ChatEvent
{
    enum class Kind
    {
        Received,       // a message to us or a broadcast, whole or in part
        Delivered,      // one of ours was acknowledged, or sent where none is expected
        Failed,         // one of ours went unacknowledged after its retries, or was dropped
    } kind = Kind::Received;
    int64_t id = 0;             // the message store's ID
    std::string from;           // the sender, for Received
    std::string to;             // empty for a broadcast
    bool broadcast = false;
    std::string text;
    float snr = 0.0f;
    int gear = 0;               // Received: the tempo its sender's text last came in
    bool update = false;        // Received: more of a message already reported
};

// A ping's outcome, ours or one we were sent.
struct PingEvent
{
    enum class Kind
    {
        Answered,
        NoAnswer,
        Heard,          // a station pinged us, and we are answering
    } kind = Kind::Answered;
    std::string peer;
    bool hasSnrThere = false;
    double snrThereDb = 0.0;    // how it heard us
    double snrHereDb = 0.0;     // how we heard it
    double offsetHz = 0.0;      // its signal against our tuning
};

// One Glissando frame decoded, for the burst log and the tone wheel.
struct HeardFrame
{
    int gear = 0;
    Glissando::Scale scale = Glissando::Scale::Pentatonic;
    int voice = 0;
    double snrDb = 0.0;
    double offsetHz = 0.0;
    std::array<int, Glissando::SYMBOLS_PER_FRAME> melody{};
};

// A chat frame heard, before the protocol acts on it: who it is from and
// whether it is for us, for a listener deciding whether to answer.
struct HeardChatFrame
{
    TextMessaging::FrameType type = TextMessaging::FrameType::Message;
    std::string from;
    bool toUs = false;
    bool broadcast = false;
};

class Station : private TextMessaging::ITextMessagingTransport, private TextMessaging::ITextMessagingObserver
{
public:
    struct Settings
    {
        int gear = 3;                   // the tempo we send at, 1 to 5
        bool autoGear = true;           // follow recommendGear() of the last frame heard
        Glissando::Scale scale = Glissando::Scale::Pentatonic;
        double tuningOffsetHz = 0.0;
        bool listenAllGears = true;
        bool listenAllScales = true;
        bool chords = true;             // open each keying with the E4+D5 chord, close with the scale's
    };

    Station();
    ~Station() override;

    Station(const Station&) = delete;
    Station& operator=(const Station&) = delete;

    void setSettings(const Settings& settings);
    Settings settings() const { return settings_; }

    // Our callsign, as the air alphabet takes it; false if it cannot be sent.
    bool setCallsign(const std::string& callsign);
    std::string callsign() const { return call_; }

    // Our grid square, sent as a locator frame (the app's rules: to each
    // station we message once a contact, and in a duet's spare voice).
    void setLocator(const std::string& locator);

    // Acknowledgements and pongs go out by themselves, as in the app. Off,
    // the station hears everything and answers nothing.
    void setAutoReply(bool on);
    // Pings only: answer them (the default) or not.
    void setAnswerPings(bool on) { answerPings_ = on; }

    // One tick of received audio, full scale +-1. canTransmit says whether
    // the caller will take transmit audio now (takeTransmit()); while it is
    // false, whatever is due to go out waits.
    void feed(const double* rx, size_t n, bool canTransmit);

    // The next n samples of transmit audio, zero when nothing is on the air.
    void takeTransmit(double* tx, size_t n);
    bool transmitting() const { return txPos_ < tx_.size(); }

    // Decode synchronously: each tick waits for the searches due on it.
    // Slow, but what a simulation run faster than real time needs.
    void setSyncReceive(bool on) { syncReceive_ = on; }

    // Chat. An empty destination broadcasts. Returns the message store ID,
    // or 0 with errorOut set. gear 0 sends at the tempo set now.
    int64_t sendMessage(const std::string& text, const std::string& destination, int gear,
                        std::string& errorOut);
    bool sendPing(const std::string& destination, std::string& errorOut);
    void cancelPing();
    // Stops everything of ours: what is on the air and everything waiting.
    void abort();

    // Whether anything of ours is waiting for its turn, on the air, or
    // waiting for an answer.
    bool busy() const;
    bool channelBusy() const;

    std::vector<ChatEvent> takeChatEvents();
    std::vector<PingEvent> takePingEvents();
    std::vector<HeardFrame> takeHeardFrames();
    std::vector<HeardChatFrame> takeHeardChatFrames();

    // While on, a message or ping addressed to us is heard (it shows in
    // takeHeardChatFrames()) but not acted on: no acknowledgement or pong
    // is queued and no text reported, until releaseHeld() hands it to the
    // protocol. For a listener that may or may not be chosen to answer.
    void setHoldAddressed(bool on) { holdAddressed_ = on; }

    // A keying the protocol asked for while feed() could not transmit goes
    // out now, if it still wants to.
    void serviceTransmit();
    void releaseHeld();
    void dropHeld() { held_.clear(); }

    // A station's grid square, as last heard from it, or empty.
    std::string stationLocator(const std::string& callsign) const { return protocol_->stationLocator(callsign); }

    // The last frame heard: SNR in 2500 Hz, and when (samples fed).
    bool lastSnr(double& snrDb) const;
    // The tempo the next keying goes at.
    int transmitGear() const;

    uint64_t nowMs() const { return (uint64_t)(samples_ * 1000 / SAMPLE_RATE_HZ); }
    long long samplesFed() const { return samples_; }

private:
    // ITextMessagingTransport
    bool transmit(const std::vector<TextMessaging::OutgoingBurst>& bursts) override;
    bool isTransmitting() const override { return transmitting(); }
    bool isChannelBusy() const override { return channelBusy(); }
    double airTimeScale(int gear) const override;

    // ITextMessagingObserver
    void onMessageAdded(const TextMessaging::TextMessage& message) override;
    void onMessageUpdated(const TextMessaging::TextMessage& message) override;
    void onStationsChanged() override {}

    struct Decoded
    {
        int gear = 0;
        Glissando::Decode decode;
    };

    void onDecode(const Glissando::StreamDecode& decode);
    void handleDecoded(const Decoded& d);
    void deliverBurst(const Glissando::LinkBurst& burst, int gear, float snr, double offsetHz);
    void dispatchFrame(const TextMessaging::Frame& frame, float snr, double offsetHz, bool toUs);

    struct Held
    {
        TextMessaging::Frame frame;
        float snr = 0.0f;
        double offsetHz = 0.0;
    };
    bool holdAddressed_ = false;
    bool transmitRefused_ = false;  // the protocol wanted to key while we could not
    std::vector<Held> held_;
    void configureReceiver();
    void updateAirTiming();
    void noteKeying(const std::vector<TextMessaging::OutgoingBurst>& bursts);
    void reportMessage(const TextMessaging::TextMessage& message, bool added);

    Settings settings_;
    std::string call_;
    bool answerPings_ = true;
    bool syncReceive_ = false;
    bool canTransmit_ = false;
    long long samples_ = 0;
    long long nextTickAt_ = 0;

    TextMessaging::MessageStore store_;
    TextMessaging::HeardStationList stations_;
    std::unique_ptr<TextMessaging::TextMessagingProtocol> protocol_;

    std::unique_ptr<Glissando::StreamingReceiver> rx_;
    std::mutex decodedMutex_;
    std::deque<Decoded> decoded_;
    std::vector<short> rxShorts_;

    Glissando::Reassembler reassembler_;
    TextMessaging::PartialCopies partialCopies_;
    TextMessaging::StationTempos stationGears_;
    std::map<std::string, int> textGearOf_;  // by callsign: the tempo of the last text burst heard
    std::map<int, std::pair<int, long long>> duetHeard_;  // stream -> (duet's gear, where its last frame began)
    std::map<int, std::pair<int, float>> streamHeard_;   // stream -> (gear, snr)
    std::map<std::string, uint64_t> working_;            // stations we sent to, and when

    bool haveReport_ = false;
    Glissando::ChannelReport report_;
    uint64_t reportAtMs_ = 0;
    int advisedGear_ = 0;
    double lastOffsetHz_ = 0.0;

    std::vector<double> tx_;
    size_t txPos_ = 0;
    bool wasTransmitting_ = false;

    std::string pingPeer_;                               // the station our ping is waiting on
    int64_t pingId_ = 0;                                 // its line in the message store
    int64_t lastAddedId_ = 0;                            // the last message of ours stored
    std::map<int64_t, std::string> reported_;           // received message ID -> text reported
    std::vector<ChatEvent> chatEvents_;
    std::vector<PingEvent> pingEvents_;
    std::vector<HeardFrame> heardFrames_;
    std::vector<HeardChatFrame> heardChat_;
};

} // namespace GlissandoSolo

#endif // GLISSANDO_SOLO__GLISSANDO_STATION_H
