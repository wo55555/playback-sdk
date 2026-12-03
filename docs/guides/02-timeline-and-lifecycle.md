English | [简体中文](02-timeline-and-lifecycle.zh-CN.md)

# Guide 2: Timeline Clock & Session Lifecycle

| Level | Estimated time | Prerequisites |
| --- | --- | --- |
| **Beginner–Intermediate** | **10 minutes** | [Guide 1: Compatibility & Gating](01-compatibility-and-gating.md) |

**What you'll learn**
- Why wall-clock timers (`std::chrono::steady_clock`) break under slow-mo, pause, seek, and offline video export.
- How to drive animations, springs, cape physics, and emitters smoothly with `TimelineClock` and `ClockStep`.
- How to subscribe to session transitions (`onReplayEnter`, `onSeek`, `onExportStart`, etc.) with `observeSession()` and `tick()`.
- How to reset transient trails/particles on seek and boost visual quality during export.

---

## Overview: why wall-clock time breaks in replays

If your mod advances animations, cape physics, procedural shaders, or particle emitters with `std::chrono::steady_clock` (or raw frame `realDtSeconds`), four things break during replay:

1. **Slow-motion & fast-forward:** At `0.25x` replay speed, a wall-clock cape flaps 4× too fast; at `4x` speed, it barely moves.
2. **Pause:** While the replay is paused in the editor, wall-clock animations keep spinning instead of freezing cleanly.
3. **Seeking:** Scrubbing backward or jumping forward leaves stale velocity, springs, or stretched particle ribbons across the map.
4. **Offline video export:** Exporting a 60 FPS video might render 5 real frames per second on heavy shaders (or 200 FPS on fast hardware). Wall-clock `dt` makes exported footage stutter wildly, while the replay timeline advances at an exact deterministic `1/60 s` per frame.

`TimelineClock` solves all four with one unified clock, and `SessionTracker` / `observeSession()` give you clean lifecycle hooks for session transitions.

---

## Before you begin

Include `dist/playback_sdk.hpp` (or `<playback/sdk/runtime.hpp>`). All symbols live in `namespace playback::sdk`.

**Thread safety summary:**
- `TimelineClock` — `Any thread (per-instance)`: holds no shared globals; each system or thread may own its own instance.
- `SessionTracker` — `Any thread (per-instance)`: pure stateful diff helper when fed a `State` snapshot.
- `observeSession()`, `SessionSubscription`, `tick()` — `Client thread only`: manage module-local subscribers and register pending channels.

---

## Step 1: Drive animations with `TimelineClock`

Own one `TimelineClock` instance per animation, physics solver, or emitter. Each frame, call `advance(frameAlpha, realDtSeconds)` (or pass an already-fetched `std::optional<State>`):

```cpp
#include "playback_sdk.hpp"

namespace pb = playback::sdk;

class CapePhysics {
public:
    void update(float frameAlpha, float realDtSeconds) {
        pb::ClockStep const step = clock_.advance(frameAlpha, realDtSeconds);

        if (step.jumped) {
            // Timeline discontinuity: entered/exited replay, seeked, stepped backward, or caught up.
            resetCapeToRestPose();
            return;
        }
        if (step.paused || step.dtSeconds <= 0.0f) {
            // Freeze pose cleanly while paused in the replay editor.
            return;
        }

        // step.dtSeconds is wall-clock dt in Live/Recording, and exact timeline delta in Replay/Export!
        integrateSprings(step.dtSeconds);
        shaderTime_ = step.timeSeconds;
    }

private:
    pb::TimelineClock clock_{};
    double shaderTime_ = 0.0;
};
```

### Understanding `ClockStep` fields

| Field | Type | Behavior outside replay | Behavior during replay / export |
| --- | --- | --- | --- |
| `timeSeconds` | `double` | Accumulated live seconds | Continuous replay timeline seconds (`tick * 0.05`) |
| `tick` | `double` | `0.0` | Continuous 0-based timeline tick (`State::interpolatedTick(frameAlpha)`) |
| `dtSeconds` | `float` | `realDtSeconds` (`0.0f` on replay-exit jump) | Non-negative replay timeline delta (`0.0f` when paused or `jumped`) |
| `speed` | `float` | `1.0f` | `State::replaySpeed` (`0.0f` when paused) |
| `inReplay` | `bool` | `false` | `true` |
| `paused` | `bool` | `false` | `State::isReplayPaused()` |
| `jumped` | `bool` | `true` on the frame exiting replay | `true` on replay enter, `seekGeneration` change, backward step, or `isCatchingUp()` |

> [!TIP]
> For deterministic shaders (water waves, pulsing glow), read `step.timeSeconds` directly instead of accumulating `step.dtSeconds`. Seeking to tick `200` always evaluates `step.timeSeconds == 10.0` identically on every run and export.

---

## Step 2: Observe session lifecycle with `observeSession()` and `tick()`

Use `observeSession(SessionCallbacks)` to react cleanly to recording, replay, seek, export, camera, and HUD transitions without writing manual boolean-diff boilerplate.

Keep the returned RAII `SessionSubscription` alive (for example, as a member of your mod class). Call `playback::sdk::tick()` once per client tick:

```cpp
#include "playback_sdk.hpp"

namespace pb = playback::sdk;

class TrailAndShaderMod {
public:
    void onModEnable() {
        sub_ = pb::observeSession({
            .onRecordingStart = []() {
                // Optional: clear local caches before a new recording starts.
            },
            .onReplayEnter = [this]() {
                clearAllParticleTrails();
            },
            .onReplayExit = [this]() {
                clearAllParticleTrails();
                exportHighQuality_ = false;
            },
            .onSeek = [this](int64_t tick, uint64_t generation) {
                (void)tick;
                (void)generation;
                clearAllParticleTrails();
            },
            .onExportStart = [this]() {
                // Boost LOD / shadow resolution during offline video export.
                exportHighQuality_ = true;
            },
            .onExportEnd = [this]() {
                exportHighQuality_ = false;
            },
            .onCameraModeChange = [](pb::CameraMode prev, pb::CameraMode curr) {
                (void)prev;
                (void)curr;
            },
            .onModHudVisibilityChange = [](bool visible) {
                (void)visible;
            },
            .onRunModeChange = [](pb::RunMode prev, pb::RunMode curr) {
                (void)prev;
                (void)curr;
            },
        });
    }

    void onClientTick() {
        // Drives all observeSession() subscribers AND lazily registers pending channels!
        pb::tick();
    }

    void onModDisable() {
        sub_.unsubscribe(); // Also called automatically by ~SessionSubscription()
    }

private:
    pb::SessionSubscription sub_{};
    bool exportHighQuality_ = false;
};
```

> [!IMPORTANT]
> **`playback::sdk::tick()` does two jobs on the client thread:**
> 1. Calls `registerPendingChannels()` so every static `LocalVar`, `ActorVar`, `GlobalVar`, `Effect`, `StateChannel`, and `EventChannel` in your mod—including callback-only channels—registers automatically.
> 2. Takes one `state()` snapshot and dispatches transitions to every active `observeSession()` subscriber.
>
> Call `playback::sdk::tick()` **only on the Minecraft client thread**—never from a render or background thread.

### Deterministic callback ordering

When multiple state bits change in the same tick (for example, entering replay while switching camera mode and `RunMode`), `SessionTracker::update()` always fires callbacks in this fixed order:

1. `onRecordingStart` / `onRecordingStop`
2. `onReplayEnter`
3. `onSeek(tick, generation)` *(only when already in replay and `seekGeneration` changed)*
4. `onExportStart` / `onExportEnd`
5. `onReplayExit`
6. `onCameraModeChange(previous, current)`
7. `onModHudVisibilityChange(visible)`
8. `onRunModeChange(previous, current)`

### Manual tracking with `SessionTracker`

If you want lifecycle edge detection inside a self-contained component without registering a global subscriber (for example, on a dedicated system fed explicit `State` snapshots), use `SessionTracker` directly:

```cpp
pb::SessionTracker tracker;
pb::SessionCallbacks callbacks{
    .onSeek = [](int64_t tick, uint64_t) { resetTrailsAt(tick); },
};

// Feed an explicit std::optional<State>, or call tracker.update(callbacks) to query state().
tracker.update(pb::state(), callbacks);
```

---

## Common pitfalls

> [!WARNING]
> **Discarding the return value of `observeSession()`.**
> `observeSession()` returns a `[[nodiscard]] SessionSubscription`. If you don't store it, the temporary is destroyed immediately at the semicolon and unsubscribes before any callback ever runs.

> [!WARNING]
> **Sharing one `TimelineClock` across unrelated consumers.**
> Each call to `clock.advance()` mutates `lastReplayTimeSeconds_`. If two systems call `advance()` on the same `TimelineClock` during the same frame, the second system sees `dtSeconds == 0.0f`. Give every independent system its own `TimelineClock`.

> [!NOTE]
> **`SessionSubscription::unsubscribe()` is safe inside callbacks.**
> `tick()` snapshots active subscribers before dispatching, so a callback may safely call `sub_.unsubscribe()` without invalidating iteration.

---

## Verify with `FakePlayback`

Test `TimelineClock` across live, slow-mo, pause, seek, and `observeSession()` transitions offline:

```cpp
#include <cassert>
#include <cmath>
#include <playback/sdk/runtime.hpp>
#include <playback/sdk/testing.hpp>

namespace pb = playback::sdk;

void testTimelineAndLifecycle() {
    pb::testing::FakePlayback fake;
    pb::TimelineClock clock;

    // Live gameplay uses realDtSeconds.
    auto s0 = clock.advance(0.0f, 0.016f);
    assert(!s0.inReplay && !s0.jumped && std::fabs(s0.dtSeconds - 0.016f) < 1e-6f);

    // Entering replay flags a jump (dtSeconds == 0) at tick 20 (1.0 s).
    fake.setReplay(true);
    fake.setReplaySpeed(0.5f);
    fake.setCurrentTick(20);
    fake.setTickAlpha(0.0f);
    auto s1 = clock.advance(0.0f, 0.016f);
    assert(s1.inReplay && s1.jumped && s1.dtSeconds == 0.0f);
    assert(std::fabs(s1.timeSeconds - 1.0) < 1e-6);

    // Advancing half a tick produces 0.025 s regardless of realDtSeconds (export-friendly).
    fake.setTickAlpha(0.5f);
    auto s2 = clock.advance(0.0f, 0.250f);
    assert(!s2.jumped && std::fabs(s2.dtSeconds - 0.025f) < 1e-5f);

    // Pause freezes dtSeconds and sets speed to 0.
    fake.setReplay(true, /*paused=*/true);
    auto s3 = clock.advance(0.0f, 0.016f);
    assert(s3.paused && s3.dtSeconds == 0.0f && s3.speed == 0.0f);

    // Lifecycle callbacks driven by tick().
    int seekCount = 0;
    int exportStartCount = 0;
    auto sub = pb::observeSession({
        .onSeek = [&](int64_t, uint64_t) { ++seekCount; },
        .onExportStart = [&]() { ++exportStartCount; },
    });

    pb::tick(); // Establishes replay baseline
    fake.bumpSeekGeneration();
    fake.setExporting(true);
    pb::tick();
    assert(seekCount == 1);
    assert(exportStartCount == 1);
}
```

---

## What's next

- **Previous:** [Guide 1: Compatibility, HUD, Input & Camera Gating](01-compatibility-and-gating.md)
- **Next:** [Guide 3: Declarative State Sync & One-Shot Effects](03-sync-state-and-effects.md) — record and smoothly replay custom client-side state and one-shot effects with `Schema<T>`, `LocalVar<T>`, `ActorVar<T>`, `GlobalVar<T>`, and `Effect<T>`.
