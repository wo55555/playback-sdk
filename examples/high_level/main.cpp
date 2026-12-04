#include "playback_sdk.hpp"
#include "playback/sdk/testing.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <tuple>

// 1. Declarative Schema & Custom Conditional Lerp
namespace tactical {

struct Light {
    bool on = false;
    float brightness = 1.0f;
    bool operator==(Light const&) const = default;
};

} // namespace tactical

namespace playback::sdk {

template <>
struct Schema<tactical::Light> {
    static constexpr uint32_t version = 2;
    static constexpr auto fields = std::tuple{
        field(&tactical::Light::on),
        field(&tactical::Light::brightness).since(2, 1.0f).lerp(),
    };
};

// Blend brightness only while the flashlight stays in the same on/off state.
template <>
struct Lerp<tactical::Light> {
    static tactical::Light blend(tactical::Light const& prev, tactical::Light const& curr, float alpha) noexcept {
        return prev.on == curr.on
            ? tactical::Light{curr.on, Lerp<float>::blend(prev.brightness, curr.brightness, alpha)}
            : curr;
    }
};

} // namespace playback::sdk

// 2. Tactical Flashlight & HUD/Cape Animation Mod (Declarative & Runtime API)
namespace tactical {

namespace sdk = playback::sdk;

struct TacticalMod {
    static_assert(sdk::RenderMirror<Light>::kLockFree);

    int clickCount = 0, flashCount = 0;
    int64_t lastFlashActor = 0, lastSeekTick = -1;
    int replayEnters = 0, replayExits = 0, seeks = 0, exportStarts = 0, exportEnds = 0;
    float capePhase = 0.0f;
    std::string lastSound{};

    sdk::LocalVar<Light> light{"tactical.light", makeLightOptions()};
    sdk::GlobalVar<float> ambientDim{"tactical.ambient_dim"};
    sdk::Effect<void> flash{"tactical.flash", [this](int64_t id) { ++flashCount; lastFlashActor = id; }};
    sdk::TimelineClock capeClock{};
    sdk::RenderMirror<Light> renderLight{};
    sdk::SessionSubscription sessionSub = sdk::observeSession(makeSessionCallbacks());

    void onClientTick(int64_t livePlayerId, Light const& liveLight, float liveDim) {
        sdk::tick();
        light.sync(livePlayerId, liveLight);
        ambientDim.sync(liveDim);
        renderLight.publish(light.resolveLocal(liveLight));
    }

    sdk::ClockStep onRenderFrame(Light const& liveLight, float frameAlpha, float realDt) {
        sdk::ClockStep const step = capeClock.advance(frameAlpha, realDt);
        capePhase = step.jumped ? 0.0f : (step.paused ? capePhase : capePhase + step.dtSeconds * 4.0f);
        renderLight.publish(light.resolveLocal(liveLight, frameAlpha));
        return step;
    }

private:
    sdk::VarOptions<Light> makeLightOptions() {
        sdk::VarOptions<Light> opts{};
        opts.onReplayChange = [this](int64_t, Light const& prev, Light const& curr) {
            if (prev.on != curr.on) {
                ++clickCount;
                lastSound = "flashlight.click";
            }
        };
        return opts;
    }

    sdk::SessionCallbacks makeSessionCallbacks() {
        sdk::SessionCallbacks cb{};
        cb.onReplayEnter = [this]() { ++replayEnters; };
        cb.onReplayExit = [this]() { ++replayExits; };
        cb.onSeek = [this](int64_t tick, uint64_t) { ++seeks; lastSeekTick = tick; };
        cb.onExportStart = [this]() { ++exportStarts; };
        cb.onExportEnd = [this]() { ++exportEnds; };
        return cb;
    }
};

} // namespace tactical

// 3. End-to-End Verification Scenarios
namespace {

namespace sdk = playback::sdk;
int gFailed = 0;

void expect(bool ok, char const* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) { ++gFailed; }
}

bool approx(float a, float b, float eps = 1e-4f) noexcept { return std::fabs(a - b) <= eps; }

constexpr int64_t kLivePlayer = 42;
constexpr int64_t kReplayPlayer = 9001;

} // namespace

int main() {
    sdk::testing::FakePlayback fake;
    tactical::TacticalMod mod;

    // Scenario 1: Playback absent -> live fallback
    std::printf("-- Scenario 1: Playback absent\n");
    fake.setLoaded(false);
    mod.onClientTick(kLivePlayer, {true, 0.8f}, 0.75f);
    auto const liveStep = mod.onRenderFrame({true, 0.8f}, 0.0f, 0.05f);
    mod.flash.trigger(kLivePlayer);
    expect(sdk::runMode() == sdk::RunMode::Live && sdk::shouldRenderModHud() && sdk::allowsCameraControl()
               && sdk::viewActorId(kLivePlayer) == kLivePlayer, "policy helpers default to live gameplay");
    expect(mod.light.status() == sdk::ChannelStatus::NotLoaded
               && mod.renderLight.load() == tactical::Light{true, 0.8f}
               && approx(mod.ambientDim.resolve(0.75f), 0.75f), "NotLoaded channels fall back to live values");
    expect(!liveStep.inReplay && approx(mod.capePhase, 0.2f) && mod.flashCount == 1 && mod.lastFlashActor == kLivePlayer,
           "TimelineClock advances and Effect triggers locally");

    // Scenario 2: Record 10 ticks (on at 3 & fades, flash at 4, chunk baseline at 5, off at 7)
    std::printf("-- Scenario 2: Recording 10 ticks\n");
    fake.setLoaded(true);
    fake.setLocalPlayer(kLivePlayer, kReplayPlayer);
    fake.setRecording(true);
    struct TickInput { tactical::Light light; float dim; };
    TickInput const timeline[10] = {
        {{false, 0.0f}, 1.0f}, {{false, 0.0f}, 1.0f}, {{false, 0.0f}, 1.0f},
        {{true, 1.0f}, 0.8f},  {{true, 0.4f}, 0.4f},  {{true, 0.4f}, 0.4f},
        {{true, 0.2f}, 0.2f},  {{false, 0.0f}, 1.0f}, {{false, 0.0f}, 1.0f}, {{false, 0.0f}, 1.0f},
    };
    size_t chunk0 = 0, chunk1 = 0;
    for (int64_t t = 0; t < 10; ++t) {
        fake.setCurrentTick(t);
        if (t == 0) { chunk0 = fake.captureChunkBaseline(); }
        if (t == 5) { chunk1 = fake.captureChunkBaseline(); }
        mod.onClientTick(kLivePlayer, timeline[t].light, timeline[t].dim);
        if (t == 4) { mod.flash.trigger(kLivePlayer); }
    }
    expect(sdk::runMode() == sdk::RunMode::Recording && mod.light.isRegistered() && mod.ambientDim.isRegistered()
               && fake.writes().size() == 11, "recorded 5 light + 5 ambient dim states + 1 flash event");
    fake.setRecording(false);
    sdk::tick();

    // Scenario 3: Replay, interpolation, RenderMirror, gating, TimelineClock & SessionCallbacks
    std::printf("-- Scenario 3: Replay, interpolation, gating, clock & lifecycle\n");
    fake.setReplay(true);
    fake.setReplaySpeed(1.0f);
    fake.setCameraMode(sdk::CameraMode::FirstPerson);
    fake.setFollowedActor(kReplayPlayer);
    fake.setShowModHud(true);
    sdk::tick();
    int const flashesBeforeReplay = mod.flashCount;
    fake.replayAll();
    expect(mod.replayEnters == 1 && mod.clickCount == 2 && mod.lastSound == "flashlight.click"
               && mod.flashCount == flashesBeforeReplay + 1 && mod.lastFlashActor == kReplayPlayer,
           "replay entered, clicked only on ticks 3 & 7 toggles, and replayed flash");

    fake.setCurrentTick(4);
    fake.setTickAlpha(0.5f);
    auto const enterStep = mod.onRenderFrame({false, 0.0f}, 0.5f, 0.016f);
    auto const mirrored = mod.renderLight.load();
    expect(mirrored.on && approx(mirrored.brightness, 0.7f) && approx(mod.ambientDim.resolve(1.0f), 0.6f)
               && enterStep.inReplay && enterStep.jumped && approx(mod.capePhase, 0.0f),
           "alpha 0.5 blends brightness (0.7) in RenderMirror & dim (0.6); clock resets on enter");

    fake.setCurrentTick(7);
    fake.setTickAlpha(0.5f);
    auto const snapped = mod.light.resolveLocal({true, 1.0f});
    expect(!snapped.on && approx(snapped.brightness, 0.0f), "Lerp<Light> snaps across on/off toggle");

    expect(sdk::runMode() == sdk::RunMode::Replay && sdk::shouldRenderModHud() && !sdk::allowsCameraControl()
               && sdk::viewActorId(kLivePlayer) == kReplayPlayer, "FirstPerson gates camera, shows HUD, reports actor");
    fake.setCameraMode(sdk::CameraMode::Freecam);
    fake.setShowModHud(false);
    expect(!sdk::shouldRenderModHud() && !sdk::allowsCameraControl() && sdk::viewActorId(kLivePlayer) == 0,
           "Freecam hides mod HUD and returns viewActorId 0");

    fake.setCurrentTick(5);
    fake.setTickAlpha(0.5f);
    auto const fwdStep = mod.onRenderFrame({false, 0.0f}, 0.5f, 0.016f);
    fake.setReplay(true, /*paused=*/true);
    fake.setCurrentTick(6);
    fake.setTickAlpha(0.0f);
    auto const pauseStep = mod.onRenderFrame({false, 0.0f}, 0.0f, 0.05f);
    expect(!fwdStep.jumped && sdk::runMode() == sdk::RunMode::ReplayPaused && pauseStep.paused
               && approx(mod.capePhase, 0.2f), "TimelineClock advances forward and freezes on pause");

    fake.setReplay(true, /*paused=*/false);
    fake.bumpSeekGeneration();
    fake.setCurrentTick(2);
    sdk::tick();
    auto const seekStep = mod.onRenderFrame({false, 0.0f}, 0.0f, 0.016f);
    expect(mod.seeks == 1 && mod.lastSeekTick == 2 && seekStep.jumped && approx(mod.capePhase, 0.0f),
           "seek fires onSeek and resets TimelineClock phase");

    fake.setExporting(true);
    sdk::tick();
    bool const exportStarted = sdk::runMode() == sdk::RunMode::Exporting && mod.exportStarts == 1;
    fake.setExporting(false);
    sdk::tick();
    expect(exportStarted && mod.exportEnds == 1, "SessionCallbacks tracked export start and end");

    // Scenario 4: Chunk seek suppresses catch-up click/flash spam and restores exact state
    std::printf("-- Scenario 4: Chunk seek catch-up suppression & restoration\n");
    int const clicksBeforeSeek = mod.clickCount, flashesBeforeSeek = mod.flashCount;
    expect(fake.seekToChunk(chunk0, 5), "seekToChunk(chunk0, 5) catches up across tick 3 toggle & tick 4 flash");
    sdk::tick();
    expect(mod.clickCount == clicksBeforeSeek && mod.flashCount == flashesBeforeSeek
               && mod.light.sampleLocal() == tactical::Light{true, 0.4f} && approx(*mod.ambientDim.sample(), 0.4f),
           "catch-up seek produces zero click/flash spam and restores tick 5 state");

    expect(fake.seekToChunk(chunk1, 8), "seekToChunk(chunk1, 8) restores tick-5 baseline + catch-up deltas");
    sdk::tick();
    auto const baselineAt5 = mod.light.channel().latestAt(kReplayPlayer, 5);
    expect(mod.clickCount == clicksBeforeSeek && mod.flashCount == flashesBeforeSeek
               && baselineAt5 && baselineAt5->value == tactical::Light{true, 0.4f}
               && mod.light.sampleLocal() == tactical::Light{false, 0.0f} && approx(*mod.ambientDim.sample(), 1.0f),
           "chunk1 baseline (tick 5) and target state (tick 8) restored with zero click/flash spam");

    // Scenario 5: Legacy v1 record delivered to v2 LocalVar<Light> fills brightness = 1.0f
    std::printf("-- Scenario 5: Legacy v1 schema upgrade\n");
    fake.reset();
    fake.setCurrentTick(10);
    fake.setTickAlpha(0.0f);
    sdk::Writer legacyV1;
    legacyV1.boolean(true);
    expect(fake.deliver("tactical.light", 10, kReplayPlayer, /*channelVersion=*/1u, legacyV1.view()),
           "delivered legacy v1 record");
    auto const upgraded = mod.light.sampleLocal();
    expect(upgraded && upgraded->on && approx(upgraded->brightness, 1.0f),
           "v1 record decoded into v2 Light with fallback brightness 1.0f");

    fake.setReplay(false);
    sdk::tick();
    expect(mod.replayExits == 1 && sdk::runMode() == sdk::RunMode::Live,
           "observeSession() fired onReplayExit and returned to Live");

    std::printf("high_level example: %s\n", gFailed == 0 ? "all expectations met" : "expectations FAILED");
    return gFailed == 0 ? 0 : 1;
}
