English | [简体中文](integration.zh-CN.md)

# Integration Guide (V1)

This reference covers the V1 C++20 SDK (`dist/playback_sdk.hpp` or `include/playback/sdk/playback.hpp`). All C++ types live in `namespace playback::sdk`.

If you are starting from scratch, read the [Step-by-Step Tutorial](tutorial.md) first. For a combined `StateChannel` + `EventChannel` write-on-change example, see [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp) and [examples/flashlight/main.cpp](../examples/flashlight/main.cpp).

## Vendoring and Dependencies

Copy `dist/playback_sdk.hpp` into your mod's source tree (or use the xmake package). `dist/playback_sdk.hpp` is generated from `include/playback/sdk/abi.h` and `include/playback/sdk/playback.hpp`, so C++ mods need only one file and link nothing against Playback.

Declare Playback as an optional dependency in your mod's LeviLamina `manifest.json` so Playback loads first when installed while your mod still loads when Playback is absent:

```json
"optionalDependencies": [{ "name": "playback" }]
```

## Choosing `StateChannel<T>` vs `EventChannel<T>`

V1 separates persistent state from one-shot events into two explicit semantic channel types:

| Feature | `StateChannel<T>` (`PLAYBACK_CHANNEL_STATE`) | `EventChannel<T>` (`PLAYBACK_CHANNEL_EVENT`) |
| --- | --- | --- |
| Best for | Continuous/persistent state (flashlight, animation pose, weapon state, HUD mode) | Edge-triggered one-shot effects (sounds, particles, flashes, impulses) |
| Chunk boundary snapshots | Yes — latest payload per `(channel, actor)` is snapshotted automatically | No — events are never snapshotted at chunk boundaries |
| Late-join catch-up | Yes — active state entries are delivered with `baseline = true, catchUp = true` on registration | No |
| Seek catch-up behavior | Delivered so the per-actor store rebuilds completely | Silently dropped by default (`deliverCatchUp = false`) |
| Built-in store | Per-actor sorted timeline (`latest()`, `sample()`, `range()`) | Disabled by default (`retainHistory = false`, zero overhead) |
| Deduplication helper | `writeIfChanged(actor, value)` (when `T` satisfies `std::equality_comparable`) | N/A (`write(actor, value)` / `write(value)`) |

## Channel Lifecycle and Automatic Registration

Define `StateChannel<T>` and `EventChannel<T>` as static or global objects. Their constructors never touch Playback, and their destructors check `!processShuttingDown() && playbackLoaded()` before calling `unregisterChannel`, so static channels are safe at startup, process exit, and dynamic unload.

```cpp
playback::sdk::StateChannel<MyState> gState{"mymod:state", 1, {
    .onRecord = [](playback::sdk::Record<MyState> const& rec) { /* ... */ },
    .onReset = []() { /* ... */ },
}};

playback::sdk::EventChannel<MySound> gSound{"mymod:sound", 1, {
    .onEvent = [](playback::sdk::Record<MySound> const& rec) { /* plays only when not catching up */ },
    .onReset = []() { /* ... */ },
}};
```

- **Channel names:** Prefix with your mod ID. Names must be non-empty and at most `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` (64) bytes.
- **Install callbacks at definition:** Pass callbacks in the constructor (`StateChannelCallbacks<T>` / `EventChannelCallbacks<T>`) to avoid static initialization order issues. Runtime setters (`onRecord`, `onEvent`, `onReset`) are also available.
- **Automatic registration:** Channels register automatically on first use of `write()`, `writeIfChanged()`, `latest()`, `sample()`, `hasRecords()`, `range()`, `state()`, `isRecording()`, `isReplaying()`, or `isCatchingUp()`.
- **Retry rules:** While `status()` is `NotLoaded` or `Rejected`, registration retries at most once per second. On `Unsupported`, retrying stops until `unregister()` is called or the API override changes.
- **Never destroy or unregister inside callbacks:** Do not destroy a channel or call `unregister()` from inside `onRecord`, `onEvent`, or `onReset`.

## Serialization (SBO `Writer` & `Reader`)

Specialize `Codec<T>` or pass encode/decode callables to the channel constructor:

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

- **`Writer` (SBO):** Uses a 256-byte inline stack buffer (`alignas(8)`) and spills lazily to a heap `std::vector<uint8_t>` only when payloads exceed 256 bytes — **zero heap allocation** for typical records. Methods: `boolean`, `u8`/`u16`/`u32`/`u64`, `i8`/`i16`/`i32`/`i64`, `f32`, `f64`, `varuint` (LEB128), `varint` (ZigZag LEB128), `bytes(span)`, `string(string_view)`, `data()`, `size()`, `view()`, `clear()`, `ok()`, `overflowed()` (set if exceeding `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` = 16384 bytes).
- **`Reader`:** Matching reads plus `bytesView()`, `stringView()`, `skip(n)`, `remaining()`, `eof()`, `done()`, `ok()`, `fail()`. After `read()` returns `true`, channels require `reader.done()` (no unread trailing bytes); otherwise the record is rejected and `decodeErrors()` increments.

## Schema Versioning

- **Unversioned `Codec<T>::read(Reader&, T&)`:** Only records whose `channelVersion` equals the channel's `version` are decoded; mismatches increment `decodeErrors()`.
- **Versioned `Codec<T>::read(Reader&, T&, uint32_t recordedVersion)`:** Called for every record so newer mod builds can migrate older replays. Return `false` to reject unknown future versions. If both overloads exist, the 3-argument versioned overload is selected automatically.

## Querying State, Camera Mode & Timing

```cpp
if (auto const pb = playback::sdk::state(); pb && pb->isReplayActive()) {
    double const t = pb->interpolatedWorldTick(frameAlpha);
    if (auto const s = gState.sample(actorId, t)) {
        float value = s->current.value.progress;
        if (s->previous) {
            value = std::lerp(s->previous->value.progress, value, s->alpha);
        }
    }
}
```

- `State` provides `isRecording()`, `isRecordingPaused()`, `isReplayActive()`, `isReplayPaused()`, `isExporting()`, `isPreviewing()`, `shouldShowModHud()`, `isHideHudActive()`, `hasTickAlpha()`, `isCatchingUp()`, `isFreecam()`, `isFirstPerson()`, `isThirdPerson()`, and `interpolatedWorldTick(fallbackAlpha = 0.0f)`.
- Top-level shortcuts: `available()`, `state()`, `isRecording()`, `isReplaying()`, `isCatchingUp()`.
- `StateChannel::latest(actor)` returns the newest delivered record for `actor`; `latest(actor, tick)` returns the latest record with `r.tick <= tick`.
- `StateChannel::sample(actor, interpolatedTick)` returns `Sample<T>{current, previous, alpha}` where `previous` is populated only when `current.tick == floor(interpolatedTick)` and `!current.baseline`, avoiding bogus interpolation across holds or chunk baseline jumps.

## Actor IDs

Pass the live runtime ID of the actor when calling `write(actorRuntimeId, value)` or `writeIfChanged(actorRuntimeId, value)` (or omit the actor ID to use `0` for world-global data). Writes for the live local player are remapped to `state()->recordedPlayerRuntimeId` during replay; non-player entities keep their runtime IDs unless re-spawned by the server.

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
    assert(rec && rec->baseline && rec->value.aiming && rec->value.ammo == 30);
}
```

Key `FakePlayback` controls:

- `setRecording(active, paused)` / `setReplay(active, paused)` / `setExporting(b)` / `setPreviewing(b)` / `setCatchingUp(b)` / `setCameraMode(mode)`
- `setCurrentTick(tick)` / `setTickAlpha(std::optional<float>)` / `setLocalPlayer(liveId, replayId)`
- `captureChunkBaseline()` / `seekToChunk(chunkIndex, targetTick)` — simulates chunk boundary baselines (`PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP`) and chunk delta replay
- Late-join catch-up — registering a `StateChannel` after replay state has been delivered immediately replays active state entries as `BASELINE | CATCH_UP`
- `deliverTick(tick, catchUp)` / `advanceTick(catchUp)` / `replayAll(catchUp)` / `deliver(...)` / `deliverRaw(...)` / `reset()`
- `setLoaded(false)` / `setSupported(false)` / `setRejectRegistrations(true)` / `setReportedStateSize(size)` / `setShutdownInProgress(true)` / `setPlaybackModuleLoaded(false)`

## Troubleshooting

- **`status() == ChannelStatus::Unsupported`:** Playback is loaded, but `playback_acquire_api(PLAYBACK_API_VERSION)` returned `NULL` or an incompatible `PlaybackApiV1` table. Update Playback.
- **`status() == ChannelStatus::Rejected`:** Empty name, name > 64 bytes, or duplicate channel name already registered.
- **`write()` / `writeIfChanged()` returns `false`:** Check that Playback is recording and not paused, `Writer::ok()` is `true` and `!Writer::overflowed()`, and for `writeIfChanged()` note that unchanged values are intentionally skipped until the value changes, recording stops, or `resetWriteCache()` is called.
- **Non-zero `decodeErrors()`:** Version mismatch (2-arg reader), rejected version (3-arg reader), `Reader` underflow/invalid bool/varuint, unread trailing bytes (`!reader.done()`), or an exception thrown inside a callback.
