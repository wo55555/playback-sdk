English | [简体中文](tutorial.zh-CN.md)

# Step-by-Step Tutorial

This tutorial takes a client-side flashlight mod from zero Playback support (`step0`) to full recording, replay, smooth interpolation, and format migration (`step5`).

Every step is a complete, compiling file under [examples/tutorial/](../examples/tutorial/) built against the single header `playback.hpp` and a tiny stand-in game API ([game.hpp](../examples/tutorial/game.hpp)). Each step has its own runnable test target built from [tests/tutorial.cpp](../tests/tutorial.cpp):

```bash
xmake run tutorial-step0   # through tutorial-step5
```

All steps run a 10-tick timeline where the light turns on at tick 3 and off at tick 7, for both the local player (`kLocal`, replayed as `kReplayPlayer`) and another player driven by `FlashlightPacket` (`kRemote`).

## Step 0: The Original Mod

Source: [examples/tutorial/step0_original.cpp](../examples/tutorial/step0_original.cpp).

The local player's flashlight is client-only (`gLocalOn`, toggled by a keypress and never sent to the server). Other players' lights arrive from the server in `FlashlightPacket` and are stored in `gRemoteOn`.

```cpp
#include "game.hpp"

#include <unordered_map>

namespace {

bool gLocalOn = false;
std::unordered_map<game::ActorId, bool> gRemoteOn;

} // namespace

void onEnable() {}

void onKeyPress(game::Key key) {
    if (key == game::Key::Flashlight) {
        gLocalOn = !gLocalOn;
        game::playSound("flashlight.click", game::localPlayer());
    }
}

void onFlashlightPacket(game::FlashlightPacket const& packet) {
    gRemoteOn[packet.actor] = packet.on;
    game::playSound("flashlight.click", packet.actor);
}

void onClientTick() {}

void onRenderFrame(float /*frameAlpha*/) {
    for (game::ActorId const actor : game::players()) {
        bool const on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        game::renderLight(actor, on);
    }
}
```

Why this breaks in a replay:

- Playback records `FlashlightPacket` automatically, so other players' lights replay on their own.
- When you seek a replay, Playback replays every packet up to the seek target at once to rebuild state, so `onFlashlightPacket` plays every click sound in one burst.
- The local player's light was never sent as a packet, so Playback has no record of it.

**Effect in a replay after this step:** Other players' lights replay from the recorded packets; the recorded player's own light stays off; seeking plays every click up to the new position at once.

**Verification (`xmake run tutorial-step0`):** Checks that live play works without Playback, nothing is written during recording, `kRemote` replays and clicks while `kReplayPlayer` stays off and silent, and a backward seek replays `kRemote`'s click sound.

## Step 1: Add the SDK

Source: [examples/tutorial/step1_dependency.cpp](../examples/tutorial/step1_dependency.cpp).

Copy `include/playback/sdk/playback.hpp` into the mod's source tree (it is the only file needed; it embeds the C ABI) and include it:

```diff
 #include "game.hpp"
+#include "playback.hpp" // step 1
 
 #include <unordered_map>
```

Declare Playback as an optional dependency in the mod's LeviLamina `manifest.json`:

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

Why: Listing `"playback"` in `optionalDependencies` ensures Playback loads before your mod when installed, while your mod still loads normally when Playback is absent. Nothing is linked against `playback.dll`, and players do not install the SDK.

**Effect in a replay after this step:** Identical behaviour with or without Playback installed.

**Verification (`xmake run tutorial-step1`):** Runs the same assertions as step 0 with `playback.hpp` compiled in, confirming `playback::sdk::state()` returns `std::nullopt` when Playback is absent and live behaviour is unchanged.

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

Why: During a seek (and initial snapshot load), Playback fast-forwards recorded packets with `isCatchingUp()` set to `true`. `gRemoteOn[packet.actor] = packet.on` still runs so state rebuilds accurately, while one-shot effects like sounds, particles, and screens stay silent. When Playback is not installed, `isCatchingUp()` returns `false`.

If your mod has no client-only state, stop here.

**Effect in a replay after this step:** Seeking still restores other players' lights, but plays no clicks.

**Verification (`xmake run tutorial-step2`):** Checks that during the simulated backward seek to tick 5 (with `fake.state().isCatchingUp = true`), `kRemote`'s light is still restored to on while `clicks(kRemote)` is `0`.

## Step 3: Record the Local Player's Light

Source: [examples/tutorial/step3_record.cpp](../examples/tutorial/step3_record.cpp).

Define a payload struct `Light`, specialize `playback::sdk::Codec<Light>`, declare a static `Channel<Light>`, and write the local light each tick while recording:

```diff
 namespace {
 
+// step 3: what one record holds.
+struct Light {
+    bool on = false;
+};
+
+} // namespace
+
+// step 3: how a record is stored. Keep the byte layout fixed once released (step 5 shows how to extend it).
+template <>
+struct playback::sdk::Codec<Light> {
+    static void write(Writer& w, Light const& v) { w.putBool(v.on); }
+    static bool read(Reader& r, Light& v) {
+        v.on = r.getBool();
+        return r.ok();
+    }
+};
+
+namespace {
+
 bool gLocalOn = false;
 std::unordered_map<game::ActorId, bool> gRemoteOn;
 
+// step 3: a static channel is safe; it registers itself on first use and needs no cleanup.
+playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1};
+
 } // namespace
```

```diff
-void onClientTick() {}
+void onClientTick() {
+    // step 3: one state() call per tick. It also registers gLightChannel, which must happen before a
+    // replay starts for records to be delivered. Without Playback it returns nullopt.
+    auto const pb = playback::sdk::state();
+    // step 3: write every tick. Writing only on change is not simpler: it also needs a write when a
+    // recording starts or resumes, or a replay of that recording has no value until the next toggle.
+    // One byte per tick is cheap; for large state, write on change plus at recording start.
+    if (pb && pb->isRecording) {
+        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
+    }
+}
```

Why:

- A static `Channel` is safe: its constructor never calls `playback.dll`, it registers automatically on first use (including when `state()` is called), and its destructor skips unregistering during process exit.
- Calling `state()` every client tick registers `gLightChannel` before any replay begins, even in a session that only replays without recording.
- Passing `game::localPlayer()` lets Playback rewrite that actor ID to `recordedPlayerRuntimeId` in the replay.
- A 1-byte record every tick is tiny and avoids tracking recording-start snapshots; for larger payloads, write on change plus once when recording starts (see [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp)).

**Effect in a replay after this step:** The recording now holds the local player's light for every tick; the replay does not show it yet.

**Verification (`xmake run tutorial-step3`):** Checks that `fake.writes()` has 10 records (ticks 0 through 9), each stored under `kReplayPlayer`, and each decodes to `kTimeline[tick]`. In replay, `kReplayPlayer` is still off and silent.

## Step 4: Replay the Recorded Light and Clicks

Source: [examples/tutorial/step4_replay.cpp](../examples/tutorial/step4_replay.cpp).

Attach an `.onRecord` callback at channel definition to replay the click sound on transitions, and query `gLightChannel.sample()` in `onRenderFrame`:

```diff
 // step 3: a static channel is safe; it registers itself on first use and needs no cleanup.
-playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1};
-
+playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1, {
+    // step 4: replay the recorded player's click. A seek redelivers many records at once as catch-up; no sound for those.
+    .onRecord = [](playback::sdk::Record<Light> const& rec) {
+        auto const prev = gLightChannel.latest(rec.actor, rec.tick - 1);
+        if (!rec.catchUp && prev && prev->value.on != rec.value.on) {
+            game::playSound("flashlight.click", rec.actor);
+        }
+    },
+}};
 } // namespace
```

```diff
-void onRenderFrame(float /*frameAlpha*/) {
+void onRenderFrame(float frameAlpha) {
+    auto const pb = playback::sdk::state(); // step 4
     for (game::ActorId const actor : game::players()) {
-        bool const on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
+        bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
+        // step 4: in a replay, actors with records (the recorded player) use them; others keep live state.
+        if (pb && pb->isReplayActive) {
+            if (auto const s = gLightChannel.sample(actor, playback::sdk::replayTick(*pb, frameAlpha))) {
+                on = s->current.value.on;
+            }
+        }
         game::renderLight(actor, on);
     }
 }
```

Why:

- Installing `.onRecord` in the channel definition avoids static initialization order issues. Because the channel stores each record before calling `onRecord`, checking `gLightChannel.latest(rec.actor, rec.tick - 1)` compares against the prior tick's state and plays the click only on non-catch-up toggles.
- `sample(actor, replayTick(*pb, frameAlpha))` returns `std::nullopt` for actors with no channel records (such as remote players driven by `FlashlightPacket`), so those actors keep using `gRemoteOn`. For `kReplayPlayer`, `s->current.value.on` supplies the recorded light.
- On a backward seek, Playback resets the channel (clearing its store automatically) and redelivers records up to the target with `rec.catchUp == true`. Because the mod only reads the channel's store, it does not need an `onReset` callback.

**Effect in a replay after this step:** The recorded player's light and clicks appear in the replay; after a backward seek they are rebuilt silently and the mod clears nothing.

**Verification (`xmake run tutorial-step4`):** Steps through the 10-tick replay with `fake.advanceTick()`, checking that `kReplayPlayer`'s light matches `kTimeline` across all 10 ticks, 2 clicks play during normal replay, `fake.reset()` clears old records, and catch-up redelivery restores tick 5 (on) and tick 8 (off) with 0 clicks.

## Step 5: Smooth Interpolation and Version Migration

Source: [examples/tutorial/step5_advanced.cpp](../examples/tutorial/step5_advanced.cpp).

The flashlight beam now dims by `0.1f` per tick down to `0.2f` while on. Add `brightness` to `Light`, bump the channel version to `2`, switch `Codec<Light>::read` to the 3-argument versioned overload so v1 recordings still load, and blend from `s->previous` to `s->current` with `std::lerp`:

```diff
 #include "game.hpp"
 #include "playback.hpp" // step 1
 
+#include <algorithm>
+#include <cmath>
+#include <cstdint>
 #include <unordered_map>
```

```diff
 // step 3: what one record holds.
 struct Light {
     bool on = false;
+    float brightness = 1.0f; // step 5: added in channel version 2
 };
 
 } // namespace
 
 // step 3: how a record is stored. Keep the byte layout fixed once released (step 5 shows how to extend it).
 template <>
 struct playback::sdk::Codec<Light> {
-    static void write(Writer& w, Light const& v) { w.putBool(v.on); }
-    static bool read(Reader& r, Light& v) {
+    static void write(Writer& w, Light const& v) {
+        w.putBool(v.on);
+        w.putF32(v.brightness); // step 5
+    }
+    // step 5: the version parameter makes the channel accept records of every version, not only its own.
+    static bool read(Reader& r, Light& v, uint32_t version) {
         v.on = r.getBool();
+        v.brightness = version >= 2 ? r.getF32() : 1.0f; // step 5: version 1 records have no brightness
         return r.ok();
     }
 };
 
 namespace {
 
 bool gLocalOn = false;
+float gLocalBrightness = 1.0f; // step 5
 std::unordered_map<game::ActorId, bool> gRemoteOn;
 
 // step 3: a static channel is safe; it registers itself on first use and needs no cleanup.
-playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1, {
+playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 2, { // step 5: version 2
```

```diff
 void onKeyPress(game::Key key) {
     if (key == game::Key::Flashlight) {
         gLocalOn = !gLocalOn;
+        gLocalBrightness = 1.0f; // step 5
         game::playSound("flashlight.click", game::localPlayer());
     }
 }
 
+// step 5: other players need no channel: Playback replays FlashlightPacket to this handler.
+// Write them to the channel too only if they had state the packet does not carry.
 void onFlashlightPacket(game::FlashlightPacket const& packet) {
```

```diff
 void onClientTick() {
+    if (gLocalOn) {
+        gLocalBrightness = (std::max)(0.2f, gLocalBrightness - 0.1f); // step 5: the beam fades while on
+    }
     // step 3: one state() call per tick. It also registers gLightChannel, which must happen before a
     // replay starts for records to be delivered. Without Playback it returns nullopt.
     auto const pb = playback::sdk::state();
     // step 3: write every tick. Writing only on change is not simpler: it also needs a write when a
     // recording starts or resumes, or a replay of that recording has no value until the next toggle.
     // One byte per tick is cheap; for large state, write on change plus at recording start.
     if (pb && pb->isRecording) {
-        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
+        gLightChannel.write(game::localPlayer(), Light{gLocalOn, gLocalBrightness}); // step 5
     }
 }
 
 void onRenderFrame(float frameAlpha) {
     auto const pb = playback::sdk::state(); // step 4
     for (game::ActorId const actor : game::players()) {
         bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
+        float brightness = actor == game::localPlayer() ? gLocalBrightness : 1.0f; // step 5
         // step 4: in a replay, actors with records (the recorded player) use them; others keep live state.
         if (pb && pb->isReplayActive) {
             if (auto const s = gLightChannel.sample(actor, playback::sdk::replayTick(*pb, frameAlpha))) {
                 on = s->current.value.on;
+                brightness = s->current.value.brightness; // step 5
+                // step 5: blend from the previous tick's record, one tick behind like entities; alpha is how far
+                // this frame is into the tick.
+                if (s->previous && s->previous->value.on == on) {
+                    brightness = std::lerp(s->previous->value.brightness, brightness, s->alpha);
+                }
             }
         }
-        game::renderLight(actor, on);
+        game::renderLight(actor, on, brightness); // step 5
     }
 }
```

Why:

- `sample()` returns `current` (latest record at or before `floor(t)`), `previous` (the latest record before `current`, set only when `current.tick == floor(t)`; otherwise `nullptr`, meaning nothing changed during that tick so the value holds, or `current` is the actor's first record), and `alpha` (`t - floor(t)` in `[0, 1)`). Blending from `previous` to `current` is one tick behind, matching vanilla entities, because Playback delivers tick `N`'s records right before the clock advances from `N` to `N + 1`. Guarding on `s->previous && s->previous->value.on == on` avoids blending across an on/off transition.
- Adding the `uint32_t version` parameter to `Codec<Light>::read` tells `Channel` to pass records of every version into `read()` instead of dropping mismatches, so v1 recordings default `brightness` to `1.0f`.

**Effect in a replay after this step:** Brightness fades smoothly between ticks; recordings made before brightness existed (v1) still load at full brightness.

**Verification (`xmake run tutorial-step5`):** Uses `fake.advanceTick()` to step through the replay in real delivery order, checking brightness at every half tick (`tick + 0.5`): `1.0` before switch-on, `0.9` at tick `3.5` (no blend across switch-on), then `0.85`, `0.75`, `0.65` at ticks `4.5`, `5.5`, `6.5` (one tick behind between ticks `3->4`, `4->5`, `5->6`), and `1.0` once off. Also delivers a v1 1-byte record (`putBool(true)`) and verifies it decodes as on with `brightness == 1.0f`.

## Next

Read the [Integration Guide](integration.md) for full details on channel options, write-on-change patterns, actor ID rules, timing, unit testing with `FakePlayback`, and known limitations.
