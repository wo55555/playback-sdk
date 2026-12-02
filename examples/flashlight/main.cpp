#include "Flashlight.hpp"

#include "playback/sdk/testing.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>

namespace {

int gFailed = 0;

void expect(bool ok, char const* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) {
        ++gFailed;
    }
}

bool stateIs(std::optional<example::FlashlightState> const& s, bool on, float intensity) {
    return s && s->on == on && s->intensity == intensity;
}

void printState(char const* label, std::optional<example::FlashlightState> const& s) {
    if (s) {
        std::printf("  %s: %s, intensity %.2f\n", label, s->on ? "on" : "off", static_cast<double>(s->intensity));
    } else {
        std::printf("  %s: no recorded data\n", label);
    }
}

constexpr int64_t kPlayer = 42;
constexpr int64_t kReplayPlayer = 9001;

void runWithoutPlayback(example::FlashlightSync& sync) {
    std::printf("-- Playback absent\n");
    sync.tick(kPlayer, {true, 1.0f});
    expect(sync.status() == playback::sdk::ChannelStatus::NotLoaded, "channel stays unregistered");
    expect(!sync.stateFor(kPlayer, 0).has_value(), "stateFor returns nullopt");
}

void runWithFakePlayback(example::FlashlightSync& sync) {
    playback::sdk::testing::FakePlayback fake;

    std::printf("-- not recording\n");
    sync.tick(kPlayer, {false, 1.0f});
    expect(sync.status() == playback::sdk::ChannelStatus::Registered, "channel registered on first tick");
    expect(fake.writes().empty(), "nothing written outside a recording");

    std::printf("-- recording ticks 0..8 (with chunk baseline at tick 4)\n");
    fake.setLocalPlayer(kPlayer, kReplayPlayer);
    fake.setRecording(true);
    example::FlashlightState const timeline[] = {
        {false, 1.0f}, // 0: written at recording start
        {false, 1.0f},
        {false, 1.0f},
        {true, 1.0f}, // 3: toggled on (+ click event)
        {true, 1.0f}, // 4: chunk boundary snapshot
        {true, 0.5f}, // 5: dimmed
        {true, 0.5f},
        {false, 0.5f}, // 7: toggled off (+ click event)
        {false, 0.5f},
    };
    size_t chunk1 = 0;
    for (int64_t tick = 0; tick < static_cast<int64_t>(std::size(timeline)); ++tick) {
        fake.setCurrentTick(tick);
        if (tick == 4) {
            chunk1 = fake.captureChunkBaseline();
        }
        sync.tick(kPlayer, timeline[tick]);
    }
    fake.setRecording(false);
    sync.tick(kPlayer, {true, 1.0f});

    size_t stateWrites = 0;
    size_t eventWrites = 0;
    for (auto const& w : fake.writes()) {
        if (w.kind == PLAYBACK_CHANNEL_STATE) {
            ++stateWrites;
        } else if (w.kind == PLAYBACK_CHANNEL_EVENT) {
            ++eventWrites;
        }
    }
    expect(stateWrites == 4, "only changed states were written (ticks 0, 3, 5, 7)");
    expect(eventWrites == 2, "two click events were written (ticks 3, 7)");

    std::printf("-- replay\n");
    fake.setReplay(true);
    fake.replayAll();
    expect(sync.clickCount() == 2, "two clicks played (on at 3, off at 7)");

    auto const replayState = playback::sdk::state();
    int64_t const replayPlayer = replayState ? replayState->recordedPlayerRuntimeId : 0;
    expect(replayPlayer == kReplayPlayer, "state() reports the replay's player id");
    expect(!sync.stateFor(kPlayer, 3).has_value(), "live player id has no replay data");

    auto const before = sync.stateFor(replayPlayer, -1);
    auto const at2 = sync.stateFor(replayPlayer, 2);
    auto const at3 = sync.stateFor(replayPlayer, 3);
    auto const at6 = sync.stateFor(replayPlayer, 6);
    auto const at100 = sync.stateFor(replayPlayer, 100);
    printState("tick -1", before);
    printState("tick 2", at2);
    printState("tick 3", at3);
    printState("tick 6", at6);
    printState("tick 100", at100);
    expect(!before.has_value(), "no state before the first record");
    expect(stateIs(at2, false, 1.0f), "tick 2: off");
    expect(stateIs(at3, true, 1.0f), "tick 3: on, full intensity");
    expect(stateIs(at6, true, 0.5f), "tick 6: on, dimmed");
    expect(stateIs(at100, false, 0.5f), "tick 100: off (last record holds)");
    expect(!sync.stateFor(7, 3).has_value(), "other actors have no data");

    std::printf("-- render frame at world tick 6, tickAlpha 0.5\n");
    fake.setCurrentTick(6);
    fake.setTickAlpha(0.5f);
    if (auto const s = playback::sdk::state()) {
        double const renderTick = s->interpolatedWorldTick();
        auto const frame = example::flashlightChannel.sample(s->recordedPlayerRuntimeId, renderTick);
        std::printf("  interpolatedWorldTick %.2f\n", renderTick);
        printState("frame", frame ? std::optional(frame->current.value) : std::nullopt);
        expect(frame && stateIs(frame->current.value, true, 0.5f), "frame at 6.5: on, dimmed");
        expect(frame && !frame->previous && frame->alpha == 0.5f, "no record at tick 6: hold, nothing to blend from");
    } else {
        expect(false, "state() available during replay");
    }

    std::printf("-- chunk seek to tick 6 (baseline at chunk 1 + catch-up deltas)\n");
    expect(fake.seekToChunk(chunk1, 6), "seekToChunk restores baseline and replays deltas");
    expect(sync.clickCount() == 2, "EventChannel silently drops catch-up clicks on seek");
    expect(stateIs(sync.stateFor(replayPlayer, 4), true, 1.0f), "chunk 1 baseline holds tick 3 state at tick 4");
    expect(stateIs(sync.stateFor(replayPlayer, 6), true, 0.5f), "chunk 1 delta restores tick 5 dimmed state");

    std::printf("-- second recording\n");
    fake.setReplay(false);
    fake.clearWrites();
    fake.setRecording(true);
    fake.setCurrentTick(0);
    sync.tick(kPlayer, {true, 1.0f});
    expect(fake.writes().size() == 1, "unchanged state is written once at new recording start");
}

} // namespace

int main() {
    example::FlashlightSync sync;
    runWithoutPlayback(sync);
    runWithFakePlayback(sync);
    std::printf("flashlight example: %s\n", gFailed == 0 ? "all expectations met" : "expectations FAILED");
    return gFailed == 0 ? 0 : 1;
}
