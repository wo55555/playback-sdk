English | [简体中文](README.zh-CN.md)

# playback-sdk

Header-only C++20 SDK and stable V1 C ABI for recording and replaying custom client-mod state and events through Playback, a LeviLamina client mod for Minecraft Bedrock (Windows x64 & Android / Linux). Vendor one generated header (`dist/playback_sdk.hpp`) into your mod with nothing to link; players do not install the SDK.

## Do you need it?

Check which tier fits your feature before writing any integration code.

### 1. No change needed

Playback records every packet the client receives, including LeviLamina custom packets, and replays them to your mod's own handlers. Vanilla-synced entity data is replayed too. You need zero SDK code for:

- **Packet-synced visual state:** state carried in a custom packet and only displayed (for example, `TeamColorPacket` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp)).
- **Visuals derived from vanilla entity data:** effects driven by held items, sneak flags, or equipment (`renderTorchGlow` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp)).
- **Server-only logic:** replays never run server code; the packets and entity updates the server sent are what get recorded (`onServerPlayerJoin` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp)).

### 2. One line

If a custom packet handler triggers a one-shot effect (playing a sound, spawning particles, opening a screen, or showing a chat/toast message), wrap that effect in `isCatchingUp()`:

```cpp
if (!playback::sdk::isCatchingUp()) {
    playSound(packet.soundId, packet.actor);
}
```

Still apply the state change unconditionally. Without this check, seeking a replay fast-forwards packets up to the target position and fires all those one-shot effects at once.

### 3. Semantic Channels (`StateChannel<T>` & `EventChannel<T>`)

Use channels for data that exists only on the local client and is never sent over the network:

- **`playback::sdk::StateChannel<T>`** (`PLAYBACK_CHANNEL_STATE`): persistent per-actor or global state (flashlight state, first-person animation state, HUD mode). Playback automatically snapshots the latest payload per `(channel, actor)` at every replay chunk boundary and replays active state on late join. Supports `writeIfChanged()` deduplication, `latest()` / `latestAt()` / `range()` queries, and sub-tick `sample()` (plus `*Global` variants).
- **`playback::sdk::EventChannel<T>`** (`PLAYBACK_CHANNEL_EVENT`): one-shot edge-triggered effects (sounds, particles, flashes, impulses). Never snapshotted at chunk boundaries, silently drops catch-up events during seeks by default (`deliverCatchUp = false`), and keeps zero history overhead unless opted in (`retainHistory = true`, queried via `history()` / `globalHistory()`).

## Quick Start

```cpp
#include "playback_sdk.hpp"

struct Light {
    bool on = false;
    bool operator==(Light const&) const = default;
};

template <>
struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) { w.boolean(v.on); }
    static bool read(Reader& r, Light& v) { v.on = r.boolean(); return r.ok(); }
};

playback::sdk::StateChannel<Light> gLight{"mymod:light", 1};

// Call every client tick (not only while recording) so writeIfChanged()
// automatically clears its deduplication cache when recording stops.
// Pass the live local player's runtime ID; Playback remaps it to
// State::recordedPlayerRuntimeId during replay.
void onClientTick(int64_t localPlayer, bool liveOn) {
    gLight.writeIfChanged(localPlayer, {liveOn});
}

bool renderOn(int64_t actor, bool liveOn, float frameAlpha) {
    if (auto const pb = playback::sdk::state(); pb && pb->isReplaying()) {
        if (auto const s = gLight.sample(actor, pb->interpolatedTick(frameAlpha))) {
            return s->current.value.on;
        }
    }
    return liveOn;
}
```

## Installation

### Single header (recommended)

Copy `dist/playback_sdk.hpp` from `https://github.com/wo55555/playback-sdk` into your mod's source tree. It is generated from `include/playback/sdk/abi.h` and `include/playback/sdk/playback.hpp` via `scripts/generate_single_header.py`, so no other file is needed for C++ mods.

- `dist/playback_sdk.hpp` — generated standalone single-header C++20 SDK (`playback::sdk` + inlined V1 C ABI).
- `include/playback/sdk/abi.h` — canonical C99/C++ V1 C ABI header (`PlaybackApiV1`, `playback_acquire_api`) for C or FFI consumers.
- `include/playback/sdk/playback.hpp` — modular C++20 SDK header (includes `abi.h`).
- `include/playback/sdk/testing.hpp` — `playback::sdk::testing::FakePlayback` for unit tests without the game.

### xmake

Add this repository as an xmake package repository (recipe in `packages/p/playback-sdk/xmake.lua`) and require `playback-sdk`:

```lua
add_repositories("playback-sdk https://github.com/wo55555/playback-sdk")
add_requires("playback-sdk")

target("my-mod")
    set_languages("c++20")
    add_packages("playback-sdk")
```

## Works Without Playback

Players never download this SDK; it compiles directly into your mod binary. Playback stays an optional runtime dependency resolved via a single exported entry point (`playback_acquire_api(PLAYBACK_API_VERSION)`):

- **Windows:** `GetModuleHandleW(L"playback.dll")` + `GetProcAddress`
- **Android / Linux:** `dlopen("libplayback.so", RTLD_NOLOAD | RTLD_LAZY)` + `dlsym`

No C++ types or exceptions cross the library boundary.

Declare Playback as optional in your mod's LeviLamina `manifest.json` so Playback loads first when installed, while your mod still loads when Playback is absent:

```json
"optionalDependencies": [{ "name": "playback" }]
```

When Playback is not loaded, every SDK call is a safe no-op:

| Call | Return value without Playback |
| --- | --- |
| `available()` / `isRecording()` / `isReplaying()` / `isCatchingUp()` | `false` |
| `state()` | `std::nullopt` |
| `registerPendingChannels()` | no-op (client thread) |
| `StateChannel::write()` / `writeIfChanged()` / `hasAnyRecords()` / `hasRecords(actor)` / `isRegistered()` | `false` |
| `StateChannel::latest(actor)` / `latestGlobal()` / `latestAt(actor, tick)` / `latestGlobalAt(tick)` / `sample(actor, t)` / `sampleGlobal(t)` | `std::nullopt` |
| `StateChannel::range(actor, from, to)` | empty `std::vector` |
| `StateChannel::clearRecords()` | clears local store (no-op when empty) |
| `EventChannel::write()` / `hasAnyHistory()` / `hasHistory(actor)` / `isRegistered()` | `false` |
| `EventChannel::history(actor)` / `globalHistory()` | empty `std::vector` |
| `StateChannel::status()` / `EventChannel::status()` | `ChannelStatus::NotLoaded` |

## Documentation and Examples

- [Step-by-Step Tutorial](docs/tutorial.md) — start from a plain flashlight mod and add catch-up suppression, recording, replay, interpolation, and v1-to-v2 migration step by step.
- [Integration Guide](docs/integration.md) — `StateChannel` vs `EventChannel`, chunk baselines, late-join catch-up, SBO `Writer`/`Reader`, actor IDs, versioning, timing, testing, and troubleshooting.
- [C ABI Reference](docs/abi.md) — `playback_acquire_api`, `PlaybackApiV1`, `PlaybackState`, `PlaybackRecord`, `PlaybackChannelDesc`, memory lifetimes, and compatibility rules for C/FFI consumers.
- Examples: [examples/tutorial/](examples/tutorial/), [examples/flashlight/Flashlight.hpp](examples/flashlight/Flashlight.hpp), and [examples/flashlight/main.cpp](examples/flashlight/main.cpp).

## License

This SDK is licensed under the MIT License; see [LICENSE](LICENSE). Playback itself is licensed under AGPL-3.0. Mods that use only this SDK do not link against Playback.
