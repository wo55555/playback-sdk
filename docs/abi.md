English | [简体中文](abi.zh-CN.md)

# C ABI Reference

This document specifies the C ABI declared in `include/playback/sdk/abi.h` for consumers calling `playback.dll` directly from C, Rust, or other languages without the C++ wrapper. `include/playback/sdk/playback.hpp` embeds `abi.h` verbatim (enforced by tests) so C++ mods can vendor one file; `abi.h` stays separate for C and FFI callers, and the C ABI itself is unchanged.

## Loading `playback.dll`

Do not link against `playback.dll` at build time. Playback is an optional runtime dependency on Windows x64.

At runtime:

1. Call `GetModuleHandleW(L"playback.dll")`. If it returns `NULL`, Playback is not loaded.
2. Resolve the exported functions with `GetProcAddress`.
3. Check every function pointer you need for `NULL`. Older Playback builds may export `playback_get_compat_api_version` and `playback_get_compat_state` without the mod data channel exports.

## Constants

| Macro | Value | Description |
| --- | --- | --- |
| `PLAYBACK_COMPAT_API_VERSION` | `1u` | Compat ABI version defined by `abi.h`. |
| `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` | `64u` | Maximum channel name length in bytes (excluding NUL terminator). |
| `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` | `16384u` | Maximum payload size in bytes for a single record. |
| `PLAYBACK_MOD_DATA_FLAG_CATCH_UP` | `0x1u` | Bit in `PlaybackModDataRecord.flags` set when replaying records to rebuild state for a seek. |

## Exported Functions

All functions use the C calling convention (`extern "C"`).

### `playback_get_compat_api_version`

```c
uint32_t playback_get_compat_api_version(void);
```

Returns the compat API version supported by the loaded `playback.dll` (`PLAYBACK_COMPAT_API_VERSION`, currently `1u`).

### `playback_get_compat_state`

```c
bool playback_get_compat_state(PlaybackCompatState* outState);
```

Fills `outState` with a snapshot of Playback's current recording and replay state.

- Zero-initialize `*outState` and set `outState->structSize = sizeof(PlaybackCompatState)` before calling.
- If `outState->structSize` is `0`, Playback treats it as the full `sizeof(PlaybackCompatState)`.
- On success, Playback writes at most the requested size and overwrites `outState->structSize` with the number of bytes it wrote.
- Returns `false` if `outState` is `NULL`, `outState->structSize` is non-zero and too small, or state cannot be read.

#### `PlaybackCompatState` Fields

| Field | Type | Description |
| --- | --- | --- |
| `structSize` | `uint32_t` | Caller struct size in bytes (`0` treated as full size); overwritten with bytes written on return. |
| `apiVersion` | `uint32_t` | Compat API version of the loaded Playback. |
| `isRecording` | `uint8_t` | Non-zero when recording is active. |
| `isRecordingPaused` | `uint8_t` | Non-zero when recording is paused. |
| `isReplayActive` | `uint8_t` | Non-zero when a replay session is active. |
| `isReplayPaused` | `uint8_t` | Non-zero when replay playback is paused. |
| `isExporting` | `uint8_t` | Non-zero during video export. |
| `isPreviewing` | `uint8_t` | Non-zero during timeline preview. |
| `isFirstPersonFollow` | `uint8_t` | Non-zero when an actor's first-person view is rendered: follow mode or a first-person camera keyframe, in preview and export. |
| `isThirdPersonFollow` | `uint8_t` | Non-zero when following an actor in third-person view. |
| `isFreecam` | `uint8_t` | Non-zero when in free camera mode. |
| `shouldShowModHud` | `uint8_t` | Non-zero when mod HUD overlays should be shown. |
| `isHideHudActive` | `uint8_t` | Non-zero when HUD hiding is active. |
| `hasReplayPartial` | `uint8_t` | Non-zero when `replayPartial` holds a valid sub-tick value (both preview and export on current Playback builds; older builds may set `0` during export, falling back to the game's native render alpha). |
| `reserved0` | `uint8_t[4]` | Padding bytes. Zero-initialize before calling. |
| `currentTick` | `int32_t` | Editor playhead tick (`0` outside replay). Jumps to a pending seek target and continues advancing during preview freeze tracks. |
| `totalTicks` | `int32_t` | Total ticks in the active replay. |
| `replaySpeed` | `float` | Active replay playback speed multiplier. |
| `replayPartial` | `float` | Sub-tick fraction in `[0.0, 1.0]` when `hasReplayPartial` is non-zero; ramps per tick scaled by `replaySpeed` and holds while paused. Published atomically with `replayClockTick` and `seekGeneration`. |
| `replayTimeSeconds` | `double` | Editor playhead time in seconds; not smooth during export. |
| `followedActorRuntimeId` | `int64_t` | Runtime ID of the actor whose view is rendered (follow mode or a camera keyframe subject, in preview and export); 0 for a free camera. |
| `recordedPlayerRuntimeId` | `int64_t` | Runtime ID of the recorded player in the replay level. |
| `seekGeneration` | `uint64_t` | Increments on replay start, replay stop, snapshot-reloading seeks (all backward seeks and some long forward seeks), and when bulk catch-up finishes. Does not increment on short forward seeks. Published atomically with `replayClockTick` and `replayPartial`. |
| `replayClockTick` | `int64_t` | Replay world tick, published atomically with `replayPartial` and `seekGeneration`. Rendered poses are at `(replayClockTick - 1) + partial`. |
| `isCatchingUp` | `uint8_t` | Non-zero while Playback fast-forwards recorded packets and records to reach a seek target, including snapshot application and the initial snapshot when a replay loads. Skip one-shot effects then. Matches the `PLAYBACK_MOD_DATA_FLAG_CATCH_UP` flag on delivered records. Added at offset 80: Playback builds with the 80-byte struct report `structSize` 80 and never write it. |
| `reserved1` | `uint8_t[7]` | Padding bytes. Zero-initialize before calling. |

### `playback_compat_register_channel`

```c
uint32_t playback_compat_register_channel(
    char const* name,
    uint32_t version,
    PlaybackModDataCallbacks const* callbacks
);
```

Registers a named mod data channel and returns a non-zero handle.

- `name`: NUL-terminated UTF-8 channel name. Must be non-empty and at most `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` (64) bytes.
- `version`: Caller-defined format version stored alongside every record written on this channel.
- `callbacks`: Must be non-`NULL`. Zero-initialize `PlaybackModDataCallbacks`, set `structSize = sizeof(PlaybackModDataCallbacks)` (must cover at least through `onRecord`), and set `reserved0 = 0`. Either `onRecord` or `onReset` may be `NULL`, in which case record deliveries or resets are skipped.
- Returns `0` when `name` is `NULL`, empty, longer than 64 bytes, or already registered, or when `callbacks` is `NULL` or has an insufficient `structSize`.

#### `PlaybackModDataCallbacks` Fields

| Field | Type | Description |
| --- | --- | --- |
| `structSize` | `uint32_t` | Caller struct size (`sizeof(PlaybackModDataCallbacks)`); must cover at least through `onRecord`. |
| `reserved0` | `uint32_t` | Must be `0`. |
| `userData` | `void*` | Opaque pointer passed back to `onRecord` and `onReset`. |
| `onRecord` | `PlaybackModDataRecordFn` | Optional (`NULL` skips record delivery). Called when Playback delivers a record for this channel. |
| `onReset` | `PlaybackModDataResetFn` | Optional (`NULL` skips reset notification). Called when previously delivered records no longer apply. |

### `playback_compat_unregister_channel`

```c
void playback_compat_unregister_channel(uint32_t channel);
```

Unregisters a channel handle returned by `playback_compat_register_channel`. Passing `0` is a no-op.

- Playback snapshots callbacks per delivery batch. If a channel is unregistered (or its `userData` is freed) from inside another channel's callback, that channel can still be invoked for the remainder of the current batch. Do not unregister or destroy channels from inside `onRecord` or `onReset`.
- Playback never destroys its channel registry, so calling `playback_compat_unregister_channel` during process shutdown or static destruction is safe.

### `playback_compat_write`

```c
bool playback_compat_write(
    uint32_t channel,
    int64_t actorRuntimeId,
    void const* data,
    uint32_t size
);
```

Appends one record to the current recorded tick. A write made during client tick `N` before Playback's end-of-tick flush gets tick `N`; writes from render frames after that flush get tick `N + 1`.

- `channel`: Non-zero handle returned by `playback_compat_register_channel`.
- `actorRuntimeId`: Live runtime ID of the actor this record belongs to, or `0` for global data. Only writes using the live local player's runtime ID are rewritten to `recordedPlayerRuntimeId` on replay; non-player actors keep their original runtime IDs (including across snapshot reloads) unless the server re-spawned the entity with a new runtime ID. IDs stored inside `data` are never rewritten; store `ActorUniqueID` when referencing other entities inside a payload, and never put the local player's runtime ID in `data`.
- `data`: Pointer to `size` bytes of opaque payload. May be `NULL` only when `size == 0`.
- `size`: Payload length in bytes. Must not exceed `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` (16384).
- Returns `false` when nothing is recording, recording is paused, `channel` is unknown, `data` is `NULL` with `size > 0`, `size` exceeds 16384 bytes, or 4096 records are already pending for the current tick.

## Callback Signatures and `PlaybackModDataRecord`

```c
typedef void (*PlaybackModDataRecordFn)(void* userData, PlaybackModDataRecord const* record);
typedef void (*PlaybackModDataResetFn)(void* userData);
```

Delivery and reset rules:

- Records for tick `N` are delivered just before `replayClockTick` advances to `N + 1`.
- On a forward seek without snapshot reload, `onReset` is not called; records with `tick < target` arrive with `PLAYBACK_MOD_DATA_FLAG_CATCH_UP` set, and the record at `target` arrives without that flag.
- On a backward seek or a forward seek that reloads a snapshot, `onReset` runs first, then records with `tick < target` arrive with `PLAYBACK_MOD_DATA_FLAG_CATCH_UP`, and the record at `target` arrives without that flag.
- `onReset` also runs at replay load and replay stop.
- Records for a channel not registered at delivery time are skipped and are only delivered again after the next rewind.

#### `PlaybackModDataRecord` Fields

| Field | Type | Description |
| --- | --- | --- |
| `structSize` | `uint32_t` | Size in bytes of the struct provided by Playback. |
| `flags` | `uint32_t` | Bitmask. `PLAYBACK_MOD_DATA_FLAG_CATCH_UP` (`0x1u`) is set for ticks `< target` during seek catch-up; skip one-shot effects such as sounds. |
| `tick` | `int64_t` | Recorded tick of this record. State recorded at tick `N` applies from `N`. |
| `actorRuntimeId` | `int64_t` | Runtime ID in the replay level. Writes for the live local player carry `recordedPlayerRuntimeId`. Non-player actors keep their original runtime IDs (including after snapshot reloads) unless the server re-spawned them with a new runtime ID. Payload bytes are never rewritten. |
| `channelVersion` | `uint32_t` | Format version passed to `playback_compat_register_channel` when the record was written. |
| `size` | `uint32_t` | Payload length in bytes. |
| `data` | `uint8_t const*` | Payload bytes (`NULL` if `size == 0`). |

## `structSize` and `apiVersion` Rules

- **Caller-provided structs (`PlaybackCompatState`, `PlaybackModDataCallbacks`):** Zero-initialize the entire struct, set `structSize = sizeof(Struct)`, and leave reserved fields (`reserved0`) set to `0`. `playback_get_compat_state` accepts `structSize == 0` as the full struct size and writes back the actual byte count written into `structSize`. `playback_compat_register_channel` requires `callbacks->structSize` to cover at least through `onRecord`.
- **Playback-provided structs (`PlaybackModDataRecord`):** Verify `record != NULL` and `record->structSize >= sizeof(PlaybackModDataRecord)` (or the end offset of any field you access) before reading fields.
- **`apiVersion`:** `PLAYBACK_COMPAT_API_VERSION` is `1u`. `playback_get_compat_api_version()` and `PlaybackCompatState.apiVersion` report the loaded DLL's compat API version.

## Ownership and Lifetime

- **`playback_compat_write`:** Playback copies `data[0..size)` before returning. The caller owns the buffer and may free or overwrite it immediately after the call returns.
- **`playback_compat_register_channel`:** Playback copies `name` and the `PlaybackModDataCallbacks` struct during the call. The `userData` pointer is stored by value and must remain valid until `playback_compat_unregister_channel` returns (and across any active callback batch if unregistered from a callback, which is forbidden).
- **`onRecord` callback:** Both `record` and `record->data[0..record->size)` are borrowed and valid only for the duration of the `onRecord` call. Copy any bytes needed after `onRecord` returns.

## Threading

All exported functions must be called on the Minecraft client thread only. This includes render hooks that run on the client thread, not background render or worker threads. Playback invokes `onRecord` and `onReset` on the Minecraft client thread only.

Do not allow exceptions or panics to unwind across `onRecord` or `onReset` into `playback.dll`.

## Append-Only Compatibility Promise

Within `PLAYBACK_COMPAT_API_VERSION == 1`:

- Existing struct field layouts, types, offsets, and meanings do not change.
- New fields are only appended to the end of existing structs and gated by `structSize`.
- Existing exported function signatures do not change. New capabilities are added as new exported symbols resolved with `GetProcAddress`.
- A caller compiled against an older header passes a smaller `structSize` and receives only the prefix it knows. A caller compiled against a newer header running with an older `playback.dll` detects older capabilities via `structSize` and `NULL` results from `GetProcAddress`.
