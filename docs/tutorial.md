English | [简体中文](tutorial.zh-CN.md)

# Step-by-Step Tutorial (V1)

This tutorial takes a client-side flashlight mod from zero Playback support (`step0`) to full recording, replay, smooth interpolation, and format migration (`step5`).

Every step is a complete, compiling file under [examples/tutorial/](../examples/tutorial/) built against the single generated header `dist/playback_sdk.hpp` and a tiny stand-in game API ([game.hpp](../examples/tutorial/game.hpp)). Each step has its own runnable test target built from [tests/tutorial.cpp](../tests/tutorial.cpp):

```bash
xmake run tutorial-step0   # through tutorial-step5
```

All steps run a 10-tick timeline where the light turns on at tick 3 and off at tick 7, for both the local player (`kLocal`, replayed as `kReplayPlayer`) and another player driven by `FlashlightPacket` (`kRemote`).

> **Looking for the faster L2 High-Level SDK path?** Steps 0–5 below teach the L1 foundation (`Codec<T>`, `StateChannel<T>`, `sample()`, `std::lerp`) under the hood. Once you understand the model—or if you want to skip manual serialization and interpolation boilerplate—see [Guide 3: Declarative State Sync & One-Shot Effects](guides/03-sync-state-and-effects.md) and [examples/high_level/main.cpp](../examples/high_level/main.cpp) (`xmake run high-level-example`), where `Schema<T>`, `LocalVar<T>`, and `Effect<T>` automate `Codec`, `sample()`, `lerp()`, and replay edge callbacks.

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
    auto const pb = playback::sdk::state();
    if (pb && pb->isRecording()) {
        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
    }
}
```

> **Tip:** If `Light` defines `operator==`, you can replace `state()` + `write()` with a single `gLightChannel.writeIfChanged(game::localPlayer(), Light{gLocalOn})` call **every client tick** (not only while recording) so stopping or restarting a recording automatically clears the deduplication cache (shown in [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp)).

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

## Next

- Explore the [Learning Hub & Topic Guides](guides/README.md) (Guides 01–04) and [examples/high_level/main.cpp](../examples/high_level/main.cpp) to adopt the declarative L2 API (`Schema<T>`, `LocalVar<T>`, `ActorVar<T>`, `GlobalVar<T>`, `Effect<T>`, `TimelineClock`, `observeSession()`, `RenderMirror<T>`).
- Read the [Integration Guide](integration.md) for the complete L1 & L2 reference, thread-safety rules, `EventChannel<T>`, `registerPendingChannels()` for callback-only channels, `writeIfChanged()`, HUD visibility (`shouldShowModHud()`), chunk baselines, late-join catch-up, and unit testing with `FakePlayback`.
