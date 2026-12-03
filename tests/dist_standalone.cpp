// Verifies dist/playback_sdk.hpp compiles and runs completely standalone without -I include.
#include "playback_sdk.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <tuple>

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

struct L2Beam {
    bool on = false;
    float brightness = 0.0f;
    float yawDeg = 0.0f;
    std::string color;
    bool operator==(L2Beam const&) const = default;
};

struct L2EffectPayload {
    uint8_t kind = 0;
    std::string tag;
    bool operator==(L2EffectPayload const&) const = default;
};

struct L2PodSnapshot {
    uint64_t seq = 0;
    float value = 0.0f;
    bool operator==(L2PodSnapshot const&) const = default;
};

struct L2NamedSnapshot {
    uint64_t seq = 0;
    std::string name;
    bool operator==(L2NamedSnapshot const&) const = default;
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

template <>
struct playback::sdk::Schema<L2Beam> {
    static constexpr uint32_t version = 2;
    static constexpr auto fields = std::tuple{
        field(&L2Beam::on),
        field(&L2Beam::brightness).lerp(),
        field(&L2Beam::yawDeg).lerpAngleDeg(),
        field(&L2Beam::color).since(2, "warm"),
    };
};

template <>
struct playback::sdk::Schema<L2EffectPayload> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&L2EffectPayload::kind),
        field(&L2EffectPayload::tag),
    };
};

static_assert(PLAYBACK_API_VERSION == 1u);
static_assert(sizeof(PlaybackState) == 72u);
static_assert(offsetof(PlaybackState, currentTick) == 40u);
static_assert(playback::sdk::kGlobalActorId == 0);
static_assert(playback::sdk::RenderMirror<L2PodSnapshot>::kLockFree);
static_assert(!playback::sdk::RenderMirror<L2NamedSnapshot>::kLockFree);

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

    // --- L2 standalone verification ---
    {
        // Schema<T> + Codec<T> round-trip and v1 -> v2 migration.
        L2Beam v2In{true, 0.75f, 350.0f, "cyan"};
        Writer w2;
        Codec<L2Beam>::write(w2, v2In);
        Reader r2(w2.view());
        L2Beam v2Out{};
        if (!w2.ok() || !Codec<L2Beam>::read(r2, v2Out, 2u) || !r2.done() || v2Out != v2In) {
            std::fprintf(stderr, "FAIL: L2 Schema v2 round-trip failed\n");
            return 1;
        }

        Writer w1;
        w1.boolean(true);
        w1.f32(0.5f);
        w1.f32(10.0f);
        Reader r1(w1.view());
        L2Beam v1Migrated{};
        if (!Codec<L2Beam>::read(r1, v1Migrated, 1u) || !r1.done() || !v1Migrated.on
            || std::fabs(v1Migrated.brightness - 0.5f) > 1e-5f || std::fabs(v1Migrated.yawDeg - 10.0f) > 1e-5f
            || v1Migrated.color != "warm") {
            std::fprintf(stderr, "FAIL: L2 Schema v1->v2 migration failed\n");
            return 1;
        }

        // blend().
        L2Beam bPrev{true, 0.0f, 350.0f, "a"};
        L2Beam bCurr{true, 1.0f, 10.0f, "b"};
        L2Beam bMid = blend(bPrev, bCurr, 0.5f);
        if (!bMid.on || std::fabs(bMid.brightness - 0.5f) > 1e-4f
            || (std::fabs(bMid.yawDeg - 360.0f) > 1e-4f && std::fabs(bMid.yawDeg) > 1e-4f) || bMid.color != "b") {
            std::fprintf(stderr, "FAIL: L2 blend() failed\n");
            return 1;
        }

        // Policy queries without Playback and with synthetic State.
        if (runMode() != RunMode::Live || !shouldRenderModHud() || !shouldPlayEffects() || !allowsPlayerInput()
            || !allowsCameraControl() || viewActorId(42) != 42) {
            std::fprintf(stderr, "FAIL: L2 default policy queries failed\n");
            return 1;
        }
        State repState{};
        repState.flags = PLAYBACK_STATE_REPLAY_ACTIVE | PLAYBACK_STATE_CATCHING_UP;
        repState.cameraMode = CameraMode::FirstPerson;
        repState.followedActorRuntimeId = 99;
        if (runMode(repState) != RunMode::Replay || shouldRenderModHud(repState) || shouldPlayEffects(repState)
            || allowsPlayerInput(repState) || allowsCameraControl(repState) || viewActorId(repState, 42) != 99) {
            std::fprintf(stderr, "FAIL: L2 synthetic state policy queries failed\n");
            return 1;
        }

        // TimelineClock.
        TimelineClock clock;
        ClockStep step1 = clock.advance(0.0f, 0.02f);
        if (step1.inReplay || step1.jumped || std::fabs(step1.dtSeconds - 0.02f) > 1e-5f) {
            std::fprintf(stderr, "FAIL: L2 TimelineClock live step failed\n");
            return 1;
        }
        repState.flags = PLAYBACK_STATE_REPLAY_ACTIVE;
        repState.currentTick = 40;
        ClockStep step2 = clock.advance(repState, 0.5f, 0.02f);
        if (!step2.inReplay || !step2.jumped || std::fabs(step2.tick - 40.5) > 1e-6) {
            std::fprintf(stderr, "FAIL: L2 TimelineClock replay enter failed\n");
            return 1;
        }

        // SessionTracker + observeSession() + tick().
        SessionTracker tracker;
        bool enteredReplay = false;
        SessionCallbacks trCbs{};
        trCbs.onReplayEnter = [&] { enteredReplay = true; };
        tracker.update(repState, trCbs);
        if (!enteredReplay || tracker.lastRunMode() != RunMode::Replay) {
            std::fprintf(stderr, "FAIL: L2 SessionTracker failed\n");
            return 1;
        }
        auto sub = observeSession(SessionCallbacks{});
        tick();
        if (!sub.active()) {
            std::fprintf(stderr, "FAIL: L2 observeSession/tick failed\n");
            return 1;
        }
        sub.unsubscribe();

        // LocalVar / ActorVar / GlobalVar.
        LocalVar<L2Beam> localVar("standalone:local_beam");
        ActorVar<L2Beam> actorVar("standalone:actor_beam");
        GlobalVar<L2Beam> globalVar("standalone:global_beam");
        if (localVar.sync(1, v2In) || localVar.resolve(1, v2In) != v2In || localVar.resolveLocal(v2In) != v2In
            || actorVar.sync(1, v2In) || actorVar.resolve(1, v2In) != v2In
            || globalVar.sync(v2In) || globalVar.resolve(v2In) != v2In) {
            std::fprintf(stderr, "FAIL: L2 Var smoke tests failed\n");
            return 1;
        }

        // Effect<T> & Effect<void>.
        int typedHits = 0;
        int voidHits = 0;
        Effect<L2EffectPayload> typedFx("standalone:typed_fx", [&](int64_t, L2EffectPayload const& p) {
            if (p.kind == 3 && p.tag == "ok") {
                ++typedHits;
            }
        });
        Effect<void> voidFx("standalone:void_fx", [&](int64_t) { ++voidHits; });
        if (typedFx.trigger(1, L2EffectPayload{3, "ok"}) || typedFx.recordOnly(1, L2EffectPayload{3, "ok"})
            || voidFx.trigger(1) || voidFx.triggerGlobal() || voidFx.recordOnly(1) || voidFx.recordOnlyGlobal()
            || typedHits != 1 || voidHits != 2) {
            std::fprintf(stderr, "FAIL: L2 Effect smoke tests failed\n");
            return 1;
        }

        // RenderMirror<T> (POD & non-POD).
        RenderMirror<L2PodSnapshot> podMirror;
        podMirror.publish(L2PodSnapshot{7, 3.5f});
        RenderMirror<L2NamedSnapshot> namedMirror;
        namedMirror.publish(L2NamedSnapshot{9, "ok"});
        if (!podMirror.hasValue() || podMirror.version() != 1u || podMirror.load() != L2PodSnapshot{7, 3.5f}
            || !namedMirror.hasValue() || namedMirror.version() != 1u || namedMirror.load() != L2NamedSnapshot{9, "ok"}) {
            std::fprintf(stderr, "FAIL: L2 RenderMirror smoke tests failed\n");
            return 1;
        }
    }

    std::printf("playback-sdk-dist-test: OK\n");
    return 0;
}
