// Checks the replay effect each tutorial step claims. Built once per step with TUTORIAL_STEP=N and
// linked with that step's file from examples/tutorial.

#include "game.hpp"
#include "playback.hpp"
#include "testing.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#ifndef TUTORIAL_STEP
#error "define TUTORIAL_STEP"
#endif

namespace {

using playback::sdk::testing::FakePlayback;

int gPassed = 0;
int gFailed = 0;

void expect(bool ok, char const* what) {
    if (ok) {
        ++gPassed;
    } else {
        ++gFailed;
        std::printf("FAIL step %d: %s\n", TUTORIAL_STEP, what);
    }
}

constexpr game::ActorId kLocal = 42;          // live local player; the camera during a replay
constexpr game::ActorId kRemote = 7;          // another player, driven by FlashlightPacket
constexpr game::ActorId kReplayPlayer = 9001; // the recorded player's entity in the replay
constexpr int kTicks = 10;
// The local light is on during ticks 3..6; the remote player's packets follow the same timeline.
constexpr bool kTimeline[kTicks] = {false, false, false, true, true, true, true, false, false, false};

void resetWorld(std::vector<game::ActorId> players) {
    game::world() = {};
    game::world().localPlayer = kLocal;
    game::world().players = std::move(players);
}

size_t clicks(game::ActorId actor) {
    size_t n = 0;
    for (auto const& s : game::world().sounds) {
        n += (s.actor == actor && s.name == "flashlight.click") ? 1u : 0u;
    }
    return n;
}

std::optional<game::RenderedLight> renderedLight(game::ActorId actor) {
    game::world().lights.clear();
    onRenderFrame(0.0f);
    for (auto const& l : game::world().lights) {
        if (l.actor == actor) {
            return l;
        }
    }
    return std::nullopt;
}

// Replay time t: replayTick() returns t for clock tick floor(t) + 1 and partial t - floor(t).
std::optional<game::RenderedLight> renderedLightAt(FakePlayback& fake, game::ActorId actor, double t) {
    fake.setCurrentTick(static_cast<int64_t>(std::floor(t)) + 1);
    fake.setReplayPartial(static_cast<float>(t - std::floor(t)));
    return renderedLight(actor);
}

bool isOn(std::optional<game::RenderedLight> const& l) { return l && l->on; }

// Plays the timeline live, sending the remote player's packet at the same ticks as the local toggles.
void playTimeline(FakePlayback* fake) {
    bool on = false;
    for (int tick = 0; tick < kTicks; ++tick) {
        if (fake) {
            fake->setCurrentTick(tick);
        }
        if (kTimeline[tick] != on) {
            on = kTimeline[tick];
            onKeyPress(game::Key::Flashlight);
            onFlashlightPacket({kRemote, on});
        }
        onClientTick();
        expect(isOn(renderedLight(kLocal)) == on, "live: local light follows the key");
        expect(isOn(renderedLight(kRemote)) == on, "live: remote light follows the packet");
    }
}

void testWithoutPlayback() {
    resetWorld({kLocal, kRemote});
    playTimeline(nullptr);
    expect(clicks(kLocal) == 2u && clicks(kRemote) == 2u, "live: every toggle clicks");
    expect(!playback::sdk::state().has_value(), "Playback absent");
}

void testRecordAndReplay() {
    FakePlayback fake;
    fake.setLocalPlayer(kLocal, kReplayPlayer);

    resetWorld({kLocal, kRemote});
    fake.setRecording(true);
    playTimeline(&fake);
    fake.setRecording(false);

    auto const& writes = fake.writes();
#if TUTORIAL_STEP < 3
    expect(writes.empty(), "before step 3: the local light is not in the recording");
#else
    expect(writes.size() == static_cast<size_t>(kTicks), "step 3: one record per recorded tick");
    for (size_t i = 0; i < writes.size(); ++i) {
        playback::sdk::Reader r(writes[i].bytes.data(), writes[i].bytes.size());
        bool const on = r.getBool();
        // Playback files the local player's records under the recorded player's replay entity.
        expect(writes[i].tick == static_cast<int64_t>(i) && writes[i].actor == kReplayPlayer, "step 3: written for the local player each tick");
        expect(r.ok() && on == kTimeline[i], "step 3: record holds the light at that tick");
    }
#endif

    // Replay from the start. Playback hands the recorded packets back to onFlashlightPacket tick by tick,
    // and advanceTick() delivers each tick's records just before the clock moves past it, as Playback does.
    resetWorld({kReplayPlayer, kRemote});
    fake.setReplay(true);
    fake.setCurrentTick(0);
    bool remoteOn = false;
    for (int tick = 0; tick < kTicks; ++tick) {
        if (kTimeline[tick] != remoteOn) {
            remoteOn = kTimeline[tick];
            onFlashlightPacket({kRemote, remoteOn});
        }
        fake.advanceTick();
#if TUTORIAL_STEP >= 5
        // Brightness fades 0.1 per tick from the switch-on at tick 3: 0.9, 0.8, 0.7, 0.6. Halfway through
        // the frame after tick N it is halfway between N - 1 and N, one tick behind like entities.
        float const expected[kTicks] = {1.0f, 1.0f, 1.0f, 0.9f, 0.85f, 0.75f, 0.65f, 1.0f, 1.0f, 1.0f};
        auto const half = renderedLightAt(fake, kReplayPlayer, tick + 0.5);
        expect(half && std::fabs(half->brightness - expected[tick]) < 1e-4f, "step 5: brightness blends between delivered records");
#endif
        expect(isOn(renderedLightAt(fake, kRemote, tick)) == kTimeline[tick], "replay: remote light from replayed packets");
#if TUTORIAL_STEP < 4
        expect(!isOn(renderedLightAt(fake, kReplayPlayer, tick)), "before step 4: recorded player's light stays off");
#else
        expect(isOn(renderedLightAt(fake, kReplayPlayer, tick)) == kTimeline[tick], "step 4: recorded player's light matches the recording");
#endif
    }
    expect(clicks(kRemote) == 2u, "replay: remote clicks play");
#if TUTORIAL_STEP < 4
    expect(clicks(kReplayPlayer) == 0u, "before step 4: recorded player is silent");
#else
    expect(clicks(kReplayPlayer) == 2u, "step 4: recorded player's clicks play");
#endif


    // Backward seek to tick 5: Playback resets channels, then replays packets and records up to tick 5 as catch-up.
    game::world().sounds.clear();
    fake.reset();
#if TUTORIAL_STEP >= 4
    expect(!isOn(renderedLightAt(fake, kReplayPlayer, 5)), "step 4: reset drops the old records");
#endif
    fake.state().isCatchingUp = true;
    remoteOn = false;
    for (int tick = 0; tick <= 5; ++tick) {
        if (kTimeline[tick] != remoteOn) {
            remoteOn = kTimeline[tick];
            onFlashlightPacket({kRemote, remoteOn});
        }
    }
    fake.replayAll(true);
    fake.state().isCatchingUp = false;
    expect(isOn(renderedLightAt(fake, kRemote, 5)), "seek: catch-up packets rebuild the remote light");
#if TUTORIAL_STEP < 2
    expect(clicks(kRemote) == 1u, "before step 2: catch-up packets click");
#else
    expect(clicks(kRemote) == 0u, "step 2: catch-up packets are silent");
#endif
    expect(clicks(kReplayPlayer) == 0u, "seek: catch-up records are silent");
#if TUTORIAL_STEP >= 4
    expect(isOn(renderedLightAt(fake, kReplayPlayer, 5)), "step 4: catch-up restores tick 5 (on)");
    expect(!isOn(renderedLightAt(fake, kReplayPlayer, 8)), "step 4: catch-up restores tick 8 (off)");
#endif

#if TUTORIAL_STEP >= 5
    // Same FakePlayback: the static channel stays registered with the instance it first registered with.
    fake.reset();
    playback::sdk::Writer v1;
    v1.putBool(true);
    expect(fake.deliver("flashlight:light", 2, kReplayPlayer, 1, std::span<uint8_t const>(v1.data())), "step 5: v1 record delivered");
    auto const light = renderedLightAt(fake, kReplayPlayer, 2);
    expect(light && light->on && light->brightness == 1.0f, "step 5: v1 record reads as on at full brightness");
#endif
}

} // namespace

int main() {
    onEnable();
    testWithoutPlayback();
    testRecordAndReplay();
    std::printf("tutorial step %d: %d passed, %d failed\n", TUTORIAL_STEP, gPassed, gFailed);
    return gFailed == 0 ? 0 : 1;
}
