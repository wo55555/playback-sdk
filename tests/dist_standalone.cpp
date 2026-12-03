// Verifies dist/playback_sdk.hpp compiles and runs completely standalone without -I include.
#include "playback_sdk.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace {

struct StandaloneState {
    bool active = false;
    int32_t level = 0;
    std::string label;
    bool operator==(StandaloneState const&) const = default;
};

struct StandaloneEvent {
    uint64_t id = 0;
};

} // namespace

template <>
struct playback::sdk::Codec<StandaloneState> {
    static void write(Writer& w, StandaloneState const& v) {
        w.boolean(v.active);
        w.varint(v.level);
        w.string(v.label);
    }

    static bool read(Reader& r, StandaloneState& out) {
        out.active = r.boolean();
        out.level = static_cast<int32_t>(r.varint());
        out.label = r.string();
        return r.ok();
    }
};

template <>
struct playback::sdk::Codec<StandaloneEvent> {
    static void write(Writer& w, StandaloneEvent const& v) { w.varuint(v.id); }
    static bool read(Reader& r, StandaloneEvent& out) {
        out.id = r.varuint();
        return r.ok();
    }
};

static_assert(PLAYBACK_API_VERSION == 1u);
static_assert(sizeof(PlaybackState) == 72u);
static_assert(offsetof(PlaybackState, currentTick) == 40u);
static_assert(playback::sdk::kGlobalActorId == 0);

int main() {
    using namespace playback::sdk;

    if (available() || state().has_value() || isRecording() || isReplaying() || isCatchingUp()) {
        std::fprintf(stderr, "FAIL: unexpected Playback presence in standalone test\n");
        return 1;
    }

    State synthetic{};
    synthetic.flags = PLAYBACK_STATE_REPLAY_ACTIVE | PLAYBACK_STATE_PREVIEWING | PLAYBACK_STATE_HIDE_HUD_ACTIVE
        | PLAYBACK_STATE_HAS_TICK_ALPHA;
    synthetic.currentTick = 10;
    synthetic.tickAlpha = 0.5f;
    if (!synthetic.isReplaying() || !synthetic.isCameraPreviewing() || !synthetic.isHudHidden()
        || std::fabs(synthetic.interpolatedTick() - 10.5) > 1e-9) {
        std::fprintf(stderr, "FAIL: State helper methods failed\n");
        return 1;
    }

    Writer w;
    Codec<StandaloneState>::write(w, StandaloneState{true, -42, "standalone"});
    if (!w.ok() || w.overflowed() || w.usingHeap()) {
        std::fprintf(stderr, "FAIL: Writer SBO failed\n");
        return 1;
    }

    Reader r(w.view());
    StandaloneState decoded{};
    if (!Codec<StandaloneState>::read(r, decoded) || !r.done() || !decoded.active || decoded.level != -42
        || decoded.label != "standalone") {
        std::fprintf(stderr, "FAIL: Reader round-trip failed\n");
        return 1;
    }

    StateChannel<StandaloneState>::Options stateOpts{};
    stateOpts.onRecord = [](Record<StandaloneState> const& rec) {
        (void)rec.tick;
        (void)rec.actorRuntimeId;
        (void)rec.isCatchUp;
        (void)rec.isBaseline;
        (void)rec.channelVersion;
    };
    stateOpts.onReset = []() {};

    EventChannel<StandaloneEvent>::Options eventOpts{};
    eventOpts.onEvent = [](Record<StandaloneEvent> const& rec) { (void)rec.value.id; };
    eventOpts.onReset = []() {};

    StateChannel<StandaloneState> stateCh{"standalone:state", 1, stateOpts};
    EventChannel<StandaloneEvent> eventCh{"standalone:event", 1, eventOpts};
    registerPendingChannels();
    if (stateCh.status() != ChannelStatus::NotLoaded || eventCh.status() != ChannelStatus::NotLoaded) {
        std::fprintf(stderr, "FAIL: unexpected initial channel status\n");
        return 1;
    }

    stateCh.setOnRecord([](Record<StandaloneState> const&) {});
    stateCh.setOnReset([]() {});
    stateCh.clearRecords();
    eventCh.setOnEvent([](Record<StandaloneEvent> const&) {});
    eventCh.setOnReset([]() {});
    eventCh.clearHistory();

    if (stateCh.writeIfChanged(1, decoded) || stateCh.writeIfChanged(decoded) || eventCh.write(1, StandaloneEvent{7})
        || eventCh.write(StandaloneEvent{8})) {
        std::fprintf(stderr, "FAIL: write unexpectedly succeeded without Playback\n");
        return 1;
    }

    if (stateCh.hasAnyRecords() || stateCh.hasRecords(kGlobalActorId) || stateCh.latest(kGlobalActorId).has_value()
        || stateCh.latestGlobal().has_value() || stateCh.latestAt(kGlobalActorId, 0).has_value()
        || stateCh.latestGlobalAt(0).has_value() || stateCh.sample(kGlobalActorId, 0.0).has_value()
        || stateCh.sampleGlobal(0.0).has_value() || !stateCh.range(kGlobalActorId, 0, 10).empty()
        || stateCh.decodeErrors() != 0u || stateCh.callbackErrors() != 0u) {
        std::fprintf(stderr, "FAIL: unexpected StateChannel query state without Playback\n");
        return 1;
    }

    if (eventCh.hasAnyHistory() || eventCh.hasHistory(kGlobalActorId) || !eventCh.history(kGlobalActorId).empty()
        || !eventCh.globalHistory().empty() || eventCh.decodeErrors() != 0u || eventCh.callbackErrors() != 0u) {
        std::fprintf(stderr, "FAIL: unexpected EventChannel query state without Playback\n");
        return 1;
    }

    std::printf("playback-sdk-dist-test: OK\n");
    return 0;
}
