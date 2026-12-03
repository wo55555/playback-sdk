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

struct FlashlightClick {
    bool turnedOn = false;
};

} // namespace example

namespace playback::sdk {

template <>
struct Codec<example::FlashlightState> {
    static void write(Writer& w, example::FlashlightState const& v) {
        w.boolean(v.on);
        w.f32(v.intensity);
    }

    // After a layout change, bump the channel version and use read(Reader&, T&, uint32_t) to keep old replays.
    static bool read(Reader& r, example::FlashlightState& out) {
        out.on = r.boolean();
        out.intensity = r.f32();
        return r.ok();
    }
};

template <>
struct Codec<example::FlashlightClick> {
    static void write(Writer& w, example::FlashlightClick const& v) { w.boolean(v.turnedOn); }
    static bool read(Reader& r, example::FlashlightClick& out) {
        out.turnedOn = r.boolean();
        return r.ok();
    }
};

} // namespace playback::sdk

namespace example {

inline uint32_t clicksPlayed = 0;

// StateChannel snapshots latest state per actor at replay chunk boundaries and restores on late join.
inline playback::sdk::StateChannel<FlashlightState> flashlightChannel{"example:flashlight", 1};

// EventChannel is for one-shot edge-triggered effects; deliverCatchUp defaults to false so seeks stay silent.
inline playback::sdk::EventChannel<FlashlightClick> clickChannel{
    "example:flashlight_click",
    1,
    {
        .onEvent = [](playback::sdk::Record<FlashlightClick> const& rec) {
            ++clicksPlayed;
            std::printf(
                "  [sound] click (actor %lld, %s)\n",
                static_cast<long long>(rec.actorRuntimeId),
                rec.value.turnedOn ? "on" : "off"
            );
        },
    }
};

// Records the local player's flashlight state (on change) and toggle clicks, and restores state during replay.
class FlashlightSync {
public:
    // Call every client tick (not only while recording) so channels register lazily and
    // writeIfChanged() resets its deduplication cache when recording stops.
    void tick(int64_t playerActorId, FlashlightState const& live) {
        // Register pending channels (including clickChannel for replay callbacks even before any click write);
        // writeIfChanged() also registers flashlightChannel, deduplicates unchanged ticks, and resets when recording stops.
        playback::sdk::registerPendingChannels();
        bool const prevOn = lastLiveOn_.value_or(live.on);
        if (flashlightChannel.writeIfChanged(playerActorId, live)) {
            if (lastLiveOn_.has_value() && prevOn != live.on) {
                clickChannel.write(playerActorId, FlashlightClick{live.on});
            }
        }
        lastLiveOn_ = live.on;
    }

    // State to render for an actor at a replay tick; nullopt means "no recorded data, use live state".
    std::optional<FlashlightState> stateFor(int64_t actorId, int64_t tick) const {
        auto const rec = flashlightChannel.latestAt(actorId, tick);
        if (!rec) {
            return std::nullopt;
        }
        return rec->value;
    }

    uint32_t clickCount() const noexcept { return clicksPlayed; }
    playback::sdk::ChannelStatus status() const noexcept { return flashlightChannel.status(); }

private:
    std::optional<bool> lastLiveOn_{};
};

} // namespace example
