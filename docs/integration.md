English | [简体中文](integration.zh-CN.md)

# Integration Guide

This reference covers `playback.hpp` (`include/playback/sdk/playback.hpp`). All C++ types live in `namespace playback::sdk`.

If you are starting from scratch, read the [Step-by-Step Tutorial](tutorial.md) first. For a write-on-change example, see [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp) and [examples/flashlight/main.cpp](../examples/flashlight/main.cpp).

## Vendoring and Dependencies

Copy `include/playback/sdk/playback.hpp` into your mod's source tree (or use the xmake package). `playback.hpp` embeds `abi.h` verbatim, so C++ mods need only one header and link nothing against `playback.dll`.

Declare Playback as an optional dependency in your mod's LeviLamina `manifest.json` so Playback loads first when installed while your mod still loads when Playback is absent (add a `version` range when you need a minimum Playback version):

```json
"optionalDependencies": [{ "name": "playback" }]
```

## Channel Lifecycle and Automatic Registration

Define `Channel<T>` as a static or global object. Its constructor never touches `playback.dll`, and its destructor checks whether the process is shutting down or `playback.dll` has already unloaded before calling unregister, so static channels are safe at both startup and shutdown with no manual cleanup.

```cpp
playback::sdk::Channel<MyState> gChannel{"mymod:state", 1, {
    .onRecord = [](playback::sdk::Record<MyState> const& rec) { /* ... */ },
    .onReset = []() { /* ... */ },
}};
```

- **Channel names:** Prefix with your mod ID. Names must be non-empty and at most `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` (64) bytes.
- **Install callbacks at definition:** Pass `.onRecord` and `.onReset` via `ChannelCallbacks<T>` (`Channel<T>::Callbacks`) in the constructor rather than calling `onRecord()` / `onReset()` from another static object's constructor, which is vulnerable to static initialization order fiasco. The `onRecord()` and `onReset()` setters remain available for runtime changes.
- **Automatic registration:** Channels register themselves automatically on first use of `write()`, `latest()`, `sample()`, `hasRecords()`, `range()`, `state()`, or `isCatchingUp()`.
- **Pre-replay requirement:** Playback only delivers records to channels that are already registered when the timeline reaches those ticks. Call `playback::sdk::state()` (or any channel method) on world join or every client tick so even a replay-only mod registers before a replay starts.
- **Retry rules:** While `status()` is `ChannelStatus::NotLoaded` or `ChannelStatus::Rejected`, registration retries at most once per second. On `ChannelStatus::Unsupported`, retrying stops until `reset()` is called. `ensureRegistered()` is still available if you want to trigger an attempt explicitly or inspect `status()`.
- **Never destroy or reset inside callbacks:** Do not destroy a channel or call `reset()` from inside `onRecord` or `onReset`.

## Serialization

Provide a serializer either by specializing `Codec<T>` or by passing `EncodeFn` and `DecodeFn` (or `VersionedDecodeFn`) callables to the `Channel<T>` constructor:

```cpp
template <>
struct playback::sdk::Codec<MyState> {
    static void write(Writer& w, MyState const& v) {
        w.putBool(v.aiming);
        w.putU16(v.ammo);
        w.putF32(v.reloadProgress);
        w.putString(v.weaponId);
    }

    static bool read(Reader& r, MyState& out) {
        out.aiming = r.getBool();
        out.ammo = r.getU16();
        out.reloadProgress = r.getF32();
        out.weaponId = r.getString();
        return r.ok();
    }
};
```

`Writer` encodes integers and IEEE 754 floats in little-endian byte order (`putBool`, `putU8`/`putI8` through `putU64`/`putI64`, `putF32`, `putF64`, `putString`, `putBytes`). `Reader` reads matching types and keeps a sticky `ok()` flag. Call `r.fail()` inside `read()` to reject invalid field values.

After `decode` returns `true`, `Channel<T>` checks `reader.done()`. Any unread trailing bytes reject the record and increment `decodeErrors()`.

## Recording Data

### Actor IDs

Pass the live runtime ID of the actor the state belongs to when calling `write(actorRuntimeId, value)`. Pass `0` for global or non-actor state.

Only writes with the live local player's runtime ID are rewritten to the replay's `recordedPlayerRuntimeId`. Non-player actors (other players, mobs, items, projectiles) keep their original runtime IDs in the replay level, including after snapshot reloads, because Playback replays the original spawn packets.

If the server re-spawns an entity with a new runtime ID (for example, after it leaves view and returns), records written before and after carry different runtime IDs. Playback tracks entities by `ActorUniqueID` internally for this reason.

IDs stored inside your payload bytes are never rewritten. Do not put the local player's runtime ID inside a payload; pass it as the `actorRuntimeId` argument to `write()`. When a payload must reference another entity, store its `ActorUniqueID`.

### Write Frequency and Size Limits

For tiny records (a few bytes), writing every tick while recording is simple and ensures every tick has data. For larger payloads, write only when state changes, plus once when recording starts or resumes:

```cpp
void recordTick(int64_t actorId, MyState const& live) {
    auto const st = playback::sdk::state();
    bool const recording = st && st->isRecording && !st->isRecordingPaused;
    if (!recording) {
        hasSnapshot = false;
        return;
    }
    if (!hasSnapshot || live != lastWritten) {
        if (gChannel.write(actorId, live)) {
            lastWritten = live;
            hasSnapshot = true;
        }
    }
}
```

Each record is limited to `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` (16384 bytes), and Playback caps pending writes at 4096 records per tick across all channels. `write()` returns `false` if the channel is not registered, nothing is recording, recording is paused, `Writer::ok()` is `false`, the encoded payload exceeds 16384 bytes, or 4096 records are already pending for the current tick.

## Versioning

Every channel has a `uint32_t` format version passed to `Channel<T>`. Writes are always tagged with the channel's current version, and every delivered `Record<T>` carries the version it was written with in `record.version`.

- **Version-strict `Codec<T>`:** Implementing `static bool read(Reader&, T&)` decodes only records whose recorded version equals `channel.version()`. Records of other versions are dropped and counted in `decodeErrors()`.
- **Versioned `Codec<T>`:** Implementing `static bool read(Reader&, T&, uint32_t recordedVersion)` receives every record regardless of version so old layouts can be decoded into the current struct. Return `false` to reject an unsupported version (for example, a newer version); rejected records are dropped and counted in `decodeErrors()`. If both `read` overloads exist, the 3-argument overload is used.
- **Callable constructors:** `DecodeFn` (`bool(Reader&, T&)`) is version-strict, while `VersionedDecodeFn` (`bool(Reader&, T&, uint32_t)`) receives every version. Passing `nullptr` or a generic variadic lambda as the decoder is ambiguous; pass `DecodeFn{}` or `VersionedDecodeFn{}` explicitly.

When changing a payload layout, bump the channel version, write the new layout in `write()`, and keep a 3-argument `read()` that handles each older version so existing replays continue to work:

```cpp
struct WeaponState {
    uint16_t ammo = 0;
    float spread = 0.0f; // Added in v2.
};

template <>
struct playback::sdk::Codec<WeaponState> {
    static void write(Writer& w, WeaponState const& v) {
        w.putU16(v.ammo);
        w.putF32(v.spread);
    }

    static bool read(Reader& r, WeaponState& out, uint32_t recordedVersion) {
        if (recordedVersion == 1) {
            out.ammo = r.getU16();
            out.spread = 0.0f;
            return r.ok();
        }
        if (recordedVersion == 2) {
            out.ammo = r.getU16();
            out.spread = r.getF32();
            return r.ok();
        }
        return false; // Reject unknown or newer versions.
    }
};

playback::sdk::Channel<WeaponState> gWeaponChannel{"mymod:weapon", 2};
```

## Receiving Records in Replay

### Built-In Per-Actor Store

By default (`storeRecords() == true`), `Channel<T>` stores decoded records per actor sorted by tick, preserving arrival order for records on the same tick.

- `hasRecords(actorRuntimeId)` reports whether any records exist for an actor.
- `latest(actorRuntimeId, tick)` returns `std::optional<Record<T>>` containing the most recent record at or before `tick`.
- `sample(actorRuntimeId, t)` returns `std::optional<Sample<T>>` for continuous replay time `t` (such as `replayTick(*st, frameAlpha)`), or `std::nullopt` when `t` is negative/NaN or no record exists at or before `floor(t)`:
  - `Sample<T>::current`: `Record<T> const&`, latest record at or before `floor(t)` (same as `latest(actor, floor(t))`). Use it for discrete state.
  - `Sample<T>::previous`: `Record<T> const*`, set only when `current.tick == floor(t)`: the latest record before `current`. It is `nullptr` when `current` is older (nothing changed during that tick, so the value holds) or when `current` is the actor's first record.
  - `Sample<T>::alpha`: `float` in `[0, 1)`, equal to `t - floor(t)`.
  - **Pointer lifetime:** `current` and `previous` point into the channel's internal store and remain valid only until the next record delivery, reset, `clearStore()`, or channel destruction. Copy any data you need to keep.
- `range(actorRuntimeId, fromTick, toTick)` returns all records in the inclusive interval `[fromTick, toTick]`.
- `clearStore()` clears stored records without unregistering the channel.

If you maintain your own storage, call `setStoreRecords(false)` and handle incoming records in `onRecord`.

### Callbacks, Catch-Up Records, and Resets

Each `Record<T>` has five fields: `tick`, `actor`, `catchUp`, `value`, and `version`.

```cpp
playback::sdk::Channel<MyState> gChannel{"mymod:state", 1, {
    .onRecord = [](playback::sdk::Record<MyState> const& rec) {
        if (rec.catchUp) {
            return; // Rebuilding state during a seek. Skip sounds and particles.
        }
        if (rec.value.justFired) {
            playShotSound(rec.actor);
        }
    },
    .onReset = []() {
        activeAnimations.clear(); // Replay loaded, stopped, or rewound.
    },
}};
```

- **Order of operations:** When `storeRecords()` is enabled, the record is inserted into the store before `onRecord` runs. On reset, the store is cleared and `resetCount()` is incremented before `onReset` runs.
- **Forward seek without snapshot reload:** `onReset` does not run. Records with `tick < target` arrive with `rec.catchUp == true`, and the record at `target` arrives with `rec.catchUp == false`.
- **Backward seek or snapshot-reloading forward seek:** `onReset` runs first, then records with `tick < target` arrive with `rec.catchUp == true`, and the record at `target` arrives with `rec.catchUp == false`.
- **Replay load and stop:** `onReset` also runs when a replay loads and when it stops. Clear any derived caches, active animations, or interpolation state there.
- **Skip one-shot effects during catch-up:** Never fire sounds, particles, or other one-shot effects when `rec.catchUp` is `true`.
- **Late registration:** Records for a channel that was not registered at delivery time are skipped and are only delivered again after the next rewind.
- **Exception safety:** Exceptions thrown from `decode`, `onRecord`, or `onReset` are caught before returning across the C ABI boundary and increment `decodeErrors()`.

### Detecting Seek Catch-Up Outside `onRecord`

`State::isCatchingUp` and the shortcut `playback::sdk::isCatchingUp()` are `true` while Playback fast-forwards recorded packets and records to reach a seek target. This includes applying a snapshot during a seek and applying the initial snapshot when a replay loads.

Code running during catch-up is rebuilding state. Keep applying state changes, and skip one-shot effects such as sounds, particles, screens, and chat or toast messages.

Inside `onRecord`, `isCatchingUp()` matches `record.catchUp`. Use `isCatchingUp()` in code that does not receive a `Record`, mainly LeviLamina custom packet handlers: Playback records custom packets and replays them to your mod's own handler, including during catch-up.

```cpp
void onCustomPacket(MyPacket const& pkt) {
    applyPacketState(pkt);
    if (!playback::sdk::isCatchingUp()) {
        playSound(pkt.soundId);
    }
}
```

A seek can span several frames; `isCatchingUp()` stays `true` between frames, including in render callbacks. It returns `false` when Playback is absent and on older Playback builds whose `PlaybackCompatState` is 80 bytes (`isCatchingUp` was added at offset 80, making the struct 88 bytes).

## Replay Timing and Interpolation

Call `playback::sdk::state()` to read the current `State` snapshot, and use `replayTick()` (or `replaySeconds()`) for animation timing:

- `replayClockTick`: world tick, published atomically with `replayPartial` and `seekGeneration`. Use it through `replayTick()` rather than reading `currentTick` for animation timing.
- `currentTick` and `totalTicks`: editor playhead tick and total replay ticks (`currentTick` is `0` outside replay). `currentTick` jumps immediately to a pending seek target and continues advancing during preview freeze tracks.
- `replayTimeSeconds`: playhead time in seconds; not smooth during export.
- `hasReplayPartial` and `replayPartial`:
  - In preview, `hasReplayPartial` is `true`, and `replayPartial` ramps `0` to `1` per tick scaled by `replaySpeed`. While paused (`isReplayPaused == true`), `replayPartial` holds steady so interpolated values hold.
  - During export (`isExporting == true`), Playback publishes the frame's partial so `replayTick()` works unchanged. Passing your render hook's `frameAlpha` to `replayTick(st, frameAlpha)` or `replaySeconds(st, frameAlpha)` still provides a fallback if an older Playback build reports `hasReplayPartial == false`.
- `replayTick(State const& s, float frameAlpha = 0.0f)`: returns `0.0` outside replay, and `max(0.0, replayClockTick - 1 + partial)` during replay, where `partial` is clamped `replayPartial` when `hasReplayPartial` is `true` and clamped `frameAlpha` otherwise.
- `replaySeconds(State const& s, float frameAlpha = 0.0f)`: returns `replayTick(s, frameAlpha) / 20.0`.
- `isReplayPaused` and `replaySpeed`: while paused, `replayTick()` and blended values hold; scale frame-delta effects by `replaySpeed` (and freeze them when paused).
- `seekGeneration`: increments on replay start, replay stop, seeks that reload a snapshot (all backward seeks and some long forward seeks), and when a bulk catch-up finishes. It does not increment on short forward seeks. Use `onReset` and `Record::catchUp` to manage state, and `seekGeneration` only to drop interpolation history.

### Record Tick Semantics and Smoothing

A write made during client tick `N` before Playback's end-of-tick flush gets tick `N`; writes from render frames after that flush get tick `N + 1`. During replay, records for tick `N` are delivered just before `replayClockTick` advances from `N` to `N + 1`. Rendered entity poses are at `(replayClockTick - 1) + partial`, which matches `replayTick()` and `Record::tick` (state recorded at tick `N` applies from `N`).

Use `Channel::sample(actor, replayTick(*st, frameAlpha))` for rendering. A smooth value is:

```cpp
float value = std::lerp(s->previous ? s->previous->value : s->current.value, s->current.value, s->alpha);
```

This is one tick behind, matching vanilla entities, because only records up to `floor(t)` have been delivered. When no record was written at `floor(t)` (a gap in write-on-change data), `s->current` is from an earlier tick and `s->previous` is `nullptr`, so the value holds steady instead of drifting across the gap. While paused, `replayTick()` stays constant and the blended value holds. You can also store sub-tick timing inside your payload (for example, milliseconds into the tick) and compare it against `replayTick()`.

## Driving Visuals During Replay

Check `State` before reading live gameplay variables for rendering or HUD hooks:

- `isReplayActive`: `true` while a replay is active. Read state from your `Channel<T>` instead of live player or entity fields.
- `followedActorRuntimeId`: runtime ID of the actor whose view is rendered, whether it comes from follow mode or a first- or third-person camera keyframe, in preview and in video export.
- `recordedPlayerRuntimeId`: runtime ID of the recorded player in the replay level.
- `isFirstPersonFollow`: `true` when an actor's first-person view is rendered (follow mode or a first-person camera keyframe, also during export).
- `isThirdPersonFollow` and `isFreecam`: indicate third-person follow or free camera modes.
- `shouldShowModHud` and `isHideHudActive`: indicate whether mod HUD overlays should be drawn.
- `isExporting` and `isPreviewing`: indicate video export or timeline preview mode.

Per-entity rendering should query that entity's own runtime ID. Only first-person view model and HUD rendering for the camera's subject should use `followedActorRuntimeId`:

```cpp
bool getEntityState(int64_t entityRuntimeId, MyState& out, float frameAlpha = 0.0f) {
    auto const st = playback::sdk::state();
    if (!st || !st->isReplayActive) {
        return false; // Use live entity state.
    }
    if (auto const s = gChannel.sample(entityRuntimeId, playback::sdk::replayTick(*st, frameAlpha))) {
        out = s->current.value;
        return true;
    }
    return false;
}

bool getFirstPersonState(MyState& out, float frameAlpha = 0.0f) {
    auto const st = playback::sdk::state();
    if (!st || !st->isReplayActive || !st->isFirstPersonFollow) {
        return false; // Use live local-player view model / HUD state.
    }
    if (auto const s = gChannel.sample(st->followedActorRuntimeId, playback::sdk::replayTick(*st, frameAlpha))) {
        out = s->current.value;
        return true;
    }
    return false;
}
```

## Threading

All SDK functions (`available`, `state`, `isCatchingUp`, `replayTick`, `replaySeconds`), all `Channel<T>` methods, and all callbacks (`onRecord`, `onReset`) must run on the Minecraft client thread only. This includes render hooks that execute on the client thread, not background render or worker threads. The SDK performs no internal locking.

## Behaviour Without Playback

When `playback.dll` is not loaded:

- `available()` and `isCatchingUp()` return `false`.
- `state()` returns `std::nullopt`.
- `ensureRegistered()`, `write()`, and `hasRecords()` return `false`.
- `latest()` and `sample()` return `std::nullopt`; `range()` returns an empty vector.

Check `Channel<T>::status()` for diagnostics:

| `ChannelStatus` | Meaning |
| --- | --- |
| `NotLoaded` | `playback.dll` is not loaded yet, or the channel has not attempted registration yet. Retries up to once per second. |
| `Unsupported` | `playback.dll` is loaded but lacks the mod data channel exports (older Playback build). Stops retrying until `reset()`. |
| `Rejected` | Playback rejected registration (empty name, name over 64 bytes, or duplicate name). Retries up to once per second. |
| `Registered` | Channel is registered and active. |

`available()` checks only `playback_get_compat_state`, so it can return `true` while `channel.status()` is `ChannelStatus::Unsupported`.

## Known Limitation: Custom Packet State on Backward Seeks

State a mod builds solely from custom packet handlers receives no reset signal on a backward seek (only channels receive `onReset`). If a packet after the seek target set a map entry that no earlier packet overwrote, that entry can linger after rewinding. For state that must rewind cleanly, either store it in a `Channel<T>` or derive it from entity data that Playback's snapshot restores.

## Unit Testing with FakePlayback

Include `playback/sdk/testing.hpp` in your unit test binary. `playback::sdk::testing::FakePlayback` overrides the C ABI lookup for its scope using RAII so you can test recording, replay, seeks, resets, and error paths without launching the game.

`FakePlayback::writes()` stores each record as Playback would save it, so a write made with the live local player's runtime ID appears in `writes()` under the recorded player's replay ID (the second argument to `setLocalPlayer()`).

```cpp
#include "playback/sdk/playback.hpp"
#include "playback/sdk/testing.hpp"
#include <cassert>

void testStateRoundTrip() {
    playback::sdk::testing::FakePlayback fake;
    fake.setLocalPlayer(/*liveRuntimeId=*/100, /*replayRuntimeId=*/500);
    playback::sdk::Channel<MyState> ch{"mymod:state", 1};

    fake.setRecording(true);
    fake.setCurrentTick(40);
    assert(ch.write(100, MyState{true, 30, 0.0f, "rifle"}));
    assert(fake.writes().size() == 1 && fake.writes()[0].actor == 500);

    fake.setRecording(false);
    fake.setReplay(true);
    fake.setCurrentTick(40);
    fake.advanceTick(); // Delivers tick 40 and advances clock to 41; replayTick() == 40.0

    auto const st = playback::sdk::state();
    assert(st.has_value());
    auto const s = ch.sample(st->recordedPlayerRuntimeId, playback::sdk::replayTick(*st));
    assert(s.has_value() && s->current.actor == 500 && s->current.value.aiming && s->current.value.ammo == 30);

    fake.reset();
    assert(!ch.hasRecords(500));
    assert(ch.resetCount() == 1);
}
```

Useful `FakePlayback` controls:

- `setLocalPlayer(liveRuntimeId, replayRuntimeId)` — sets `recordedPlayerRuntimeId` and stores writes made with `liveRuntimeId` under `replayRuntimeId` in `writes()`.
- `setCurrentTick(tick)` — sets both `currentTick` and `replayClockTick`.
- `advanceTick(catchUp = false)` — delivers records written at the current `replayClockTick` `N` and advances the clock to `N + 1`, matching real Playback delivery order (use `replayAll(catchUp)` to deliver all captured writes at once, e.g. to simulate a bulk catch-up).
- `setReplayPartial(std::optional<float>)` — sets `hasReplayPartial` and `replayPartial` (pass `std::nullopt` to simulate an older Playback build with `hasReplayPartial == false`).
- `setLoaded(false)` — simulate Playback not installed.
- `setSupported(false)` — simulate an older Playback without mod data exports (`ChannelStatus::Unsupported`).
- `setRejectRegistrations(true)` — force registration rejection (`ChannelStatus::Rejected`).
- `deliver(...)` and `deliverRaw(...)` — deliver arbitrary records, wrong versions, truncated payloads, or `catchUp = true`. Delivering a catch-up record also sets `isCatchingUp()` for the duration of `onRecord`.
- `state().isCatchingUp = true` — simulate seek catch-up when testing custom packet handlers or render callbacks outside `onRecord`.
- `setReportedStateSize(80)` — simulate an older Playback build whose `PlaybackCompatState` predates `isCatchingUp` (pass `std::nullopt` to restore the full 88-byte struct).
- `setShutdownInProgress(true)` / `setPlaybackModuleLoaded(false)` — simulate process shutdown or an unloaded `playback.dll` to test safe channel destruction.
- `writes()`, `clearWrites()`, `isChannelRegistered(name)`, `registeredChannelCount()` — inspect recorded traffic and registrations.

## Troubleshooting

- **`status()` is `ChannelStatus::Unsupported`:** The installed `playback.dll` is too old and does not export mod data channel functions. Update Playback.
- **`status()` is `ChannelStatus::Rejected`:** The channel name is empty, exceeds `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` (64 bytes), or is already registered by another `Channel` instance. Registration retries once per second if the conflicting channel is later unregistered.
- **No records delivered during replay:**
  - Verify `state()` or a channel method ran before the replay passed those ticks so automatic registration completed in time. Skipped records are only seen again after a rewind.
  - Check `decodeErrors()`. Non-zero values mean a version mismatch (for a 2-argument decoder) or rejected version (from a 3-argument versioned decoder), a `Codec::read()` failure, trailing unread bytes (`!reader.done()`), or an exception inside a callback.
  - Confirm you are querying the replay actor ID (writes with the live local player's runtime ID are delivered as `state()->recordedPlayerRuntimeId`; non-player actors keep their original runtime ID unless re-spawned by the server).
- **`write()` returns `false`:** Check that the channel is registered, `state()->isRecording` is `true`, `state()->isRecordingPaused` is `false`, `Writer::ok()` stayed `true`, the serialized record does not exceed `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` (16384 bytes), and fewer than 4096 records are pending for the current tick.
