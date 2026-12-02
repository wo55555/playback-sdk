// Verifies dist/playback_sdk.hpp compiles and runs completely standalone without -I include.
#include "playback_sdk.hpp"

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

int main() {
    using namespace playback::sdk;

    if (available() || state().has_value() || isRecording() || isReplaying() || isCatchingUp()) {
        std::fprintf(stderr, "FAIL: unexpected Playback presence in standalone test\n");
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
    if (!Codec<StandaloneState>::read(r, decoded) || !r.eof() || !decoded.active || decoded.level != -42
        || decoded.label != "standalone") {
        std::fprintf(stderr, "FAIL: Reader round-trip failed\n");
        return 1;
    }

    StateChannel<StandaloneState> stateCh{"standalone:state", 1};
    EventChannel<StandaloneEvent> eventCh{"standalone:event", 1};
    if (stateCh.status() != ChannelStatus::NotLoaded || eventCh.status() != ChannelStatus::NotLoaded) {
        std::fprintf(stderr, "FAIL: unexpected initial channel status\n");
        return 1;
    }
    if (stateCh.writeIfChanged(1, decoded) || eventCh.write(1, StandaloneEvent{7})) {
        std::fprintf(stderr, "FAIL: write unexpectedly succeeded without Playback\n");
        return 1;
    }

    std::printf("playback-sdk-dist-test: OK\n");
    return 0;
}
