English | [简体中文](tutorial.zh-CN.md)

# Step-by-Step Tutorial: Making a Mod Replay-Ready

This tutorial takes a client-side flashlight mod from zero Playback support (`Step 0`) to full recording, replay, smooth sub-tick interpolation, and format migration (`Step 5`), then rewrites the same v2 mod with the Declarative & Runtime API in ~25 lines (`Step 6`).

Steps 0–5 are complete, compiling files under [examples/tutorial/](../examples/tutorial/) built against the single generated header `dist/playback_sdk.hpp` and a tiny stand-in game API ([game.hpp](../examples/tutorial/game.hpp)). Each step has its own runnable target built from [tests/tutorial.cpp](../tests/tutorial.cpp), and Step 6 connects to the runnable high-level showcase ([examples/high_level/main.cpp](../examples/high_level/main.cpp)):

```bash
xmake run tutorial-step0       # through tutorial-step5
xmake run high-level-example   # full Declarative & Runtime API showcase
```

All tutorial steps run the same 10-tick timeline where the light turns on at tick 3 and off at tick 7, for both the local player (`kLocal`, replayed as `kReplayPlayer`) and another player driven by `FlashlightPacket` (`kRemote`).

## Tutorial Roadmap

| Step | What It Adds | Key APIs | Runnable `xmake` Target |
| --- | --- | --- | --- |
| **Step 0** | Original client-only flashlight mod (baseline) | None | `tutorial-step0` |
| **Step 1** | Vendor single-header SDK & optional dependency | `dist/playback_sdk.hpp`, `manifest.json` | `tutorial-step1` |
| **Step 2** | Silence seek catch-up click bursts | `isCatchingUp()`, `shouldPlayEffects()` | `tutorial-step2` |
| **Step 3** | Record local flashlight state | `Codec<T>`, `StateChannel<T>`, `registerPendingChannels()`, `state()`, `write()` | `tutorial-step3` |
| **Step 4** | Replay local state & toggle clicks | `.onRecord`, `latestAt()`, `sample()`, `interpolatedTick()` | `tutorial-step4` |
| **Step 5** | Format migration (v1 -> v2) & sub-tick blending | Versioned `Codec::read`, `std::lerp` | `tutorial-step5` |
| **Step 6** | Simplify v2 mod with Declarative & Runtime API | `Schema<T>`, `Lerp<T>`, `LocalVar<T>`, `tick()` | `high-level-example` |

> [!TIP]
> Steps 0–5 build the flashlight mod with the Core Channel primitives (`StateChannel<T>`, `Codec<T>`, `sample()`) so you understand exactly how Playback records, snapshots, and replays mod data. **Step 6** then shows how the Declarative & Runtime API (`Schema<T>`, `LocalVar<T>`) cuts that same v2 implementation down to ~25 lines—or you can jump straight to [Guide 3: Declarative State Sync & One-Shot Effects](guides/03-sync-state-and-effects.md).

## Step 0: The Original Mod

Source: [examples/tutorial/step0_original.cpp](../examples/tutorial/step0_original.cpp).

The local player's flashlight is client-only (`gLocalOn`, toggled by a keypress and never sent to the server). Other players' lights arrive from the server in `FlashlightPacket` and are stored in `gRemoteOn`.

Why this breaks in a replay:

- Playback records `FlashlightPacket` automatically, so other players' lights replay on their own.
- When you seek a replay, Playback fast-forwards packets up to the seek target to rebuild state, so `onFlashlightPacket` plays every click sound in one burst.
- The local player's light was never sent as a packet, so Playback has no record of it.

## Step 1: Add the Single Header

Source: [examples/tutorial/step1_dependency.cpp](../examples/tutorial/step1_dependency.cpp).

Copy `dist/playback_sdk.hpp` into the mod's source tree and include it:

```diff
 #include "game.hpp"
+#include "playback_sdk.hpp" // step 1
```

Declare Playback as an optional dependency in `manifest.json`:

```json
{
    "name": "flashlight",
    "entry": "flashlight.dll",
    "version": "1.0.0",
    "type": "native",
    "platform": "client",
    "optionalDependencies": [{ "name": "playback" }]
}
```

## Step 2: Silence One-Shot Effects During Seek Catch-Up

Source: [examples/tutorial/step2_catch_up.cpp](../examples/tutorial/step2_catch_up.cpp).

Wrap the click sound inside `onFlashlightPacket` with `!playback::sdk::isCatchingUp()`:

```diff
 void onFlashlightPacket(game::FlashlightPacket const& packet) {
     gRemoteOn[packet.actor] = packet.on;
-    game::playSound("flashlight.click", packet.actor);
+    if (!playback::sdk::isCatchingUp()) { // step 2: false without Playback
+        game::playSound("flashlight.click", packet.actor);
+    }
 }
```

> [!TIP]
> `playback::sdk::shouldPlayEffects()` is a semantic helper wrapping `!playback::sdk::isCatchingUp()` (and likewise returns `true` when Playback is absent). Prefer `shouldPlayEffects()` in new code for clearer intent.

## Step 3: Record Local State with `StateChannel<T>`

Source: [examples/tutorial/step3_record.cpp](../examples/tutorial/step3_record.cpp).

Define `Light`, specialize `Codec<Light>` using `Writer::boolean` / `Reader::boolean`, declare a static `playback::sdk::StateChannel<Light>`, and write each client tick while recording:

```cpp
struct Light {
    bool on = false;
};

template <>
struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) { w.boolean(v.on); }
    static bool read(Reader& r, Light& v) {
        v.on = r.boolean();
        return r.ok();
    }
};

playback::sdk::StateChannel<Light> gLightChannel{"flashlight:light", 1};

void onClientTick() {
    playback::sdk::registerPendingChannels();
    auto const pb = playback::sdk::state();
    if (pb && pb->isRecording()) {
        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
    }
}
```

Why `registerPendingChannels()` matters: `playback::sdk::state()` is pure read-only and never registers channels. Calling `registerPendingChannels()` on the client thread ensures static channels are registered with Playback before a replay begins, even if `write()` has never been called in the current session.

> [!TIP]
> If `Light` defines `operator==`, you can replace `state()` + `write()` with a single `gLightChannel.writeIfChanged(game::localPlayer(), Light{gLocalOn})` call **every client tick** (not only while recording) so stopping or restarting a recording automatically clears the deduplication cache (shown in [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp)).

## Step 4: Replay Local State and Toggle Clicks

Source: [examples/tutorial/step4_replay.cpp](../examples/tutorial/step4_replay.cpp).

Attach an `.onRecord` callback on `gLightChannel` (ignoring `rec.isCatchUp` and `rec.isBaseline`), and sample the channel during replay in `onRenderFrame` using `pb->interpolatedTick(frameAlpha)`:

```cpp
playback::sdk::StateChannel<Light> gLightChannel{
    "flashlight:light",
    1,
    {
        .onRecord = [](playback::sdk::Record<Light> const& rec) {
            auto const prev = gLightChannel.latestAt(rec.actorRuntimeId, rec.tick - 1);
            if (!rec.isCatchUp && !rec.isBaseline && prev && prev->value.on != rec.value.on) {
                game::playSound("flashlight.click", rec.actorRuntimeId);
            }
        },
    }
};

void onRenderFrame(float frameAlpha) {
    auto const pb = playback::sdk::state();
    for (game::ActorId const actor : game::players()) {
        bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        if (pb && pb->isReplaying()) {
            if (auto const s = gLightChannel.sample(actor, pb->interpolatedTick(frameAlpha))) {
                on = s->current.value.on;
            }
        }
        game::renderLight(actor, on);
    }
}
```

Two details make this work cleanly:

- **Why filter `rec.isCatchUp` and `rec.isBaseline`:** During a seek, Playback fast-forwards historical records (`isCatchUp`) and injects chunk-boundary snapshots (`isBaseline`) so state stays accurate after any jump. Ignoring both prevents a burst of stale click sounds on seeks and chunk boundaries.
- **Automatic actor ID remapping:** Playback automatically remaps the recorded local player's runtime ID to the replay entity's runtime ID (`kReplayPlayer`), so `gLightChannel.sample(actor, ...)` matches the replayed player directly while remote players keep using their `FlashlightPacket` state.

## Step 5: Format Migration (v1 -> v2) and Sub-Tick Interpolation

Source: [examples/tutorial/step5_advanced.cpp](../examples/tutorial/step5_advanced.cpp).

Bump the channel version to `2`, add `float brightness` using `Writer::f32` / `Reader::f32` with a 3-argument versioned `read(Reader&, Light&, uint32_t version)` so v1 replays still load with `brightness = 1.0f`, and blend smoothly between `s->previous` and `s->current` across the current single tick (`s->alpha` is the fraction within `[floor(t), floor(t) + 1)`):

```cpp
template <>
struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) {
        w.boolean(v.on);
        w.f32(v.brightness);
    }
    static bool read(Reader& r, Light& v, uint32_t version) {
        v.on = r.boolean();
        v.brightness = version >= 2 ? r.f32() : 1.0f;
        return r.ok();
    }
};
```

In `onRenderFrame`:

```cpp
if (pb && pb->isReplaying()) {
    if (auto const s = gLightChannel.sample(actor, pb->interpolatedTick(frameAlpha))) {
        on = s->current.value.on;
        brightness = s->current.value.brightness;
        if (s->previous && s->previous->value.on == on) {
            brightness = std::lerp(s->previous->value.brightness, brightness, s->alpha);
        }
    }
}
```

Checking `s->previous->value.on == on` prevents brightness from blending across an on/off transition: while the beam stays on (or stays off), brightness fades smoothly across ticks in slow motion and video export, but the moment the switch flips, brightness snaps immediately instead of fading across the toggle edge.

## Step 6: Simplifying with `Schema<T>` and `LocalVar<T>`

Once you understand the Core Channel model from Steps 3–5, you can replace the manual `Codec<Light>`, `StateChannel<Light>`, `registerPendingChannels()`, `latestAt()`, `sample()`, and `std::lerp` boilerplate with `Schema<Light>`, `Lerp<Light>`, and `LocalVar<Light>` from the Declarative & Runtime API:

```cpp
struct Light {
    bool on = false;
    float brightness = 1.0f;
    bool operator==(Light const&) const = default;
};

template <>
struct playback::sdk::Schema<Light> {
    static constexpr uint32_t version = 2;
    static constexpr auto fields = std::tuple{
        field(&Light::on),
        field(&Light::brightness).since(2, 1.0f).lerp(),
    };
};

// Optional: override default per-field blending so brightness snaps across on/off edges.
template <>
struct playback::sdk::Lerp<Light> {
    static Light blend(Light const& prev, Light const& curr, float alpha) noexcept {
        return prev.on == curr.on
            ? Light{curr.on, Lerp<float>::blend(prev.brightness, curr.brightness, alpha)}
            : curr;
    }
};

playback::sdk::LocalVar<Light> gLight{
    "flashlight:light",
    {
        .onReplayChange = [](int64_t actor, Light const& prev, Light const& curr) {
            if (prev.on != curr.on) {
                game::playSound("flashlight.click", actor);
            }
        },
    }
};

void onClientTick() {
    if (gLocalOn) {
        gLocalBrightness = (std::max)(0.2f, gLocalBrightness - 0.1f);
    }
    playback::sdk::tick();
    gLight.sync(game::localPlayer(), Light{gLocalOn, gLocalBrightness});
}

void onRenderFrame(float frameAlpha) {
    for (game::ActorId const actor : game::players()) {
        Light const live = actor == game::localPlayer()
            ? Light{gLocalOn, gLocalBrightness}
            : Light{gRemoteOn[actor], 1.0f};
        Light const light = gLight.resolve(actor, live, frameAlpha);
        game::renderLight(actor, light.on, light.brightness);
    }
}
```

Everything from Step 5 still holds—with far less code:

- `Schema<Light>` generates the v2 `Codec<Light>` automatically (filling `brightness = 1.0f` for v1 records via `.since(2, 1.0f)`), and `LocalVar<Light>` automatically picks up `Schema<Light>::version`.
- `Lerp<Light>` preserves the exact edge-aware brightness blend; if you did not need the `prev.on == curr.on` guard, `.lerp()` on `brightness` alone would blend it with zero `Lerp<Light>` specialization.
- `onReplayChange` runs only on normal forward replay changes (catch-up and baseline records are filtered automatically) and supplies both `prev` and `curr`.
- `playback::sdk::tick()` handles `registerPendingChannels()` and session observers; `sync()` deduplicates writes via `operator==`; `resolve()` returns the interpolated replay value for the recorded player and falls back to `live` for remote players or when not replaying.

To see and run a full working example—adding `TimelineClock`, `Effect<void>`, `observeSession()`, and `RenderMirror<T>`—inspect [examples/high_level/main.cpp](../examples/high_level/main.cpp) and run:

```bash
xmake run high-level-example
```

## Next Steps

- **[Learning Hub & Topic Guides](guides/README.md)** (Guides 01–04) — adopt the full Declarative & Runtime API (`shouldRenderModHud()`, `TimelineClock`, `observeSession()`, `LocalVar<T>` / `ActorVar<T>` / `GlobalVar<T>`, `Effect<T>`, and `RenderMirror<T>`).
- **[Integration Guide](integration.md)** — full C++20 reference covering Declarative & Runtime APIs and Core Channels, thread-safety rules, `EventChannel<T>`, chunk baselines, late-join catch-up, unit testing with `FakePlayback`, and troubleshooting.
- **[C ABI Reference](abi.md)** — `playback_acquire_api`, `PlaybackApiV1`, struct layouts, lifetimes, and compatibility guarantees for C, Rust, and FFI consumers.
