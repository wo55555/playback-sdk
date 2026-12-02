# Integration Guide

This guide covers integrating `playback/sdk/playback.hpp` into a Minecraft Bedrock client mod. All C++ types live in `namespace playback::sdk`.

For a complete working example, see [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp) and [examples/flashlight/main.cpp](../examples/flashlight/main.cpp).

## Channel Lifecycle

Construct `Channel<T>` during static or mod initialization. The constructor does not look up `playback.dll` or register anything.

```cpp
playback::sdk::Channel<MyState> gChannel("mymod:state", 1);
```

Choose a unique channel name prefixed with your mod ID. Names must be non-empty and at most `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` (64) bytes.

List Playback as an optional dependency in your mod's LeviLamina `manifest.json` so Playback loads first when installed while your mod still loads when Playback is absent (add a `version` range when you need a minimum Playback version):

```json
"optionalDependencies": [{ "name": "playback" }]
```

Call `ensureRegistered()` on world join or on every client tick (the retry loop still handles late loading):

```cpp
void onClientTick() {
    gChannel.ensureRegistered();
}
```

Do not rely on `write()` alone to register a channel. A replay-only consumer never calls `write()`, and records for a channel that was not registered at delivery time are skipped until the next rewind.

`ensureRegistered()` is cheap to call every tick:

- When `status()` is `ChannelStatus::Registered`, it returns `true` immediately.
- When `status()` is `ChannelStatus::NotLoaded`, it retries at most once per second.
- When `status()` is `ChannelStatus::Unsupported` or `ChannelStatus::Rejected`, it stops retrying until you call `reset()`.

Destroying a `Channel<T>` calls `reset()`, which unregisters the handle from Playback and clears stored records. Playback never destroys its channel registry, so unregistering during static destruction or process shutdown is safe. Do not destroy or call `reset()` on a channel from inside an `onRecord` or `onReset` callback.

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

`Writer` encodes integers and IEEE 754 floats in little-endian byte order (`putBool`, `putU8`/`putI8` through `putU64`/`putI64`, `putF32`, `putF64`, `putString`, `putBytes`). `Reader` reads the matching types and keeps a sticky `ok()` flag. Call `r.fail()` inside `read()` to reject invalid field values.

After `decode` returns `true`, `Channel<T>` also checks `reader.done()`. Any unread trailing bytes reject the record and increment `decodeErrors()`.

## Recording Data

### Actor IDs

Pass the live runtime ID of the actor the state belongs to when calling `write(actorRuntimeId, value)`. Pass `0` for global or non-actor state.

Only writes with the live local player's runtime ID are rewritten to the replay's `recordedPlayerRuntimeId`. Non-player actors (other players, mobs, items, projectiles) keep their original runtime IDs in the replay level, including after snapshot reloads, because Playback replays the original spawn packets.

If the server re-spawns an entity with a new runtime ID (for example, after it leaves view and returns), records written before and after carry different runtime IDs. Playback tracks entities by `ActorUniqueID` internally for this reason.

IDs stored inside your payload bytes are never rewritten. Do not put the local player's runtime ID inside a payload; pass it as the `actorRuntimeId` argument to `write()`. When a payload must reference another entity, store its `ActorUniqueID`.

### Write Frequency and Size Limits

Write only when state changes, plus an initial snapshot when a recording starts. For long recordings, periodic snapshots keep state self-contained if needed.

```cpp
void recordTick(int64_t actorId, MyState const& live) {
    auto const st = playback::sdk::state();
    if (!st || !st->isRecording || st->isRecordingPaused) {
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

Keep payloads small. Each record is limited to `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` (16384 bytes), and Playback caps pending writes at 4096 records per tick across channels. `write()` returns `false` if the channel is not registered, nothing is recording, recording is paused, `Writer::ok()` is `false`, the encoded payload exceeds 16384 bytes, or 4096 records are already pending for the current tick.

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

playback::sdk::Channel<WeaponState> gWeaponChannel("mymod:weapon", 2);
```

## Receiving Records in Replay

### Built-In Per-Actor Store

By default (`storeRecords() == true`), `Channel<T>` stores decoded records per actor sorted by tick, preserving arrival order for records on the same tick.

- `hasRecords(actorRuntimeId)` reports whether any records exist for an actor.
- `latest(actorRuntimeId, tick)` returns `std::optional<Record<T>>` containing the most recent record at or before `tick`.
- `range(actorRuntimeId, fromTick, toTick)` returns all records in the inclusive interval `[fromTick, toTick]`.
- `clearStore()` clears stored records without unregistering the channel.

If you maintain your own storage, call `setStoreRecords(false)` and handle incoming records in `onRecord()`.

### Callbacks, Catch-Up Records, and Resets

Register callbacks with `onRecord()` and `onReset()`. Each `Record<T>` has five fields: `tick`, `actor`, `catchUp`, `value`, and `version`.

```cpp
gChannel.onRecord([](playback::sdk::Record<MyState> const& rec) {
    if (rec.catchUp) {
        // Rebuilding state during a seek. Skip sounds and particles.
        return;
    }
    if (rec.value.justFired) {
        playShotSound(rec.actor);
    }
});

gChannel.onReset([]() {
    // Replay loaded, stopped, or rewound. Drop derived state.
    activeAnimations.clear();
});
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
  - In preview, `hasReplayPartial` is `true`, and `replayPartial` ramps `0` to `1` per tick scaled by `replaySpeed` (held while `isReplayPaused` is `true`).
  - During export (`isExporting == true`), `hasReplayPartial` is `false` and the sub-tick fraction exists only in the game's native render alpha. Pass that alpha as `frameAlpha` to `replayTick(st, frameAlpha)` or `replaySeconds(st, frameAlpha)` from your render hook.
- `replayTick(State const& s, float frameAlpha = 0.0f)`: returns `0.0` outside replay, and `max(0.0, replayClockTick - 1 + partial)` during replay, where `partial` is clamped `replayPartial` when `hasReplayPartial` is `true` and clamped `frameAlpha` otherwise.
- `replaySeconds(State const& s, float frameAlpha = 0.0f)`: returns `replayTick(s, frameAlpha) / 20.0`.
- `isReplayPaused` and `replaySpeed`: freeze time-based effects when paused, and scale frame-delta effects by `replaySpeed`.
- `seekGeneration`: increments on replay start, replay stop, seeks that reload a snapshot (all backward seeks and some long forward seeks), and when a bulk catch-up finishes. It does not increment on short forward seeks. Use `onReset` and `Record::catchUp` to manage state, and `seekGeneration` only to drop interpolation history.

### Record Tick Semantics and Smoothing

A write made during client tick `N` before Playback's end-of-tick flush gets tick `N`; writes from render frames after that flush get tick `N + 1`. During replay, records for tick `N` are delivered just before `replayClockTick` advances to `N + 1`. Rendered entity poses are at `(replayClockTick - 1) + partial`, which matches `replayTick()` and `Record::tick` (state recorded at tick `N` applies from `N`).

Because Playback delivers records as the timeline reaches them, the built-in store only contains records already delivered and cannot look ahead to future records. To smooth a value, animate from the previous record's value toward the newest one using the fractional part of `replayTick()`, or store sub-tick timing inside your payload (for example, milliseconds into the tick) and compare it against `replayTick()`.

## Driving Visuals During Replay

Check `State` before reading live gameplay variables for rendering or HUD hooks:

- `isReplayActive`: `true` while a replay is active. Read state from your `Channel<T>` instead of live player or entity fields.
- `followedActorRuntimeId`: runtime ID of the actor the replay camera is following.
- `recordedPlayerRuntimeId`: runtime ID of the recorded player in the replay level.
- `isFirstPersonFollow`: `true` when the replay camera is in first-person follow mode.
- `isThirdPersonFollow` and `isFreecam`: indicate third-person follow or free camera modes.
- `shouldShowModHud` and `isHideHudActive`: indicate whether mod HUD overlays should be drawn.
- `isExporting` and `isPreviewing`: indicate video export or timeline preview mode.

Per-entity rendering should query that entity's own runtime ID. Only first-person view model and HUD rendering for the camera's subject should use `followedActorRuntimeId`:

```cpp
#include <cmath>

bool getEntityState(int64_t entityRuntimeId, MyState& out, float frameAlpha = 0.0f) {
    auto const st = playback::sdk::state();
    if (!st || !st->isReplayActive) {
        return false; // Use live entity state.
    }
    auto const tick = static_cast<int64_t>(std::floor(playback::sdk::replayTick(*st, frameAlpha)));
    if (auto const rec = gChannel.latest(entityRuntimeId, tick)) {
        out = rec->value;
        return true;
    }
    return false;
}

bool getFirstPersonState(MyState& out, float frameAlpha = 0.0f) {
    auto const st = playback::sdk::state();
    if (!st || !st->isReplayActive || !st->isFirstPersonFollow) {
        return false; // Use live local-player view model / HUD state.
    }
    auto const tick = static_cast<int64_t>(std::floor(playback::sdk::replayTick(*st, frameAlpha)));
    if (auto const rec = gChannel.latest(st->followedActorRuntimeId, tick)) {
        out = rec->value;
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
- `ensureRegistered()` and `write()` return `false`.
- `latest()` returns `std::nullopt` and `range()` returns an empty vector.

Check `Channel<T>::status()` for diagnostics:

| `ChannelStatus` | Meaning |
| --- | --- |
| `NotLoaded` | `playback.dll` is not loaded yet, or `ensureRegistered()` has not run. Retries up to once per second. |
| `Unsupported` | `playback.dll` is loaded but lacks the mod data channel exports (older Playback build). Stops retrying until `reset()`. |
| `Rejected` | Playback rejected registration (empty name, name over 64 bytes, or duplicate name). Stops retrying until `reset()`. |
| `Registered` | Channel is registered and active. |

`available()` checks only `playback_get_compat_state`, so it can return `true` while `channel.status()` is `ChannelStatus::Unsupported`.

## Unit Testing with FakePlayback

Include `playback/sdk/testing.hpp` in your unit test binary. `playback::sdk::testing::FakePlayback` overrides the C ABI lookup for its scope using RAII so you can test recording, replay, seeks, resets, and error paths without launching the game.

```cpp
#include "playback/sdk/playback.hpp"
#include "playback/sdk/testing.hpp"
#include <cassert>
#include <cmath>

void testStateRoundTrip() {
    playback::sdk::testing::FakePlayback fake;
    fake.setLocalPlayer(/*liveRuntimeId=*/100, /*replayRuntimeId=*/500);
    playback::sdk::Channel<MyState> ch("mymod:state", 1);

    fake.setRecording(true);
    fake.setCurrentTick(40);
    assert(ch.write(100, MyState{true, 30, 0.0f, "rifle"}));
    assert(fake.writes().size() == 1);

    fake.setRecording(false);
    fake.setReplay(true);
    fake.replayAll(/*catchUp=*/false);
    fake.setCurrentTick(41); // Sets currentTick and replayClockTick; replayTick() == 40.0

    auto const st = playback::sdk::state();
    assert(st.has_value());
    auto const tick = static_cast<int64_t>(std::floor(playback::sdk::replayTick(*st)));
    auto const rec = ch.latest(st->recordedPlayerRuntimeId, tick);
    assert(rec.has_value() && rec->actor == 500 && rec->value.aiming && rec->value.ammo == 30);

    fake.reset();
    assert(!ch.hasRecords(500));
    assert(ch.resetCount() == 1);
}
```

Useful `FakePlayback` controls:

- `setLocalPlayer(liveRuntimeId, replayRuntimeId)` — sets `recordedPlayerRuntimeId` and rewrites writes with `liveRuntimeId` to `replayRuntimeId` during replay.
- `setCurrentTick(tick)` — sets both `currentTick` and `replayClockTick`.
- `setReplayPartial(std::optional<float>)` — sets `hasReplayPartial` and `replayPartial` (pass `std::nullopt` to simulate export mode).
- `setLoaded(false)` — simulate Playback not installed.
- `setSupported(false)` — simulate an older Playback without mod data exports (`ChannelStatus::Unsupported`).
- `setRejectRegistrations(true)` — force registration rejection (`ChannelStatus::Rejected`).
- `deliver(...)` and `deliverRaw(...)` — deliver arbitrary records, wrong versions, truncated payloads, or `catchUp = true`. Delivering a catch-up record also sets `isCatchingUp()` for the duration of `onRecord`.
- `state().isCatchingUp = true` — simulate seek catch-up when testing custom packet handlers or render callbacks outside `onRecord`.
- `setReportedStateSize(80)` — simulate an older Playback build whose `PlaybackCompatState` predates `isCatchingUp` (pass `std::nullopt` to restore the full 88-byte struct).
- `writes()`, `clearWrites()`, `isChannelRegistered(name)`, `registeredChannelCount()` — inspect recorded traffic and registrations.

## Troubleshooting

- **`status()` is `ChannelStatus::Unsupported`:** The installed `playback.dll` is too old and does not export mod data channel functions. Update Playback.
- **`status()` is `ChannelStatus::Rejected`:** The channel name is empty, exceeds `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` (64 bytes), or is already registered by another `Channel` instance.
- **No records delivered during replay:**
  - Verify `ensureRegistered()` ran before the replay passed those ticks. Skipped records are only seen again after a rewind.
  - Check `decodeErrors()`. Non-zero values mean a version mismatch (for a 2-argument decoder) or rejected version (from a 3-argument versioned decoder), a `Codec::read()` failure, trailing unread bytes (`!reader.done()`), or an exception inside a callback.
  - Confirm you are querying the replay actor ID (writes with the live local player's runtime ID are delivered as `state()->recordedPlayerRuntimeId`; non-player actors keep their original runtime ID unless re-spawned by the server).
- **`write()` returns `false`:** Check that the channel is registered, `state()->isRecording` is `true`, `state()->isRecordingPaused` is `false`, `Writer::ok()` stayed `true`, the serialized record does not exceed `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` (16384 bytes), and fewer than 4096 records are pending for the current tick.
