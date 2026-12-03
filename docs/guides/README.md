English | [简体中文](README.zh-CN.md)

# Playback SDK Learning Hub

Welcome to the Playback SDK developer guides. These progressive, topic-based guides show you how to make your Minecraft Bedrock (LeviLamina) client mod work seamlessly with Playback—from 5-minute HUD/input gating with zero channels to declarative state sync, smooth sub-tick interpolation, cross-thread rendering, and offline unit testing.

> [!TIP]
> **Only integrate what your mod needs.** Most HUD, camera, hotkey, and packet-driven mods finish in [Guide 1](01-compatibility-and-gating.md) without registering a single data channel.

## Choose your integration path

Find the row that best matches your mod and jump straight to the right guide:

| Mod type | What you want | Start here | Minimum code needed |
| --- | --- | --- | --- |
| **HUD / ImGui / overlay mod** | Hide overlays when Playback hides mod HUDs or in freecam/export; follow the watched player in first-person replay | [Guide 1: Compatibility & Gating](01-compatibility-and-gating.md) | `shouldRenderModHud()` + `viewActorId(liveLocalId)` |
| **Freecam / Zoom / hotkey mod** | Yield player controls and camera ownership during replay, camera preview, and video export | [Guide 1: Compatibility & Gating](01-compatibility-and-gating.md) | `allowsPlayerInput()` + `allowsCameraControl()` |
| **Server-packet mod with sounds/particles** | Prevent burst sounds/particles when seeking a replay | [Guide 1: Compatibility & Gating](01-compatibility-and-gating.md) | `if (shouldPlayEffects())` |
| **Animation / cape physics / particle emitter mod** | Respect slow-mo, pause, seek, and offline frame export; reset trails on seek or replay exit | [Guide 2: Timeline & Lifecycle](02-timeline-and-lifecycle.md) | `TimelineClock` + `observeSession()` + `tick()` |
| **Client-only local player state** (flashlight, zoom state, emote, client toggle) | Record local state and replay it on the recorded player with sub-tick interpolation | [Guide 3: Sync State & Effects](03-sync-state-and-effects.md) | `Schema<T>` + `LocalVar<T>` |
| **Per-actor or world-global client visuals** (custom shaders, weather, actor glows) | Record per-actor or global state, or trigger one-shot client effects without server packets | [Guide 3: Sync State & Effects](03-sync-state-and-effects.md) | `ActorVar<T>`, `GlobalVar<T>`, or `Effect<T>` |
| **Render-thread / GPU hook mod** | Read resolved replay state safely from a render or worker thread without data races | [Guide 4: Render Thread & Testing](04-render-thread-and-testing.md) | `RenderMirror<T>` (`publish()` -> `tryLoad()`) |
| **C / Rust / FFI consumer** | Talk directly to `playback_acquire_api` over the stable C ABI | [ABI Reference](../abi.md) | `include/playback/sdk/abi.h` |

## SDK architecture

Playback SDK is organized into three clean layers. C++20 mods can either vendor the single generated header (`dist/playback_sdk.hpp`) or include modular headers from `include/playback/sdk/`.

```text
+-------------------------------------------------------------------------+
|                    dist/playback_sdk.hpp  (Single Header)               |
|             (or #include <playback/sdk/sdk.hpp> for modular use)        |
+-------------------------------------------------------------------------+
| L2  High-Level Ergonomics (C++20, namespace playback::sdk)              |
|     - schema.hpp   : Schema<T>, field(), built-in Codec<T>, blend()     |
|     - runtime.hpp  : RunMode, policy helpers, TimelineClock,            |
|                      SessionTracker, observeSession(), tick()           |
|     - sync.hpp     : LocalVar<T>, ActorVar<T>, GlobalVar<T>,            |
|                      Effect<T>, RenderMirror<T>                         |
+-------------------------------------------------------------------------+
| L1  Core C++20 SDK (include/playback/sdk/playback.hpp)                  |
|     - State, available(), state(), isRecording(), isReplaying(),        |
|       isCatchingUp(), registerPendingChannels()                         |
|     - StateChannel<T>, EventChannel<T>, Codec<T>, Writer, Reader        |
+-------------------------------------------------------------------------+
| L0  Stable C ABI (include/playback/sdk/abi.h)                           |
|     - PlaybackApiV1, PlaybackState, PlaybackChannelDesc, PlaybackRecord |
|     - Runtime discovery via playback.dll / libplayback.so               |
+-------------------------------------------------------------------------+
| Offline Test Harness (include/playback/sdk/testing.hpp)                 |
|     - FakePlayback (in-process RAII mock, no Minecraft launch needed)   |
+-------------------------------------------------------------------------+
```

> [!NOTE]
> Playback is always an **optional** runtime dependency. You never link against `playback.dll` or `libplayback.so`. When Playback is not installed, every policy helper returns sensible live-gameplay defaults and every channel silently becomes a no-op.

## Guided curriculum

Work through the four guides in order, or jump to the topic you need:

| # | Guide | Level | Est. time | Key APIs |
| --- | --- | --- | --- | --- |
| 1 | [Compatibility, HUD, Input & Camera Gating](01-compatibility-and-gating.md) | Beginner | 5 min | `RunMode`, `runMode()`, `shouldRenderModHud()`, `shouldPlayEffects()`, `allowsPlayerInput()`, `allowsCameraControl()`, `viewActorId()` |
| 2 | [Timeline Clock & Session Lifecycle](02-timeline-and-lifecycle.md) | Beginner–Intermediate | 10 min | `TimelineClock`, `ClockStep`, `SessionCallbacks`, `SessionTracker`, `SessionSubscription`, `observeSession()`, `tick()` |
| 3 | [Declarative State Sync & One-Shot Effects](03-sync-state-and-effects.md) | Intermediate | 15 min | `Schema<T>`, `field()`, `Lerp<T>`, `LocalVar<T>`, `ActorVar<T>`, `GlobalVar<T>`, `Effect<T>` |
| 4 | [Cross-Thread Rendering & Offline Unit Testing](04-render-thread-and-testing.md) | Intermediate–Advanced | 15 min | `RenderMirror<T>`, `testing::FakePlayback`, chunk baselines, schema migration tests |

## Additional resources

- **Hands-on Codelab (L1 step-by-step):** [Step-by-Step Tutorial](../tutorial.md) — builds a complete flashlight mod from `step0` to `step5` with runnable xmake targets.
- **L2 End-to-End Example:** [examples/high_level/main.cpp](../../examples/high_level/main.cpp) — complete high-level mod example combining gating, `TimelineClock`, `Schema<T>`, `LocalVar<T>`, `Effect<T>`, and `RenderMirror<T>`.
- **L2 Test Suite:** [tests/l2_tests.cpp](../../tests/l2_tests.cpp) — comprehensive `FakePlayback` test cases for every L2 helper.
- **API & ABI References:** [Integration Reference (V1)](../integration.md) · [C ABI Reference](../abi.md).
