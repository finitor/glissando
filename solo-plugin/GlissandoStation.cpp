//=========================================================================
// Name:            GlissandoStation.cpp
// Purpose:         See GlissandoStation.h. The modem side follows the
//                  Glissando path of app/src/pipeline/TextMessagingModem.cpp,
//                  without its codec2 modes and console feeds.
//=========================================================================

#include "GlissandoStation.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

#include "FrameCodec.h"
#include "GlissandoChord.h"

namespace GlissandoSolo
{

using namespace TextMessaging;

namespace
{

// As the app: how long a frame heard steers our tempo, the allowance for a
// search to finish once its audio is in, and for an opening chord to be
// heard once it has ended.
constexpr uint64_t REPORT_LIFETIME_MS = 15 * 60 * 1000;
constexpr double SEARCH_SECONDS = 1.0;
constexpr double CHORD_HEARD_SECONDS = 1.0;

// A station we sent to in the last quarter hour is one we expect to hear
// from; the few most recent are worth a guess each (known bits).
constexpr uint64_t WORKING_MS = 15 * 60 * 1000;
constexpr size_t WORKING_GUESSES = 3;

// The protocol's timers are checked this often.
constexpr long long TICK_SAMPLES = SAMPLE_RATE_HZ / 10;

// Carrier sense: a frame ended this recently.
constexpr long long BUSY_HOLD_SAMPLES = (long long)CHANNEL_BUSY_HOLD_MILLISECONDS * SAMPLE_RATE_HZ / 1000;

float decodeSnr(uint8_t encoded)
{
    return (float)(int8_t)encoded / 2.0f;
}

// The app's payload check for list decoding (couldBeChatSegment).
bool couldBeChatSegment(const Glissando::Payload& payload)
{
    if (!Glissando::isLinkSegment(payload, SIGNALLING_FRAME_BYTES, TEXT_FRAME_BYTES)) return false;
    const Glissando::Segment segment = Glissando::readSegment(payload);
    if (segment.index == Glissando::FILLER_SEGMENT_INDEX)
    {
        bool carries = false;
        for (uint8_t byte : segment.bytes) carries = carries || byte != 0;
        return !carries || FrameCodec::couldBeginFrame(segment.bytes.data(), (int)segment.bytes.size(), true);
    }
    if (segment.index != 0) return true;
    return FrameCodec::couldBeginFrame(segment.bytes.data(), (int)segment.bytes.size(), !segment.text);
}

bool isPingLine(const TextMessage& message)
{
    static const std::string PING = " : PING!";
    return message.kind == MessageKind::System && message.direction == MessageDirection::Sent &&
           message.text.size() >= PING.size() &&
           message.text.compare(message.text.size() - PING.size(), PING.size(), PING) == 0;
}

} // namespace

Station::Station()
    : protocol_()
    , rx_(new Glissando::StreamingReceiver())
    , reassembler_(SIGNALLING_FRAME_BYTES, TEXT_FRAME_BYTES)
    , stationGears_(REPORT_LIFETIME_MS)
{
    store_.open(":memory:");
    protocol_.reset(new TextMessagingProtocol(store_, stations_));
    protocol_->setClocks([this]() { return nowMs(); }, []() { return std::time(nullptr); });
    protocol_->setTransport(this);
    protocol_->setObserver(this);

    rx_->setDecodeCallback([this](const Glissando::StreamDecode& decode) { onDecode(decode); });
    rx_->setPayloadCheck(couldBeChatSegment);
    configureReceiver();
    rx_->start();
    updateAirTiming();
}

Station::~Station()
{
    rx_->stop();
    protocol_->setTransport(nullptr);
    protocol_->setObserver(nullptr);
}

void Station::setSettings(const Settings& settings)
{
    settings_ = settings;
    settings_.gear = std::min(std::max(settings_.gear, Glissando::MIN_GEAR), Glissando::MAX_GEAR);
    configureReceiver();
    updateAirTiming();
}

bool Station::setCallsign(const std::string& callsign)
{
    const std::string normalized = FrameCodec::normalizeCallsign(callsign);
    if (normalized.empty()) return false;
    if (normalized == call_) return true;
    call_ = normalized;
    protocol_->setMyCallsign(call_);
    return true;
}

void Station::setLocator(const std::string& locator)
{
    const std::string normalized = FrameCodec::normalizeLocator(locator);
    if (normalized == protocol_->myLocator()) return;
    protocol_->setMyLocator(normalized, !normalized.empty());
}

void Station::setAutoReply(bool on)
{
    if (protocol_->autoReplyEnabled() != on) protocol_->setAutoReplyEnabled(on);
}

void Station::configureReceiver()
{
    std::vector<int> gears;
    if (settings_.listenAllGears)
    {
        for (int gear = Glissando::MIN_GEAR; gear <= Glissando::MAX_GEAR; gear++) gears.push_back(gear);
    }
    else
    {
        gears.push_back(settings_.gear);
        const int current = transmitGear();
        if (current != settings_.gear) gears.push_back(current);
    }
    rx_->configure(gears, settings_.scale, settings_.tuningOffsetHz, settings_.listenAllScales);
}

int Station::transmitGear() const
{
    if (settings_.autoGear && haveReport_ && advisedGear_ != 0 && nowMs() - reportAtMs_ < REPORT_LIFETIME_MS)
    {
        return advisedGear_;
    }
    return settings_.gear;
}

// The app's TextMessagingModem::airTiming(), for the Glissando path.
void Station::updateAirTiming()
{
    const int gear = transmitGear();
    double slowest = 0.0;
    std::vector<int> answering = stationGears_.recentTempos(nowMs());
    answering.push_back(gear);
    for (int g : answering) slowest = std::max(slowest, Glissando::gearInfo(g).frameSeconds());

    const Glissando::GearInfo& info = Glissando::gearInfo(gear);
    auto decodeLatency = [](double frameSeconds) { return frameSeconds / 4.0 + SEARCH_SECONDS; };
    auto chordFor = [](double frameSeconds) { return frameSeconds * 4.0 / Glissando::SYMBOLS_PER_FRAME; };
    const double replyChord = std::max(Glissando::OPENING_CHORD_SECONDS, chordFor(slowest));
    const double closing = settings_.chords ? Glissando::chordSeconds(gear) : 0.0;
    protocol_->setAirTiming(AirTiming::forFrameSeconds(
        info.frameSeconds(), Glissando::SEGMENT_DATA_BYTES * info.voices, decodeLatency(info.frameSeconds()),
        slowest, decodeLatency(slowest), settings_.chords ? Glissando::OPENING_CHORD_SECONDS : 0.0, replyChord,
        closing, settings_.chords ? replyChord + CHORD_HEARD_SECONDS : 0.0));
}

double Station::airTimeScale(int gear) const
{
    auto secondsPerPayload = [](int g) {
        const Glissando::GearInfo& info = Glissando::gearInfo(g);
        return info.frameSeconds() / info.voices;
    };
    return secondsPerPayload(gear) / secondsPerPayload(transmitGear());
}

bool Station::channelBusy() const
{
    return rx_->isBusy(BUSY_HOLD_SAMPLES);
}

bool Station::busy() const
{
    return transmitting() || protocol_->pendingCount() > 0 || protocol_->ackWait() != AckWait::Nothing;
}

void Station::feed(const double* rx, size_t n, bool canTransmit)
{
    canTransmit_ = canTransmit;
    samples_ += (long long)n;

    // The receive path is not run while we are keyed, as in the app: what it
    // hears is ourselves. Afterwards it starts afresh.
    if (transmitting())
    {
        wasTransmitting_ = true;
    }
    else
    {
        if (wasTransmitting_)
        {
            wasTransmitting_ = false;
            rx_->reset();
            reassembler_.reset();
            duetHeard_.clear();
        }
        rxShorts_.resize(n);
        for (size_t i = 0; i < n; i++)
        {
            const double v = std::min(std::max(rx[i], -1.0), 1.0);
            rxShorts_[i] = (short)std::lround(v * 32767.0);
        }
        rx_->push(rxShorts_.data(), (int)n);
        if (syncReceive_) rx_->flush();
    }

    std::deque<Decoded> decoded;
    {
        std::lock_guard<std::mutex> lock(decodedMutex_);
        decoded.swap(decoded_);
    }
    for (const Decoded& d : decoded) handleDecoded(d);

    if (samples_ >= nextTickAt_)
    {
        nextTickAt_ = samples_ + TICK_SAMPLES;
        // Bursts whose last segments never came, once they cannot come.
        reassembler_.expire(rx_->samplesReceived());
        for (Glissando::LinkBurst& c : reassembler_.takeIncomplete())
        {
            auto it = streamHeard_.find(c.stream);
            if (it == streamHeard_.end()) continue;
            deliverBurst(c, it->second.first, it->second.second, lastOffsetHz_);
        }
        updateAirTiming();
        protocol_->tick();
    }
    canTransmit_ = false;
}

void Station::serviceTransmit()
{
    if (!transmitRefused_ || transmitting()) return;
    transmitRefused_ = false;
    canTransmit_ = true;
    protocol_->tick();
    canTransmit_ = false;
}

void Station::takeTransmit(double* tx, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        tx[i] = txPos_ < tx_.size() ? tx_[txPos_++] : 0.0;
    }
    if (txPos_ >= tx_.size() && !tx_.empty())
    {
        tx_.clear();
        txPos_ = 0;
    }
}

// The app's TextMessagingModem::modulate(), Glissando path: the opening
// chord, the frames, and the closing chord (no CW tail here).
bool Station::transmit(const std::vector<OutgoingBurst>& bursts)
{
    if (!canTransmit_ && !bursts.empty()) transmitRefused_ = true;
    if (!canTransmit_ || transmitting() || bursts.empty()) return false;

    Glissando::ModemSettings ms;
    ms.gear = transmitGear();
    for (const OutgoingBurst& burst : bursts)
    {
        if (burst.gear >= Glissando::MIN_GEAR && burst.gear <= Glissando::MAX_GEAR)
        {
            ms.gear = burst.gear;
            break;
        }
    }
    ms.scale = settings_.scale;
    ms.tuningOffsetHz = settings_.tuningOffsetHz;
    const Glissando::GearInfo& gear = Glissando::gearInfo(ms.gear);

    std::vector<Glissando::LinkBurst> linkBursts;
    std::vector<uint8_t> duetFiller;
    for (const OutgoingBurst& burst : bursts)
    {
        Glissando::LinkBurst lb;
        lb.text = burst.mode == BurstMode::Text;
        lb.bytes = burst.frame;
        linkBursts.push_back(lb);
        if (!burst.duetFiller.empty()) duetFiller = burst.duetFiller;
    }
    noteKeying(bursts);
    const std::vector<Glissando::Payload> payloads = Glissando::segmentBursts(linkBursts, gear.voices, duetFiller);
    if (payloads.empty()) return false;

    std::vector<double> out;
    auto append = [&out](const std::vector<float>& audio) {
        for (float s : audio) out.push_back((double)s * TX_PEAK);
    };
    if (settings_.chords) append(Glissando::openingChord(ms));
    for (size_t first = 0; first + (size_t)gear.voices <= payloads.size(); first += (size_t)gear.voices)
    {
        std::vector<Glissando::Payload> voices(payloads.begin() + (long)first,
                                               payloads.begin() + (long)first + gear.voices);
        append(Glissando::modulate(voices, ms));
    }
    if (settings_.chords) append(Glissando::chord(ms));

    tx_ = std::move(out);
    txPos_ = 0;
    return true;
}

// The guesses the receiver tries on a frame that fails to decode
// (TextMessagingModem::expectedFrames() and noteKeyingLocked()).
void Station::noteKeying(const std::vector<OutgoingBurst>& bursts)
{
    const uint64_t now = nowMs();
    for (const OutgoingBurst& burst : bursts)
    {
        const std::string station = FrameCodec::normalizeCallsign(burst.destination);
        if (!station.empty()) working_[station] = now;
    }
    std::vector<std::pair<uint64_t, std::string>> recent;
    for (auto it = working_.begin(); it != working_.end();)
    {
        if (now - it->second > WORKING_MS)
        {
            it = working_.erase(it);
            continue;
        }
        recent.push_back({it->second, it->first});
        ++it;
    }
    std::sort(recent.begin(), recent.end(), std::greater<std::pair<uint64_t, std::string>>());

    std::vector<Glissando::KnownBits> known;
    if (call_.empty()) return;
    uint8_t bytes[FrameCodec::EXPECTED_START_BYTES];
    uint8_t masks[FrameCodec::EXPECTED_START_BYTES];
    for (size_t i = 0; i < recent.size() && i < WORKING_GUESSES; i++)
    {
        FrameCodec::expectedFrameStart(call_, recent[i].second, bytes, masks);
        known.push_back(Glissando::firstSegmentKnownBits(bytes, masks, FrameCodec::EXPECTED_START_BYTES));
    }
    FrameCodec::expectedFrameStart(call_, std::string(), bytes, masks);
    known.push_back(Glissando::firstSegmentKnownBits(bytes, masks, FrameCodec::EXPECTED_START_BYTES));
    rx_->setKnownBits(known);
}

// On the receiver's thread: hand it to the next tick.
void Station::onDecode(const Glissando::StreamDecode& decode)
{
    std::lock_guard<std::mutex> lock(decodedMutex_);
    decoded_.push_back({decode.gear, decode.decode});
}

// The app's TextMessagingModem::onGlissandoDecode(), without the console's feeds.
void Station::handleDecoded(const Decoded& decoded)
{
    const Glissando::Decode& d = decoded.decode;
    const float snr = (float)d.report.snrDb;
    haveReport_ = true;
    report_ = d.report;
    reportAtMs_ = nowMs();
    advisedGear_ = Glissando::recommendGear(d.report.snrDb, d.report.dopplerHz);
    lastOffsetHz_ = d.frequencyOffsetHz;

    const Glissando::GearInfo& info = Glissando::gearInfo(decoded.gear);
    const long long duplicate = info.samplesPerSymbol();
    const int stream = info.samplesPerSymbol() * Glissando::SCALE_COUNT + (int)d.scale;
    Glissando::LinkBurst burst;
    Glissando::SegmentProgress progress;
    const bool complete = reassembler_.add(d.payload, d.startSample, duplicate, burst, &progress, stream,
                                           info.frameSamples(), info.voices);
    streamHeard_[stream] = {decoded.gear, snr};
    if (info.voices > 1) duetHeard_[stream] = {decoded.gear, d.startSample};
    reassembler_.expire(rx_->samplesReceived());
    std::vector<std::pair<Glissando::LinkBurst, std::pair<int, float>>> cut;
    for (Glissando::LinkBurst& c : reassembler_.takeIncomplete())
    {
        auto it = streamHeard_.find(c.stream);
        cut.push_back({std::move(c), it != streamHeard_.end() ? it->second : std::make_pair(decoded.gear, snr)});
    }

    if (!progress.duplicate)
    {
        HeardFrame heard;
        heard.gear = decoded.gear;
        heard.scale = d.scale;
        heard.voice = d.voice;
        heard.snrDb = d.report.snrDb;
        heard.offsetHz = d.frequencyOffsetHz;
        heard.melody = Glissando::payloadMelody(d.payload);
        if (heardFrames_.size() >= 64) heardFrames_.erase(heardFrames_.begin());
        heardFrames_.push_back(heard);
    }

    for (const auto& c : cut) deliverBurst(c.first, c.second.first, c.second.second, d.frequencyOffsetHz);
    if (complete) deliverBurst(burst, decoded.gear, snr, d.frequencyOffsetHz);
}

// The app's TextMessagingModem::deliverBurst(), then the protocol.
void Station::deliverBurst(const Glissando::LinkBurst& burst, int gear, float snr, double offsetHz)
{
    Frame frame;
    if (burst.missingSegments != 0)
    {
        // Only text is worth reading in part.
        if (!burst.text || !partialCopies_.add(burst.bytes, burst.missingSegments, nowMs(), frame)) return;
    }
    else
    {
        if (!FrameCodec::decode(burst.bytes.data(), (int)burst.bytes.size(), frame)) return;
        if (burst.text)
        {
            Frame whole;
            partialCopies_.add(burst.bytes, 0, nowMs(), whole);
        }
    }
    // Only a locator rides in a duet's spare voice.
    if (burst.filler && frame.type != FrameType::Locator) return;

    stationGears_.heard(frame.originCallsign, gear, nowMs());
    if (burst.text)
    {
        // A duet's low voice is also a frame at the one-voice tempo, and a
        // burst it completes comes with that tempo. For Solo's label it is
        // the duet's, when the high voice was heard alongside it.
        int label = gear;
        auto duet = duetHeard_.find(burst.stream);
        if (duet != duetHeard_.end() && Glissando::gearInfo(gear).voices == 1 &&
            rx_->samplesReceived() - duet->second.second < 3 * Glissando::gearInfo(duet->second.first).frameSamples())
            label = duet->second.first;
        textGearOf_[FrameCodec::normalizeCallsign(frame.originCallsign)] = label;
    }

    const bool toUs = !call_.empty() && frame.destinationCrc == FrameCodec::callsignHash(call_);
    HeardChatFrame heard;
    heard.type = frame.type;
    heard.from = frame.originCallsign;
    heard.toUs = toUs;
    heard.broadcast = frame.destinationCrc == 0;
    if (heardChat_.size() >= 64) heardChat_.erase(heardChat_.begin());
    heardChat_.push_back(heard);

    // Watching for Solo, not yet chosen: what asks for an answer waits
    // until we are (releaseHeld()), or is dropped (dropHeld()).
    if (holdAddressed_ && toUs && (frame.type == FrameType::Message || frame.type == FrameType::Ping))
    {
        held_.push_back({frame, snr, offsetHz});
        return;
    }
    dispatchFrame(frame, snr, offsetHz, toUs);
}

void Station::releaseHeld()
{
    std::vector<Held> held = std::exchange(held_, {});
    for (const Held& h : held) dispatchFrame(h.frame, h.snr, h.offsetHz, true);
}

void Station::dispatchFrame(const Frame& frame, float snr, double offsetHz, bool toUs)
{
    if (frame.type == FrameType::Ping && toUs)
    {
        if (!answerPings_) return;  // heard, and not answered
        if (protocol_->autoReplyEnabled())
        {
            PingEvent ev;
            ev.kind = PingEvent::Kind::Heard;
            ev.peer = frame.originCallsign;
            ev.snrHereDb = snr;
            ev.offsetHz = offsetHz;
            pingEvents_.push_back(ev);
        }
    }
    if (frame.type == FrameType::PingAck && toUs && !pingPeer_.empty() &&
        FrameCodec::normalizeCallsign(frame.originCallsign) == pingPeer_)
    {
        PingEvent ev;
        ev.kind = PingEvent::Kind::Answered;
        ev.peer = pingPeer_;
        ev.snrHereDb = snr;
        ev.offsetHz = offsetHz;
        if (!frame.payload.empty())
        {
            ev.hasSnrThere = true;
            ev.snrThereDb = decodeSnr(frame.payload[0]);
        }
        pingEvents_.push_back(ev);
        pingPeer_.clear();
    }
    protocol_->onFrameReceived(frame, snr);
}

int64_t Station::sendMessage(const std::string& text, const std::string& destination, int gear,
                             std::string& errorOut)
{
    // The ID comes back through onMessageAdded(), which sendMessage() calls
    // before it returns.
    lastAddedId_ = 0;
    if (!protocol_->sendMessage(text, destination, errorOut)) return 0;
    const int64_t id = lastAddedId_;
    if (id != 0 && gear >= Glissando::MIN_GEAR && gear <= Glissando::MAX_GEAR) protocol_->setMessageTempo(id, gear);
    return id;
}

bool Station::sendPing(const std::string& destination, std::string& errorOut)
{
    if (!protocol_->sendPing(destination, errorOut)) return false;
    pingPeer_ = FrameCodec::normalizeCallsign(destination);
    pingId_ = lastAddedId_;
    return true;
}

void Station::cancelPing()
{
    if (pingId_ != 0) protocol_->cancelMessage(pingId_);
    pingId_ = 0;
    pingPeer_.clear();
}

void Station::abort()
{
    protocol_->abortTransmission();
    tx_.clear();
    txPos_ = 0;
    pingId_ = 0;
    pingPeer_.clear();
}

void Station::onMessageAdded(const TextMessage& message)
{
    if (message.direction == MessageDirection::Sent) lastAddedId_ = message.id;
    reportMessage(message, true);
}

void Station::onMessageUpdated(const TextMessage& message)
{
    reportMessage(message, false);
}

void Station::reportMessage(const TextMessage& message, bool added)
{
    if (isPingLine(message))
    {
        const bool over = message.status == MessageStatus::Failed || message.status == MessageStatus::Aborted ||
                          message.status == MessageStatus::NotSent;
        if (over && message.id == pingId_ && !pingPeer_.empty())
        {
            PingEvent ev;
            ev.kind = PingEvent::Kind::NoAnswer;
            ev.peer = pingPeer_;
            pingEvents_.push_back(ev);
            pingPeer_.clear();
            pingId_ = 0;
        }
        return;
    }
    if (message.kind != MessageKind::Chat) return;

    ChatEvent ev;
    ev.id = message.id;
    ev.from = message.originCallsign;
    ev.to = message.destCallsign;
    ev.broadcast = message.broadcast;
    ev.text = message.text;
    ev.snr = message.snr;
    if (message.direction == MessageDirection::Received)
    {
        // A message shown in part is filled in as the rest arrives: report
        // each new reading of it once.
        auto it = reported_.find(message.id);
        if (it != reported_.end() && it->second == message.text) return;
        ev.kind = ChatEvent::Kind::Received;
        auto gear = textGearOf_.find(FrameCodec::normalizeCallsign(message.originCallsign));
        ev.gear = gear != textGearOf_.end() ? gear->second : 0;
        ev.update = !added && it != reported_.end();
        reported_[message.id] = message.text;
        chatEvents_.push_back(ev);
        return;
    }
    switch (message.status)
    {
    case MessageStatus::Acknowledged:
    case MessageStatus::Sent:
        ev.kind = ChatEvent::Kind::Delivered;
        break;
    case MessageStatus::Failed:
    case MessageStatus::NotSent:
    case MessageStatus::Aborted:
        ev.kind = ChatEvent::Kind::Failed;
        break;
    default:
        return;
    }
    chatEvents_.push_back(ev);
}

bool Station::lastSnr(double& snrDb) const
{
    if (!haveReport_) return false;
    snrDb = report_.snrDb;
    return true;
}

std::vector<ChatEvent> Station::takeChatEvents()
{
    return std::exchange(chatEvents_, {});
}

std::vector<PingEvent> Station::takePingEvents()
{
    return std::exchange(pingEvents_, {});
}

std::vector<HeardFrame> Station::takeHeardFrames()
{
    return std::exchange(heardFrames_, {});
}

std::vector<HeardChatFrame> Station::takeHeardChatFrames()
{
    return std::exchange(heardChat_, {});
}

} // namespace GlissandoSolo
