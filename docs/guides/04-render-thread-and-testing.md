English | [简体中文](04-render-thread-and-testing.zh-CN.md)

# Guide 4: Cross-Thread Rendering & Offline Unit Testing

| Level | Estimated time | Prerequisites |
| --- | --- | --- |
| **Intermediate–Advanced** | **15 minutes** | [Guide 3: Sync State & Effects](03-sync-state-and-effects.md) |

**What you'll learn**
- The exact threading contract between the Minecraft client thread and render/worker threads.
- How to publish resolved replay state lock-free to a render thread with `RenderMirror<T>`.
- How to test every Playback scenario offline with `FakePlayback`—including Playback-absent fallback, deduplication, interpolation, chunk baselines, late-join catch-up, schema v1->v2 migration, and HUD/camera/export policies.

---

## Overview: why you need `RenderMirror<T>`

Many visual mods hook DirectX/OpenGL/bgfx or ImGui callbacks that execute on a **render thread** (not the Minecraft client thread). While read-only policy queries (`state()`, `runMode()`, `shouldRenderModHud()`, `allowsCameraControl()`, `viewActorId()`) and per-instance `TimelineClock` are thread-safe, **channels and sync variables are client-thread only**:

| API category | Thread safety | Notes |
| --- | --- | --- |
| `available()`, `state()`, `runMode()`, `shouldRenderModHud()`, `shouldPlayEffects()`, `allowsPlayerInput()`, `allowsCameraControl()`, `viewActorId()` | `Lock-free · Any thread` | Pure read-only; never registers channels |
| `TimelineClock` (per-instance) | `Any thread` | No shared globals; own one per thread/consumer |
| `RenderMirror<T>` (`publish` / `clear` / `tryLoad` / `load` / `version`) | `Thread-safe` (`kLockFree` seqlock or mutex fallback) | Designed to bridge client thread -> render/worker threads |
| `tick()`, `observeSession()`, `LocalVar`, `ActorVar`, `GlobalVar`, `Effect`, `StateChannel`, `EventChannel` | `Client thread only` | Unsynchronized per-actor timeline stores & callbacks |

Calling `gFlashlight.resolve(...)` directly from a render hook is a data race because Playback writes into the channel's store on the client thread. Instead, resolve on the client thread and publish a snapshot into a `RenderMirror<T>`.

---

## Step 1: Bridge client state to the render thread with `RenderMirror<T>`

`RenderMirror<T>` (in `include/playback/sdk/sync.hpp`) automatically picks the fastest safe storage at compile time:
- **`RenderMirror<T>::kLockFree == true`** (when `T` is `std::is_trivially_copyable_v<T> && std::is_default_constructible_v<T>`): uses an atomic-word seqlock with **zero mutex contention** on the render thread.
- **`RenderMirror<T>::kLockFree == false`** (when `T` contains `std::string`, `std::vector`, etc.): transparently falls back to a mutex-guarded slot with the exact same API.

```cpp
#include "playback_sdk.hpp"

#include <cstdint>

namespace pb = playback::sdk;

// Keep render snapshots trivially copyable whenever possible for lock-free reads.
struct FlashlightRenderSnapshot {
    bool enabled = false;
    float brightness = 0.0f;
    float yawDeg = 0.0f;
    uint32_t colorRgb = 0xFFFFFFu;
};
static_assert(pb::RenderMirror<FlashlightRenderSnapshot>::kLockFree);

pb::LocalVar<FlashlightState> gFlashlight{"flashlight:state"};
pb::RenderMirror<FlashlightRenderSnapshot> gRenderMirror{};

// --- Client thread (tick or pre-render prep on client thread) ---
void onClientPrepareFrame(int64_t liveLocalActorId, FlashlightState const& liveState, float frameAlpha) {
    pb::tick();
    gFlashlight.sync(liveLocalActorId, liveState);

    int64_t const viewed = pb::viewActorId(liveLocalActorId);
    if (viewed == 0) {
        gRenderMirror.clear(); // Freecam / no followed actor
        return;
    }

    FlashlightState const resolved = gFlashlight.resolve(viewed, liveState, frameAlpha);
    gRenderMirror.publish(FlashlightRenderSnapshot{
        .enabled = resolved.enabled,
        .brightness = resolved.brightness,
        .yawDeg = resolved.yawDeg,
        .colorRgb = resolved.colorRgb,
    });
}

// --- Render thread (GPU / ImGui callback) ---
void onRenderThreadDraw() {
    if (!pb::shouldRenderModHud()) {
        return; // Lock-free check on render thread
    }

    if (auto snap = gRenderMirror.tryLoad(); snap && snap->enabled) {
        drawLightUniforms(snap->brightness, snap->yawDeg, snap->colorRgb);
    }
}
```

### `RenderMirror<T>` quick reference

| Method | Description |
| --- | --- |
| `kLockFree` | `static constexpr bool` — `true` if trivially copyable & default constructible (lock-free seqlock), `false` for mutex fallback |
| `publish(value)` | Publishes a new snapshot visible to all reader threads and increments `version()` |
| `clear()` | Clears the snapshot (`hasValue()` becomes `false`) and increments `version()` |
| `tryLoad()` | Returns `std::optional<T>` (`std::nullopt` if never published or cleared) |
| `load()` | Returns `T` (or `T{}` if empty; requires `std::is_default_constructible_v<T>`) |
| `hasValue()` | Returns `true` if a snapshot is currently published |
| `version()` | Monotonically incremented on every `publish()` and `clear()`—useful for skipping redundant GPU buffer uploads |

> [!TIP]
> Cache `uint64_t lastUploadedVersion = 0;` on your render thread and compare against `gRenderMirror.version()` to skip constant-buffer updates when nothing changed!

> [!WARNING]
> **Single-writer contract for lock-free mirrors:** The lock-free seqlock assumes one writer thread (the Minecraft client thread) and any number of concurrent reader threads. Never call `publish()` or `clear()` concurrently from two different threads on a `kLockFree` mirror.

---

## Step 2: Offline unit testing with `FakePlayback`

Testing inside Minecraft for every edge case (chunk seeks, late-join catch-up, old v1 replay files, Playback uninstalled) is slow. `include/playback/sdk/testing.hpp` provides `playback::sdk::testing::FakePlayback`, an RAII in-process mock of `PlaybackApiV1` that lets you run full deterministic tests in milliseconds in a normal C++ test binary.

> [!NOTE]
> `FakePlayback` installs itself via `detail::setApiOverride` on construction and cleanly restores the previous hook on destruction. Each test function can simply declare `pb::testing::FakePlayback fake;` on the stack.

### Test recipe 1: Playback-absent fallback

```cpp
void testPlaybackAbsent() {
    pb::testing::FakePlayback fake;
    fake.setLoaded(false);

    pb::LocalVar<float> zoom{"zoom:fov"};
    assert(!pb::available());
    assert(pb::runMode() == pb::RunMode::Live);
    assert(pb::shouldRenderModHud());
    assert(!zoom.sync(1, 30.0f));                  // Safe no-op
    assert(zoom.resolve(1, 70.0f, 0.5f) == 70.0f); // Returns live fallback
}
```

### Test recipe 2: Recording, deduplication, and sub-tick interpolation

```cpp
void testRecordingDedupAndLerp() {
    pb::testing::FakePlayback fake;
    fake.setLocalPlayer(/*live=*/10, /*replay=*/50);

    pb::LocalVar<float> progress{"mod:progress"};
    fake.setRecording(true);

    fake.setCurrentTick(0); assert(progress.sync(10, 0.0f));
    fake.setCurrentTick(1); assert(!progress.sync(10, 0.0f)); // Deduplicated!
    fake.setCurrentTick(2); assert(progress.sync(10, 1.0f));
    assert(fake.writes().size() == 2);

    fake.setRecording(false);
    fake.setReplay(true);
    fake.replayAll();

    fake.setCurrentTick(1);
    fake.setTickAlpha(0.0f);
    // Midpoint between tick 0 (0.0) and tick 2 (1.0) is 0.5
    auto const val = progress.sampleLocal();
    assert(val && std::fabs(*val - 0.5f) < 1e-5f);
}
```

### Test recipe 3: Chunk boundary baselines and seeking (`captureChunkBaseline` + `seekToChunk`)

In real replays, Playback writes state baselines at chunk boundaries so seeking straight to minute 10 reconstructs state without replaying ticks 0..12000:

```cpp
void testChunkBaselineSeek() {
    pb::testing::FakePlayback fake;
    fake.setLocalPlayer(10, 50);

    int replayChanges = 0;
    pb::LocalVar<int32_t> stage{"mod:stage", {
        .onReplayChange = [&](int64_t, int32_t, int32_t) { ++replayChanges; },
        .interpolate = false,
    }};

    fake.setRecording(true);
    fake.setCurrentTick(0);   stage.sync(10, 1);
    fake.setCurrentTick(100); size_t const chunk1 = fake.captureChunkBaseline();
    fake.setCurrentTick(105); stage.sync(10, 2);
    fake.setCurrentTick(110); stage.sync(10, 3);
    fake.setRecording(false);

    // Seek directly into chunk 1 at tick 110:
    // - baseline (stage=1) & tick 105 (stage=2) arrive as catch-up (onReplayChange suppressed)
    // - tick 110 (stage=3) arrives as normal record (onReplayChange fires once!)
    fake.setReplay(true);
    assert(fake.seekToChunk(chunk1, /*targetTick=*/110));
    assert(stage.resolveLocal(0) == 3);
    assert(replayChanges == 1);
}
```

### Test recipe 4: Late-join catch-up

Verify what happens if a channel registers *after* a replay has already started:

```cpp
void testLateJoinCatchUp() {
    pb::testing::FakePlayback fake;
    fake.setReplay(true);

    // Deliver a raw state record for a channel that isn't registered yet, or already active in replay:
    pb::Writer w;
    w.u32(42u);
    fake.deliver("mod:late", /*tick=*/20, /*actor=*/7, /*version=*/1, w.view());

    // Now construct & register a channel mid-replay -> FakePlayback synchronously replays active baseline!
    pb::ActorVar<uint32_t> lateVar{"mod:late"};
    pb::tick(); // Calls registerPendingChannels()

    fake.setCurrentTick(20);
    assert(lateVar.resolve(7, 0u) == 42u);
}
```

### Test recipe 5: Schema v1 -> v2 migration

Verify that a v2 reader cleanly decodes legacy v1 payloads and applies `.since(2, fallback)`:

```cpp
struct ConfigV2 {
    bool enabled = false;
    uint32_t color = 0x00FF00u; // Added in v2
};

template <>
struct pb::Schema<ConfigV2> {
    static constexpr uint32_t version = 2;
    static constexpr uint32_t minVersion = 1;
    static constexpr auto fields = std::tuple{
        field(&ConfigV2::enabled),
        field(&ConfigV2::color).since(2, 0x00FF00u),
    };
};

void testSchemaMigration() {
    pb::testing::FakePlayback fake;
    pb::GlobalVar<ConfigV2> cfg{"mod:cfg"};
    pb::tick();

    // Hand-craft a legacy v1 payload containing only `enabled = true`.
    pb::Writer v1Payload;
    v1Payload.boolean(true);

    fake.setReplay(true);
    fake.deliver("mod:cfg", /*tick=*/5, pb::kGlobalActorId, /*channelVersion=*/1, v1Payload.view());
    fake.setCurrentTick(5);

    ConfigV2 const loaded = cfg.resolve(ConfigV2{});
    assert(loaded.enabled == true);
    assert(loaded.color == 0x00FF00u); // Fallback from .since(2, 0x00FF00u)
    assert(cfg.channel().decodeErrors() == 0);
}
```

### Test recipe 6: Export, camera, and HUD policies together

```cpp
void testExportAndCameraPolicies() {
    pb::testing::FakePlayback fake;

    fake.setReplay(true);
    fake.setCameraMode(pb::CameraMode::ThirdPerson);
    fake.setFollowedActor(88);
    fake.setShowModHud(false);
    fake.setPreviewing(true);

    assert(pb::runMode() == pb::RunMode::Preview);
    assert(!pb::allowsCameraControl());
    assert(!pb::shouldRenderModHud());
    assert(pb::viewActorId(10) == 88);

    fake.setExporting(true);
    assert(pb::runMode() == pb::RunMode::Exporting);
    assert(!pb::allowsPlayerInput());
}
```

---

## Common pitfalls

> [!WARNING]
> **Calling `sample()` or `resolve()` from a render thread.**
> Always resolve on the client thread, publish to `RenderMirror<T>`, and call `tryLoad()` / `load()` on the render thread.

> [!WARNING]
> **Forgetting to reset channels across tests if using static variables.**
> Prefer local variables inside each unit test so every test starts with a clean channel and zero leftover records. If testing a module-level static channel, call `var.unregister()` (or `fake.reset()`) between test cases.

---

## Reference examples & tests

- **End-to-end declarative integration example:** [examples/high_level/main.cpp](../../examples/high_level/main.cpp)
- **Full declarative & runtime test suite:** [tests/high_level_tests.cpp](../../tests/high_level_tests.cpp)
- **Core Channel API & ABI references:** [Step-by-Step Tutorial](../tutorial.md) · [Integration Guide](../integration.md) · [C ABI Reference](../abi.md)

## What's next

- **Previous:** [Guide 3: Declarative State Sync & One-Shot Effects](03-sync-state-and-effects.md)
- **Home:** [Playback SDK Learning Hub](README.md)
