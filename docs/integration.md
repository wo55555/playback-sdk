English | [简体中文](integration.zh-CN.md)

# Integration Guide

This reference covers the V1 C++20 SDK (`dist/playback_sdk.hpp` or `include/playback/sdk/sdk.hpp` for the full SDK, and `include/playback/sdk/playback.hpp` for the Core Channel API). All C++ types live in `namespace playback::sdk`.

If you are starting from scratch, check the [Learning Hub & Topic Guides](guides/README.md) (Guides 01–04) and [examples/high_level/main.cpp](../examples/high_level/main.cpp) for the Declarative & Runtime API workflow, or read the [Step-by-Step Tutorial](tutorial.md) to learn the Core Channel primitives underneath. For a combined `StateChannel` + `EventChannel` write-on-change example, see [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp) and [examples/flashlight/main.cpp](../examples/flashlight/main.cpp).

## Vendoring and Dependencies

Copy `dist/playback_sdk.hpp` into your mod's source tree (or use the xmake package). `dist/playback_sdk.hpp` is generated from `include/playback/sdk/abi.h`, `playback.hpp`, `schema.hpp`, `runtime.hpp`, `sync.hpp`, and `sdk.hpp` (bundling the V1 C ABI, Core Channels, and the Declarative & Runtime API), so C++ mods need only one file and link nothing against Playback.

Declare Playback as an optional dependency in your mod's LeviLamina `manifest.json` so Playback loads first when installed while your mod still loads when Playback is absent:

```json
"optionalDependencies": [{ "name": "playback" }]
```

## Thread-Safety & Client-Thread Rules

| API Category | Thread Safety | Triggers Registration? | Notes |
| --- | --- | --- | --- |
| `available()`, `state()`, `isRecording()`, `isReplaying()`, `isCatchingUp()` | **Lock-free & thread-safe** (any thread) | **No** (pure read-only) | Safe from render threads, background threads, or client ticks |
| Runtime policy queries (`runMode()`, `shouldRenderModHud()`, `shouldPlayEffects()`, `allowsPlayerInput()`, `allowsCameraControl()`, `viewActorId()`) | **Lock-free & thread-safe** (any thread) | **No** (pure read-only) | Built on `state()`; return safe live defaults when Playback is absent |
| `RenderMirror<T>::load()`, `tryLoad()`, `hasValue()`, `version()` | **Thread-safe** (lock-free seqlock when `kLockFree` is true, else mutex) | **No** | Safe to read from render or background threads |
| `TimelineClock::advance()`, `TimelineClock::reset()` | **Per-consumer / any thread** | **No** | Holds no shared globals; each consumer or thread owns its own instance |
| `tick()`, `observeSession()` | **Client thread only** | `tick()` calls `registerPendingChannels()` | `observeSession()` only registers a callback node; `tick()` drives registration and callbacks |
| `registerPendingChannels()`, `channel.ensureRegistered()`, `channel.unregister()` | **Client thread only** | Yes (`unregister()` unregisters) | Never call from background or render threads |
| `write()`, `writeIfChanged()`, `resetWriteCache()`, `LocalVar`/`ActorVar`/`GlobalVar`/`Effect` (`sync()`, `sample()`, `resolve()`, `trigger()`, `recordOnly()`) | **Client thread only** | Yes (`sync`/`sample`/`resolve`/`trigger`/`write*`) | Built on unsynchronized client-thread channel stores |
| `RenderMirror<T>::publish()`, `clear()` | **Client thread only** (writer) | **No** | Publish resolved snapshots on the client thread for render/background readers |
| Channel queries (`latest()`, `latestAt()`, `sample()`, `range()`, `hasRecords()`, `history()`, `hasHistory()`, etc.) | **Client thread only** | Yes | Channel stores are unsynchronized and mutated on the client thread |
| Channel & lifecycle callbacks (`onRecord`, `onEvent`, `onReset`, `onReplayChange`, `Effect` handler, `SessionCallbacks`) | **Invoked on client thread** | — | Channel callback exceptions are caught by the SDK and counted in `callbackErrors()` |

> **Important:** Because `state()`, `available()`, `isRecording()`, `isReplaying()`, and `isCatchingUp()` are pure read-only, calling them **does not** register any channels.

## Choosing `StateChannel<T>` vs `EventChannel<T>`

V1 separates persistent state from one-shot events into two explicit semantic channel types:

| Feature | `StateChannel<T>` (`PLAYBACK_CHANNEL_STATE`) | `EventChannel<T>` (`PLAYBACK_CHANNEL_EVENT`) |
| --- | --- | --- |
| Best for | Continuous/persistent state (flashlight, animation pose, weapon state, HUD mode) | Edge-triggered one-shot effects (sounds, particles, flashes, impulses) |
| Chunk boundary snapshots | Yes — latest payload per `(channel, actor)` is snapshotted automatically | No — events are never snapshotted at chunk boundaries |
| Late-join catch-up | Yes — active state entries are delivered with `isBaseline = true, isCatchUp = true` on registration | No |
| Seek catch-up behavior | Delivered so the per-actor store rebuilds completely | Silently dropped by default (`deliverCatchUp = false`) |
| Built-in store | Per-actor sorted timeline (`latest()`, `latestAt()`, `sample()`, `range()`) | Disabled by default (`retainHistory = false`, zero overhead; enable for `history()`) |
| Deduplication helper | `writeIfChanged(actor, value)` / `writeIfChanged(value)` (when `T` satisfies `std::equality_comparable`) | N/A (`write(actor, value)` / `write(value)`) |

## Channel Lifecycle, Registration & Callback-Only Channels

Define `StateChannel<T>` and `EventChannel<T>` as static or global objects. Their constructors never touch Playback (only linking into an intrusive module-local list), and their destructors check `!processShuttingDown() && playbackLoaded()` before calling `unregisterChannel`, so static channels are safe at startup, process exit, and dynamic unload.

```cpp
playback::sdk::StateChannel<MyState> gState{"mymod:state", 1, {
    .onRecord = [](playback::sdk::Record<MyState> const& rec) { /* ... */ },
    .onReset = []() { /* ... */ },
}};

playback::sdk::EventChannel<MySound> gSound{"mymod:sound", 1, {
    .onEvent = [](playback::sdk::Record<MySound> const& rec) { /* fires only when not catching up */ },
    .onReset = []() { /* ... */ },
}};
```

- **Channel names:** Prefix with your mod ID. Names must be non-empty valid UTF-8 and at most `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` (64) bytes, unique across active channels.
- **Install options at definition:** Pass callbacks and flags via `StateChannelOptions<T>` (`StateChannel<T>::Options`) or `EventChannelOptions<T>` (`EventChannel<T>::Options`) in the constructor to avoid static initialization order issues. Runtime setters (`setOnRecord()`, `setOnEvent()`, `setOnReset()`, `setDeliverCatchUp()`, `setRetainHistory()`) are also available.
- **Lazy automatic registration (client thread only):** Channels register automatically on first client-thread use of `ensureRegistered()`, `registerPendingChannels()`, `write()`, `writeIfChanged()`, `hasAnyRecords()`, `hasRecords()`, `latest()`, `latestGlobal()`, `latestAt()`, `latestGlobalAt()`, `sample()`, `sampleGlobal()`, `range()`, `hasAnyHistory()`, `hasHistory()`, `history()`, or `globalHistory()`.
- **Callback-only channels:** Because `state()` no longer auto-registers channels, a callback-only channel (for example, an `EventChannel` that listens to `onEvent` during replay without ever calling `write()` or `history()`, or a `StateChannel` that only uses `onRecord`) will never receive records unless registered on the client thread. Call `playback::sdk::registerPendingChannels()` (registers all pending channels in your module) or `channel.ensureRegistered()` on the client thread — for instance during client mod initialization or once per client tick.
- **Late-join catch-up:** If a `StateChannel` registers via `ensureRegistered()` or `registerPendingChannels()` while a replay is already active, Playback synchronously delivers active state entries (`isBaseline = true, isCatchUp = true`) to `onRecord` and the channel store before returning.
- **Retry rules:** While `status()` is `ChannelStatus::NotLoaded` or `ChannelStatus::Rejected`, registration attempts are throttled to at most once per second. On `ChannelStatus::Unsupported`, retrying stops until `unregister()` is called or the test API override changes.
- **`unregister()` and clearing state:** Calling `unregister()` unregisters the channel from Playback (safely skipped during process shutdown or after Playback has unloaded), resets `status()` to `NotLoaded`, clears the retry timer, and clears all locally stored records/retained history and the `writeIfChanged()` deduplication cache. Calling `clearRecords()` or `clearHistory()` clears the local buffer without unregistering.
- **Never destroy or unregister inside callbacks:** Do not destroy a channel or call `unregister()` from inside `onRecord`, `onEvent`, or `onReset`.
- **`writeIfChanged()` behavior:** Returns `false` either when an unchanged value was intentionally skipped **or** when not actively recording, recording is paused, the channel is unregistered, or encoding failed. Call `writeIfChanged()` **every client tick** (not only inside `if (isRecording())`) so stopping or restarting a recording automatically clears its deduplication cache (`resetWriteCache()`).

## Serialization (SBO `Writer` & `Reader`)

Specialize `Codec<T>` or pass explicit `encode` / `decode` callables to the channel constructor:

```cpp
template <>
struct playback::sdk::Codec<MyState> {
    static void write(Writer& w, MyState const& v) {
        w.boolean(v.aiming);
        w.varuint(v.ammo);
        w.f32(v.reloadProgress);
        w.string(v.weaponId);
    }

    static bool read(Reader& r, MyState& out) {
        out.aiming = r.boolean();
        out.ammo = static_cast<uint32_t>(r.varuint());
        out.reloadProgress = r.f32();
        out.weaponId = r.string();
        return r.ok();
    }
};
```

- **`Writer` (SBO):** Uses a 256-byte inline stack buffer (`Writer::kInlineCapacity = 256`, `alignas(8)`) and spills lazily to a heap `std::vector<uint8_t>` only when payloads exceed 256 bytes — **zero heap allocation** for typical records. Methods: `boolean`, `u8`/`u16`/`u32`/`u64`, `i8`/`i16`/`i32`/`i64`, `f32`, `f64`, `varuint` (LEB128), `varint` (ZigZag LEB128), `bytes(span)` / `bytes(ptr, len)`, `string(string_view)`, `data()`, `size()`, `empty()`, `view()`, `clear()`, `ok()`, `overflowed()` (set when exceeding `Writer::kMaxSize` = `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` = 16384 bytes), `usingHeap()`.
- **`Reader`:** Matching reads plus `bytesView()`, `stringView()`, `skip(n)`, `fail()`, `remaining()`, `position()`, `ok()`, `eof()`, `done()`.
  - `eof()` is a **position-only** check (`position() == size`); it does **not** check `ok()`.
  - `done()` returns `ok() && eof()` (all reads succeeded and every byte was consumed).
  - After `read()` returns `true`, `StateChannel` and `EventChannel` automatically check `reader.done()`; any unread trailing bytes cause the record to be rejected and `decodeErrors()` to increment.

## Schema Versioning

- **Unversioned `Codec<T>::read(Reader&, T&)`:** Only records whose `channelVersion` equals the channel's `version()` are decoded; version mismatches increment `decodeErrors()`.
- **Versioned `Codec<T>::read(Reader&, T&, uint32_t recordedVersion)`:** Called for every record so newer mod builds can migrate older replays. Return `false` to reject unknown future versions. If both overloads exist, the 3-argument versioned overload is selected automatically. Writes always stamp the channel's `version()`.

## Querying State, Timing, `Sample<T>`, and Records

```cpp
if (auto const pb = playback::sdk::state(); pb && pb->isReplaying()) {
    double const t = pb->interpolatedTick(frameAlpha);
    if (auto const s = gState.sample(actorId, t)) {
        float value = s->current.value.progress;
        if (s->previous) {
            value = std::lerp(s->previous->value.progress, value, s->alpha);
        }
    }
}
```

### `State::interpolatedTick(fallbackAlpha)` & `hasTickAlpha()`

- `State::interpolatedTick(float fallbackAlpha = 0.0f)` returns `static_cast<double>(currentTick) + alpha` as a continuous 0-based timeline tick suitable for `StateChannel::sample()`.
- When `pb->hasTickAlpha()` is `true` (`PLAYBACK_STATE_HAS_TICK_ALPHA` is set by Playback for the frame), Playback's own `pb->tickAlpha` is used.
- When `pb->hasTickAlpha()` is `false`, it falls back to `fallbackAlpha` (NaN becomes `0.0`, clamped to `[0, 1]`). Passing Minecraft's vanilla `frameAlpha` from your render hook provides smooth sub-tick fallback whenever Playback does not supply `tickAlpha`.

### `Sample<T>` Semantics

`StateChannel::sample(actor, interpolatedTick)` / `sampleGlobal(interpolatedTick)` returns `std::optional<Sample<T>>` (`std::nullopt` if `interpolatedTick < 0.0` or no record exists with `tick <= floor(interpolatedTick)`):

- `current` (`Record<T> const&`): Latest stored record for the queried actor with `record.tick <= floor(interpolatedTick)`.
- `previous` (`Record<T> const*`): Previous stored record strictly before `current.tick`, populated **only** when `current.tick == floor(interpolatedTick) && !current.isBaseline`. It is `nullptr` in all other cases (held values across unchanged ticks, or chunk/late-join baseline jumps), preventing bogus interpolation across holds or baseline discontinuities.
- `alpha` (`float`): Always the sub-tick fraction in `[0, 1)` within the **single current tick** `[floor(t), floor(t) + 1)` — **not** normalized across multi-tick gaps between `previous->tick` and `current.tick`.
- **Lifetime:** `current` and `previous` point into the channel's internal store and remain valid until the next record delivery, reset, `clearRecords()`, `unregister()`, or channel destruction.

### State & Event Record Queries (Client Thread Only)

- `StateChannel`:
  - `hasAnyRecords()` / `hasRecords(actor)`
  - `latest(actor)` / `latestGlobal()` — returns a copy (`std::optional<Record<T>>`) of the most recently stored record.
  - `latestAt(actor, tick)` / `latestGlobalAt(tick)` — returns a copy of the latest record with `record.tick <= tick`.
  - `range(actor, fromTick, toTick)` — returns a copy (`std::vector<Record<T>>`) of all stored records in the **closed interval `[fromTick, toTick]`** (empty if `fromTick > toTick`).
- `EventChannel`:
  - `hasAnyHistory()` / `hasHistory(actor)`
  - `history(actor)` / `globalHistory()` — returns a copy (`std::vector<Record<T>>`) of retained events in tick order. Always empty when `retainHistory() == false` (the default).
  - `clearHistory()` — clears retained history without unregistering.

## HUD Visibility (`shouldShowModHud()` vs `isHudHidden()`)

Most mods only need a single guard at the start of HUD rendering:

```cpp
void onRenderHud() {
    if (auto const pb = playback::sdk::state(); pb && !pb->shouldShowModHud()) {
        return;
    }
    // Render mod HUD overlay...
}
```

- **`shouldShowModHud()`** (`PLAYBACK_STATE_SHOW_MOD_HUD`): The primary gate for third-party mod HUD overlays. Set outside replay/export; during replay/export, set only when Playback permits mod HUD display (for example, first-person camera with mod HUD enabled and not hidden).
- **`isHudHidden()`** (`PLAYBACK_STATE_HIDE_HUD_ACTIVE`): Reports only whether the replay editor's "Hide HUD" toggle is enabled, independent of `shouldShowModHud()` camera rules.

| Scenario | `isReplaying()` | `isHudHidden()` | `shouldShowModHud()` | Should mod render HUD? |
| --- | --- | --- | --- | --- |
| Outside replay / export | `false` | `false` | `true` | Yes |
| Replay, first-person, mod HUD allowed | `true` | `false` | `true` | Yes |
| Replay, first-person, editor "Hide HUD" active | `true` | `true` | `false` | No |
| Replay, freecam or third-person | `true` | `false` or `true` | `false` | No |
| Exporting, HUD hidden / non-HUD camera | `true` | `false` or `true` | `false` | No |

## Actor IDs & Global Records (`kGlobalActorId`)

Pass the live runtime ID of the actor when calling `write(actorRuntimeId, value)` or `writeIfChanged(actorRuntimeId, value)`. For world-global data not tied to a specific actor, pass `playback::sdk::kGlobalActorId` (`0`) or use the single-argument overloads `write(value)` / `writeIfChanged(value)` and the global query helpers (`latestGlobal()`, `latestGlobalAt(tick)`, `sampleGlobal(t)`, `globalHistory()`).

Writes for the live local player are remapped by Playback to `state()->recordedPlayerRuntimeId` during replay; non-player entities keep their runtime IDs unless re-spawned by the server.

## Diagnostics (`decodeErrors()` vs `callbackErrors()`)

- **`decodeErrors()`:** Incremented when a raw record header/buffer is invalid, a version mismatch occurs (2-arg decoder), a 3-arg versioned decoder rejects the version (`return false`), `Reader` fails or throws, unread trailing bytes remain (`!reader.done()`), or storing a decoded record throws.
- **`callbackErrors()`:** Incremented when a user-supplied `onRecord`, `onEvent`, or `onReset` callback throws an uncaught exception (caught by the SDK trampoline before unwinding across the C ABI boundary).
- **`resetCount()`:** Total number of replay reset notifications received.

## Unit Testing with `FakePlayback`

Include `playback/sdk/testing.hpp` in tests. `playback::sdk::testing::FakePlayback` implements `PlaybackApiV1` in-process via RAII:

```cpp
#include "playback/sdk/playback.hpp"
#include "playback/sdk/testing.hpp"
#include <cassert>

void testStateAndChunkSeek() {
    playback::sdk::testing::FakePlayback fake;
    fake.setLocalPlayer(/*liveRuntimeId=*/100, /*replayRuntimeId=*/500);
    playback::sdk::StateChannel<MyState> ch{"mymod:state", 1};

    fake.setRecording(true);
    fake.setCurrentTick(40);
    assert(ch.writeIfChanged(100, MyState{true, 30, 0.0f, "rifle"}));
    size_t const chunk = fake.captureChunkBaseline();

    fake.setRecording(false);
    fake.setReplay(true);
    assert(fake.seekToChunk(chunk, 40));

    auto const st = playback::sdk::state();
    assert(st.has_value());
    auto const rec = ch.latest(st->recordedPlayerRuntimeId);
    assert(rec && rec->isBaseline && rec->value.aiming && rec->value.ammo == 30);
}
```

Key `FakePlayback` controls:

- `setRecording(active, paused)` / `setReplay(active, paused)` / `setExporting(b)` / `setPreviewing(b)` / `setCatchingUp(b)` / `setCameraMode(mode)`
- `setCurrentTick(tick)` / `setTickAlpha(std::optional<float>)` / `setLocalPlayer(liveId, replayId)`
- `captureChunkBaseline()` / `seekToChunk(chunkIndex, targetTick)` — simulates chunk boundary baselines (`PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP`) and chunk delta replay
- Late-join catch-up — registering a `StateChannel` after replay state has been delivered immediately replays active state entries as `BASELINE | CATCH_UP`
- `deliverTick(tick, catchUp)` / `advanceTick(catchUp)` / `replayAll(catchUp)` / `deliver(...)` / `deliverRaw(...)` / `reset()`
- `setLoaded(false)` / `setSupported(false)` / `setRejectRegistrations(true)` / `setReportedStateSize(size)` / `setShutdownInProgress(true)` / `setPlaybackModuleLoaded(false)`

## API Quick Reference

### Top-Level Functions (`namespace playback::sdk`)

| Symbol | Thread Safety | Semantics |
| --- | --- | --- |
| `available()` | Lock-free, any thread | True when compatible Playback runtime is loaded; does not register channels |
| `state()` | Lock-free, any thread | Returns `std::optional<State>` snapshot; does not register channels |
| `isRecording()`, `isReplaying()`, `isCatchingUp()` | Lock-free, any thread | Shortcuts over `state()`; do not register channels |
| `registerPendingChannels()` | Client thread only | Attempts registration (with 1s throttle) for all unregistered channels in this module |

### `State`

| Members / Methods | Semantics |
| --- | --- |
| `isRecording()`, `isRecordingPaused()` | Recording session state (`isRecording()` stays true while paused) |
| `isReplaying()`, `isReplayPaused()` | Replay session state (editor playback or export) |
| `isExporting()`, `isCameraPreviewing()` | Video export active / editor camera & timeline preview active |
| `shouldShowModHud()`, `isHudHidden()` | Recommended mod HUD gate vs raw editor "Hide HUD" toggle |
| `isCatchingUp()`, `hasTickAlpha()` | Fast-forward or late-join catch-up active / `tickAlpha` valid |
| `isFreecam()`, `isFirstPerson()`, `isThirdPerson()`, `cameraMode` | Active replay camera mode |
| `currentTick`, `tickAlpha`, `interpolatedTick(fallbackAlpha = 0.0f)` | 0-based timeline tick + sub-tick fraction (`currentTick + alpha`) |
| `playheadTick`, `totalTicks`, `replaySpeed`, `replayTimeSeconds` | Editor playhead, duration, speed, and time in seconds |
| `followedActorRuntimeId`, `recordedPlayerRuntimeId`, `seekGeneration` | Followed actor ID, recorded local player ID, monotonic seek counter |

### `StateChannel<T>` & `EventChannel<T>` (Client Thread Only)

| Channel | Key Methods & Semantics |
| --- | --- |
| Both | `ensureRegistered()`, `unregister()`, `write([actor,] value)`, `setOnReset(cb)`, `status()`, `isRegistered()`, `name()`, `version()`, `resetCount()`, `decodeErrors()`, `callbackErrors()` |
| `StateChannel<T>` | `writeIfChanged([actor,] value)`, `resetWriteCache()`, `setOnRecord(cb)`, `clearRecords()`, `hasAnyRecords()`, `hasRecords(actor)`, `latest(actor)` / `latestGlobal()`, `latestAt(actor, tick)` / `latestGlobalAt(tick)`, `sample(actor, t)` / `sampleGlobal(t)`, `range(actor, fromTick, toTick)` |
| `EventChannel<T>` | `setOnEvent(cb)`, `setDeliverCatchUp(bool)` / `deliverCatchUp()`, `setRetainHistory(bool)` / `retainHistory()`, `clearHistory()`, `hasAnyHistory()`, `hasHistory(actor)`, `history(actor)` / `globalHistory()` |

## Declarative & Runtime API Reference

The declarative & runtime headers (`include/playback/sdk/schema.hpp`, `runtime.hpp`, `sync.hpp`, bundled in `sdk.hpp` and `dist/playback_sdk.hpp`) build declarative serialization, policy helpers, timeline/session utilities, synced variables, and cross-thread snapshots directly on top of the Core Channel API (`playback.hpp`). For guided walkthroughs (Guides 01–04) and an end-to-end sample, see the [Learning Hub](guides/README.md), [Guide 3: Declarative State Sync & One-Shot Effects](guides/03-sync-state-and-effects.md), and [examples/high_level/main.cpp](../examples/high_level/main.cpp).

### Policy & Environment (`runtime.hpp`)

| Symbol | Thread Safety | Semantics |
| --- | --- | --- |
| `RunMode` | Value type | `Live`, `Recording`, `RecordingPaused`, `Replay`, `ReplayPaused`, `Preview`, `Exporting` |
| `runMode()` / `runMode(State const&)` | Lock-free, any thread | Maps `State` to `RunMode` (defaults to `RunMode::Live` when Playback is absent) |
| `shouldRenderModHud()` / `shouldRenderModHud(State const&)` | Lock-free, any thread | Returns `s.shouldShowModHud()` (`true` when Playback is absent) |
| `shouldPlayEffects()` / `shouldPlayEffects(State const&)` | Lock-free, any thread | Returns `!s.isCatchingUp()` (`true` when Playback is absent) |
| `allowsPlayerInput()` / `allowsPlayerInput(State const&)` | Lock-free, any thread | Returns `!s.isReplaying() && !s.isExporting()` (`true` when Playback is absent) |
| `allowsCameraControl()` / `allowsCameraControl(State const&)` | Lock-free, any thread | Returns `!s.isReplaying() && !s.isExporting() && !s.isCameraPreviewing()` (`true` when absent) |
| `viewActorId(liveLocalActorId)` / `viewActorId(State const&, liveLocalActorId)` | Lock-free, any thread | Returns `liveLocalActorId` outside replay, `followedActorRuntimeId` in 1st/3rd-person replay, `0` in freecam |

### Timeline & Session Lifecycle (`runtime.hpp`)

| Symbol | Thread Safety | Key Members / Semantics |
| --- | --- | --- |
| `ClockStep` | Value type | `timeSeconds`, `tick`, `dtSeconds`, `speed`, `inReplay`, `paused`, `jumped` |
| `TimelineClock` | Per-consumer / any thread | `kTicksPerSecond` (`20.0`), `kSecondsPerTick` (`0.05`), `advance([pbState,] frameAlpha, realDtSeconds)`, `reset()` |
| `SessionCallbacks` | Struct | `onRecordingStart`, `onRecordingStop`, `onReplayEnter`, `onReplayExit`, `onSeek(tick, generation)`, `onExportStart`, `onExportEnd`, `onCameraModeChange(prev, curr)`, `onModHudVisibilityChange(visible)`, `onRunModeChange(prev, curr)` |
| `SessionTracker` | Caller-owned | Edge-detector with `update([current,] callbacks)`, `reset()`, `lastRunMode()` |
| `observeSession(callbacks)` / `SessionSubscription` | Client thread only | Registers a `SessionCallbacks` observer driven by `tick()`; RAII move-only handle with `active()`, `unsubscribe()` |
| `tick()` | Client thread only | Calls `registerPendingChannels()` and dispatches `SessionTracker` transitions to active `observeSession()` subscribers |

### Declarative Schema & Interpolation (`schema.hpp`)

| Symbol | Semantics |
| --- | --- |
| `Schema<T>` | Specialize with `static constexpr auto fields = std::tuple{ field(&T::m), ... };` (or `static auto fields()`), plus optional `version` (default `1`) and `minVersion` (default `1`). Automatically provides `Codec<T>`. |
| `field(&T::member)` (`FieldSpec`) | `.since(version [, defaultValue])`, `.step()` (`BlendMode::Step`, default), `.lerp()` (`BlendMode::Linear`), `.lerpAngleDeg()` (`BlendMode::AngleDeg`), `.lerpAngleRad()` (`BlendMode::AngleRad`), `.varint()` (LEB128/ZigZag for non-bool integrals) |
| Built-in `Codec<T>` | Built-in specializations for `bool`, fixed integers (`u8`..`u64`, `i8`..`i64`), `float`, `double`, `std::string`, enums, `std::array<T, N>`, `std::vector<T>`, `std::optional<T>`, and `Schema<T>` structs |
| `Lerp<T>`, `lerpAngleDeg`, `lerpAngleRad`, `blend(prev, curr, alpha)` | Specialize `Lerp<T>::blend(prev, curr, alpha)` for custom types (built-in for `float`/`double`). `blend()` uses `Lerp<T>`, else per-field `Schema<T>`, else returns `curr`. |

### Synced Variables, Effects & Render Mirror (`sync.hpp`)

See [Guide 3: Declarative State Sync & One-Shot Effects](guides/03-sync-state-and-effects.md) for usage patterns.

| Symbol | Thread Safety | Key Methods & Options |
| --- | --- | --- |
| `LocalVar<T>` | Client thread only | Local player client state (remapped to `recordedPlayerRuntimeId` during replay). `VarOptions<T>` (`onReplayChange(actorId, prev, curr)`, `onReset()`, `interpolate = true`); `sync(liveLocalActorId, liveValue)`, `sample(actorId, frameAlpha = 0.0f)`, `sampleLocal(frameAlpha = 0.0f)`, `resolve(actorId, liveValue, frameAlpha = 0.0f)`, `resolveLocal(liveValue, frameAlpha = 0.0f)`, `channel()`, `ensureRegistered()`, `unregister()` |
| `ActorVar<T>` | Client thread only | Per-actor client state (`VarOptions<T>`); `sync(actorId, liveValue)`, `sample(actorId, frameAlpha = 0.0f)`, `resolve(actorId, liveValue, frameAlpha = 0.0f)`, `channel()`, `ensureRegistered()`, `unregister()` |
| `GlobalVar<T>` | Client thread only | World-global state under `kGlobalActorId` (`GlobalVarOptions<T>`: `onReplayChange(prev, curr)`, `onReset()`, `interpolate = true`); `sync(liveValue)`, `sample(frameAlpha = 0.0f)`, `resolve(liveValue, frameAlpha = 0.0f)`, `channel()`, `ensureRegistered()`, `unregister()` |
| `Effect<T>` / `Effect<void>` | Client thread only | One-shot effect on `EventChannel` (`EffectOptions`: `onReset()`, `deliverCatchUp = false`, `retainHistory = false`); `trigger([actorId,] event)` / `triggerGlobal(...)`, `recordOnly([actorId,] event)` / `recordOnlyGlobal(...)`, `channel()`, `ensureRegistered()`, `unregister()` |
| `RenderMirror<T>` | Writer: client thread; Readers: any thread | Snapshot bridge (`kLockFree` atomic seqlock for trivially copyable, default-constructible `T`; mutex fallback otherwise). `publish(value)`, `clear()`, `hasValue()`, `load()`, `tryLoad()`, `version()` |

## Troubleshooting

- **`status() == ChannelStatus::Unsupported`:** Playback is loaded, but `playback_acquire_api(PLAYBACK_API_VERSION)` returned `NULL` or an incompatible `PlaybackApiV1` table. Update Playback.
- **`status() == ChannelStatus::Rejected`:** Empty name, name > 64 bytes, or duplicate channel name already registered.
- **Callback-only channel never fires:** Remember `state()` does not register channels; call `playback::sdk::registerPendingChannels()` or `channel.ensureRegistered()` on the client thread.
- **`write()` / `writeIfChanged()` returns `false`:** Check that Playback is recording and not paused, `Writer::ok()` is `true` and `!Writer::overflowed()`, and for `writeIfChanged()` note that unchanged values are intentionally skipped until the value changes, recording stops, or `resetWriteCache()` is called (call `writeIfChanged()` every client tick).
- **Non-zero `decodeErrors()`:** Version mismatch (2-arg reader), rejected version (3-arg reader), `Reader` underflow/invalid bool/varuint, unread trailing bytes (`!reader.done()`), or decoder exception.
- **Non-zero `callbackErrors()`:** Uncaught exception thrown inside `onRecord`, `onEvent`, or `onReset`.
