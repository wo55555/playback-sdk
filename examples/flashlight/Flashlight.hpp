#pragma once

#include "playback/sdk/playback.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>

namespace example {

struct FlashlightState {
    bool on = false;
    float intensity = 0.0f;

    bool operator==(FlashlightState const&) const = default;
};

} // namespace example

namespace playback::sdk {

template <>
struct Codec<example::FlashlightState> {
    static void write(Writer& w, example::FlashlightState const& v) {
        w.putBool(v.on);
        w.putF32(v.intensity);
    }

    // After a layout change, bump the channel version and use read(Reader&, T&, uint32_t) to keep old replays.
    static bool read(Reader& r, example::FlashlightState& out) {
        out.on = r.getBool();
        out.intensity = r.getF32();
        return r.ok();
    }
};

} // namespace playback::sdk

namespace example {

// Records the local player's flashlight and restores it for any actor during replay. Client thread only.
class FlashlightSync {
public:
    FlashlightSync()
        : channel_("example:flashlight", 1) {
        channel_.onRecord([this](playback::sdk::Record<FlashlightState> const& rec) { handleRecord(rec); });
    }

    // Call every client tick, not only while recording.
    void tick(int64_t playerActorId, FlashlightState const& live) {
        // Register before a replay starts: records are only delivered to channels that already exist.
        // Without Playback this stays false and the rest of the mod keeps working.
        if (!channel_.ensureRegistered()) {
            return;
        }
        auto const current = playback::sdk::state();
        bool const recording = current && current->isRecording;
        if (recording && !wasRecording_) {
            lastWritten_.reset();
        }
        wasRecording_ = recording;
        if (!recording || lastWritten_ == live) {
            return;
        }
        if (channel_.write(playerActorId, live)) {
            lastWritten_ = live;
        }
    }

    // State to render for an actor at a replay tick; nullopt means "no recorded data, use live state".
    std::optional<FlashlightState> stateFor(int64_t actorId, int64_t tick) const {
        auto const rec = channel_.latest(actorId, tick);
        if (!rec) {
            return std::nullopt;
        }
        return rec->value;
    }

    uint32_t clickCount() const noexcept { return clicks_; }
    playback::sdk::ChannelStatus status() const noexcept { return channel_.status(); }

private:
    void handleRecord(playback::sdk::Record<FlashlightState> const& rec) {
        // Catch-up records rebuild state after a seek; playing one-shot effects for them would
        // fire every click between the old and new position at once.
        if (rec.catchUp) {
            return;
        }
        auto const prev = channel_.latest(rec.actor, rec.tick - 1);
        if (prev && prev->value.on != rec.value.on) {
            playClick(rec.actor, rec.value.on);
        }
    }

    void playClick(int64_t actorId, bool on) {
        ++clicks_;
        std::printf("  [sound] click (actor %lld, %s)\n", static_cast<long long>(actorId), on ? "on" : "off");
    }

    playback::sdk::Channel<FlashlightState> channel_;
    std::optional<FlashlightState> lastWritten_{};
    bool wasRecording_ = false;
    uint32_t clicks_ = 0;
};

} // namespace example
