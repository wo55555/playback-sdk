English | [简体中文](03-sync-state-and-effects.zh-CN.md)

# Guide 3: Declarative State Sync & One-Shot Effects

| Level | Estimated time | Prerequisites |
| --- | --- | --- |
| **Intermediate** | **15 minutes** | [Guide 2: Timeline & Lifecycle](02-timeline-and-lifecycle.md) |

**What you'll learn**
- How to pick between `LocalVar<T>`, `ActorVar<T>`, `GlobalVar<T>`, `Effect<T>`, and Core Channels (`StateChannel<T>` / `EventChannel<T>`).
- How to declare binary serialization, schema evolution (`.since()`), and sub-tick interpolation (`.lerp()`, `.lerpAngleDeg()`) in one `Schema<T>` block.
- How to sync live values with automatic deduplication and resolve interpolated replay values in one call.
- How to handle edge-triggered replay callbacks (`onReplayChange`) vs standalone one-shot `Effect<T>` / `Effect<void>`.

---

## Overview: choosing the right sync primitive

Use this decision table whenever your mod has **client-only state or effects** that aren't already carried by Minecraft network packets:

| Primitive | Scope | Semantics | Typical use cases |
| --- | --- | --- | --- |
| `LocalVar<T>` | Local player only (auto-remapped to `recordedPlayerRuntimeId` in replay) | Persistent state (chunk baselines + interpolation) | Local flashlight, zoom FOV, client emote, camera lean, weapon ADS progress |
| `ActorVar<T>` | Any actor (`actorId`) | Persistent state (chunk baselines + interpolation) | Per-actor client-computed glow, custom cape state, client-side wings |
| `GlobalVar<T>` | World-global (`kGlobalActorId = 0`) | Persistent state (chunk baselines + interpolation) | Custom shader preset, client weather override, cinematic fog/tint |
| `Effect<T>` / `Effect<void>` | Actor or global (`trigger` / `triggerGlobal`) | One-shot event (never snapshotted; catch-up skipped by default) | Click sound, muzzle flash, shockwave particle burst, screen shake |
| Core Channels: `StateChannel<T>` / `EventChannel<T>` | Any actor / global | Low-level timeline store (`range()`, `latestAt()`, custom raw `Codec`) | Custom multi-sample queries, custom splines, or full control over `Sample<T>` |

> [!NOTE]
> **Thread safety:** All declarative sync primitives (`LocalVar`, `ActorVar`, `GlobalVar`, `Effect`) run on the **client thread only**, matching their underlying core channels. To read resolved values on a render thread, bridge them with `RenderMirror<T>` in [Guide 4](04-render-thread-and-testing.md).

---

## Before you begin

Include `dist/playback_sdk.hpp` (or `<playback/sdk/sdk.hpp>`). Call `playback::sdk::tick()` once per client tick so pending channels register lazily—especially callback-only `Effect` instances.

All variables in this guide are **static-initialization safe** (safe as global or `static` objects) and non-copyable / non-movable.

---

## Step 1: Describe your data with `Schema<T>`

Instead of hand-writing `Writer` / `Reader` boilerplate, specialize `playback::sdk::Schema<T>` with `field(&T::member)` descriptors.

```cpp
#include "playback_sdk.hpp"

#include <cstdint>
#include <string>

struct FlashlightState {
    bool enabled = false;
    float brightness = 1.0f;
    float yawDeg = 0.0f;
    uint32_t colorRgb = 0xFFFFFFu; // Added in v2
    std::string mode = "spot";     // Added in v3

    bool operator==(FlashlightState const&) const = default;
};

template <>
struct playback::sdk::Schema<FlashlightState> {
    static constexpr uint32_t version = 3;    // Current write version (defaults to 1)
    static constexpr uint32_t minVersion = 1; // Oldest readable version (defaults to 1)

    static auto fields() {
        return std::tuple{
            field(&FlashlightState::enabled),                            // Step (default)
            field(&FlashlightState::brightness).lerp(),                  // Linear blend
            field(&FlashlightState::yawDeg).lerpAngleDeg(),              // Shortest-arc degrees
            field(&FlashlightState::colorRgb).varint().since(2, 0xFFFFFFu),
            field(&FlashlightState::mode).since(3, std::string{"spot"}),
        };
    }
};
```

> [!TIP]
> Define `bool operator==(T const&) const = default;` on your state structs. When `T` satisfies `std::equality_comparable`, `sync()` automatically calls `writeIfChanged()` and skips redundant disk writes whenever the value hasn't changed!

### Built-in `Codec<T>` support

`schema.hpp` provides built-in `Codec<T>` specializations out of the box for:
- Primitives: `bool`, `uint8_t`, `uint16_t`, `uint32_t`, `uint64_t`, `int8_t`, `int16_t`, `int32_t`, `int64_t`, `float`, `double`
- Strings & enums: `std::string`, any `enum` / `enum class` (encoded as its `std::underlying_type_t<E>`)
- Containers & wrappers: `std::array<T, N>`, `std::vector<T>` (`std::vector<uint8_t>` uses raw length-prefixed bytes), `std::optional<T>`
- Nested structs: any struct that also specializes `Schema<U>` or `Codec<U>`

### Field modifiers reference

| Modifier | Valid member types | Behavior |
| --- | --- | --- |
| `.step()` *(default)* | Any | Holds the current tick's value without blending |
| `.lerp()` | Floating-point, types with `Lerp<Member>`, or nested `Schema<Member>` | Smoothly blends between previous and current tick records |
| `.lerpAngleDeg()` | Floating-point | Shortest-arc angular blend across the `-180° / +180°` wrap boundary |
| `.lerpAngleRad()` | Floating-point | Shortest-arc angular blend across the `-π / +π` wrap boundary |
| `.varint()` | Integral (non-`bool`) | Encodes using compact LEB128 (`varuint`) or ZigZag LEB128 (`varint`) |
| `.since(v)` | Any | Present in records with `recordedVersion >= v`; older records default to `Member{}` |
| `.since(v, fallback)` | Any constructible from `fallback` | Present when `recordedVersion >= v`; older records receive `fallback` |

> [!IMPORTANT]
> **Append-only schema evolution:** When adding a field in version `N`, always append it to the tuple and mark it `.since(N, fallback)`. Never reorder or remove older fields without raising `minVersion`. Note that `fields` can be `static constexpr auto fields = std::tuple{ ... };` when all fallbacks are literal types, or `static auto fields()` when a fallback is non-`constexpr` (like `std::string`).

### Conditional interpolation with `Lerp<T>`

Per-field `.lerp()` always interpolates `brightness` even when `enabled` just flipped from `false` to `true`. If you need cross-field rules, specialize `playback::sdk::Lerp<T>`—`blend()` prefers `Lerp<T>` over per-field schema blending:

```cpp
template <>
struct playback::sdk::Lerp<FlashlightState> {
    static FlashlightState blend(FlashlightState const& prev, FlashlightState const& curr, float alpha) {
        if (!prev.enabled || !curr.enabled) {
            return curr; // Snap immediately when toggling on/off
        }
        FlashlightState out = curr;
        out.brightness = Lerp<float>::blend(prev.brightness, curr.brightness, alpha);
        out.yawDeg = lerpAngleDeg(prev.yawDeg, curr.yawDeg, alpha);
        return out;
    }
};
```

---

## Step 2: Sync and resolve state (`LocalVar`, `ActorVar`, `GlobalVar`)

Declare your synced variable with a mod-prefixed channel name (UTF-8, max 64 bytes). Its schema version is automatically inferred from `Schema<T>::version`.

```cpp
namespace pb = playback::sdk;

// Automatically uses version = Schema<FlashlightState>::version (3).
pb::LocalVar<FlashlightState> gFlashlight{"flashlight:state", {
    .onReplayChange = [](int64_t actorId, FlashlightState const& prev, FlashlightState const& curr) {
        // Fires ONLY on normal forward replay transitions (never during catch-up or baselines).
        if (prev.enabled != curr.enabled) {
            playClickSound(actorId);
        }
    },
    .onReset = []() {
        clearFlashlightVisualCache();
    },
    .interpolate = true, // Default; set false to force step sampling
}};

// 1. Client tick: record live local state (deduplicated automatically via operator==).
void onClientTick(int64_t liveLocalActorId, FlashlightState const& liveState) {
    pb::tick();
    gFlashlight.sync(liveLocalActorId, liveState);
}

// 2. Client-side visual update: seamlessly returns replayed value during replay, or liveState otherwise.
void updateFlashlightVisual(int64_t actorId, FlashlightState const& liveState, float frameAlpha) {
    FlashlightState const active = gFlashlight.resolve(actorId, liveState, frameAlpha);
    applyLightBeam(actorId, active);
}
```

### Method comparison across `LocalVar`, `ActorVar`, and `GlobalVar`

- **`LocalVar<T>`**:
  - `sync(liveLocalActorId, liveValue)` — writes under `liveLocalActorId` (Playback remaps it to `recordedPlayerRuntimeId`).
  - `sample(actorId, frameAlpha)` / `resolve(actorId, liveValue, frameAlpha)` — returns replayed data only when `actorId == State::recordedPlayerRuntimeId`.
  - `sampleLocal(frameAlpha)` / `resolveLocal(liveValue, frameAlpha)` — convenience overloads targeting `State::recordedPlayerRuntimeId` directly.
- **`ActorVar<T>`**:
  - `sync(actorId, liveValue)`, `sample(actorId, frameAlpha)`, `resolve(actorId, liveValue, frameAlpha)` — works for any actor ID.
- **`GlobalVar<T>`**:
  - `sync(liveValue)`, `sample(frameAlpha)`, `resolve(liveValue, frameAlpha)` — writes and reads under `kGlobalActorId` (`0`). Its `GlobalVarOptions<T>::onReplayChange` takes `(T const& prev, T const& curr)`.

---

## Step 3: Trigger one-shot `Effect<T>` and `Effect<void>`

When an action is a discrete event rather than continuous state (a ping, muzzle flash, camera shake, or sound without a state variable), use `Effect<T>`—or `Effect<>` (`Effect<void>`) when no payload is needed.

Write the handler **once**. `trigger()` runs it live (gated by `shouldPlayEffects()`) and records it; Playback runs the exact same handler during replay (and skips catch-up seeks automatically):

```cpp
struct PingEvent {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

template <>
struct playback::sdk::Schema<PingEvent> {
    static constexpr auto fields = std::tuple{
        field(&PingEvent::x),
        field(&PingEvent::y),
        field(&PingEvent::z),
    };
};

// Typed effect with payload
pb::Effect<PingEvent> gPingEffect{
    "mymod:ping",
    [](int64_t actorId, PingEvent const& ev) {
        spawnPingMarker(actorId, ev.x, ev.y, ev.z);
        playPingSound(ev.x, ev.y, ev.z);
    },
};

// Payloadless effect (Effect<void> / Effect<>)
pb::Effect<> gFlashEffect{
    "mymod:flash",
    [](int64_t actorId) {
        spawnMuzzleFlash(actorId);
    },
};

void onUserPressedPing(int64_t liveLocalId, float x, float y, float z) {
    // Plays live (if shouldPlayEffects()) AND records for replay!
    gPingEffect.trigger(liveLocalId, PingEvent{x, y, z});
}

void onWorldBellRang() {
    // World-global one-shot effect under kGlobalActorId.
    gFlashEffect.triggerGlobal();
}
```

> [!TIP]
> If your mod already played the live effect elsewhere and only wants to record it for replay, call `recordOnly(actorId, event)` or `recordOnlyGlobal(event)` instead of `trigger()`.

### Edge-driven `onReplayChange` vs standalone `Effect`

- Use **`VarOptions<T>::onReplayChange`** when the sound/effect is tied to a state transition (e.g., flashlight toggled `false -> true`). You avoid storing a duplicate event stream on disk, and chunk baselines / seek catch-up never double-fire it.
- Use **`Effect<T>`** when the event has no persistent state (e.g., recoil impulse, ping marker, firework pop) or can fire multiple times while state stays identical.

---

## Before & after: Manual channels vs Declarative sync

Comparing the same versioned, interpolated local state using manual Core Channels (`playback.hpp`) versus the Declarative Sync API (`schema.hpp` + `sync.hpp`):

<details>
<summary><b>Before (Manual Codec + StateChannel + sample() + interpolation)</b></summary>

```cpp
template <>
struct pb::Codec<LightState> {
    static void write(pb::Writer& w, LightState const& v) {
        w.boolean(v.on);
        w.f32(v.brightness);
    }
    static bool read(pb::Reader& r, LightState& out, uint32_t ver) {
        out.on = r.boolean();
        out.brightness = (ver >= 2) ? r.f32() : 1.0f;
        return r.ok();
    }
};

pb::StateChannel<LightState> gLight{"flashlight:light", 2};

void onTick(int64_t localId, LightState const& live) {
    gLight.writeIfChanged(localId, live);
}

LightState resolveLight(int64_t actorId, LightState const& live, float alpha) {
    auto const st = pb::state();
    if (!st || !st->isReplaying() || actorId != st->recordedPlayerRuntimeId) {
        return live;
    }
    auto const s = gLight.sample(actorId, st->interpolatedTick(alpha));
    if (!s) return live;
    if (s->previous && s->previous->value.on && s->current.value.on) {
        return {true, std::lerp(s->previous->value.brightness, s->current.value.brightness, s->alpha)};
    }
    return s->current.value;
}
```

</details>

**After (Declarative `Schema<T>` + `LocalVar<T>`):**

```cpp
template <>
struct pb::Schema<LightState> {
    static constexpr uint32_t version = 2;
    static constexpr auto fields = std::tuple{
        field(&LightState::on),
        field(&LightState::brightness).lerp().since(2, 1.0f),
    };
};

pb::LocalVar<LightState> gLight{"flashlight:light"};

void onTick(int64_t localId, LightState const& live) { gLight.sync(localId, live); }
LightState resolveLight(int64_t actorId, LightState const& live, float alpha) {
    return gLight.resolve(actorId, live, alpha);
}
```

---

## Common pitfalls

> [!WARNING]
> **Only calling `sync()` inside `if (isRecording())`.**
> Always call `var.sync(...)` on **every** client tick unconditionally. Calling it outside recording lets the underlying `writeIfChanged()` clear its deduplication cache automatically when a recording stops or restarts—otherwise the first tick of the next recording could be skipped!

> [!WARNING]
> **Forgetting `pb::tick()` when using `Effect` or `onReplayChange`.**
> If a replay starts before your mod ever calls `sync()` or `sample()`, a callback-only `Effect` or `onReplayChange` won't be registered until `pb::tick()` (or `ensureRegistered()`) runs on the client thread.

> [!NOTE]
> **Dropping down to `.channel()` when needed.**
> Every declarative sync variable exposes `.channel()` returning the underlying `StateChannel<T>&` or `EventChannel<T>&`, so you can always inspect `decodeErrors()`, `range()`, or `history()` without rewriting your mod.

---

## Verify with `FakePlayback`

Verify recording, deduplication, smooth sub-tick interpolation, and `onReplayChange` edge firing offline:

```cpp
#include <cassert>
#include <cmath>
#include <playback/sdk/sdk.hpp>
#include <playback/sdk/testing.hpp>

namespace pb = playback::sdk;

struct Beam {
    bool on = false;
    float yawDeg = 0.0f;
    bool operator==(Beam const&) const = default;
};

template <>
struct pb::Schema<Beam> {
    static constexpr auto fields = std::tuple{
        field(&Beam::on),
        field(&Beam::yawDeg).lerpAngleDeg(),
    };
};

void testSyncAndInterpolation() {
    pb::testing::FakePlayback fake;
    fake.setLocalPlayer(/*live=*/10, /*replay=*/77);

    int toggleCount = 0;
    pb::LocalVar<Beam> beam{"demo:beam", {
        .onReplayChange = [&](int64_t actorId, Beam const& prev, Beam const& curr) {
            assert(actorId == 77);
            if (prev.on != curr.on) ++toggleCount;
        },
    }};

    // Record across ticks 0..2 (350° -> 10° wraps across 0° via shortest arc).
    fake.setRecording(true);
    fake.setCurrentTick(0); beam.sync(10, Beam{false, 350.0f});
    fake.setCurrentTick(1); beam.sync(10, Beam{true,  350.0f});
    fake.setCurrentTick(2); beam.sync(10, Beam{true,   10.0f});
    fake.setRecording(false);

    // Replay and sample halfway between tick 1 and tick 2.
    fake.setReplay(true);
    fake.replayAll();
    fake.setCurrentTick(1);
    fake.setTickAlpha(0.5f);

    Beam const mid = beam.resolveLocal(Beam{}, 0.0f);
    assert(mid.on);
    assert(std::fabs(mid.yawDeg - 360.0f) < 1e-3f || std::fabs(mid.yawDeg) < 1e-3f);
    assert(toggleCount == 1); // Fired once on tick 0 -> tick 1 transition
}
```

---

## What's next

- **Previous:** [Guide 2: Timeline Clock & Session Lifecycle](02-timeline-and-lifecycle.md)
- **Next:** [Guide 4: Cross-Thread Rendering & Offline Unit Testing](04-render-thread-and-testing.md) — publish resolved state lock-free to render threads with `RenderMirror<T>` and build a thorough `FakePlayback` test suite.
