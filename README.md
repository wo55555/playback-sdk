English | [简体中文](README.zh-CN.md)

# playback-sdk

Header-only C++20 SDK and stable V1 C ABI for recording and replaying custom client-mod state and events through Playback, a LeviLamina client mod for Minecraft Bedrock (Windows x64 & Android / Linux). Vendor one generated header (`dist/playback_sdk.hpp`) into your mod with nothing to link; players do not install the SDK.

> [!NOTE]
> `v1.0.0-alpha.1` is a SemVer pre-release: the V1 C ABI ([`abi.h`](include/playback/sdk/abi.h)) is frozen and synced with Playback, while the L2 C++20 API may refine ergonomics during alpha/beta before `1.0.0`. See [CHANGELOG.md](CHANGELOG.md) and [GitHub Releases](https://github.com/wo55555/playback-sdk/releases).

## Do you need it?

Check which tier fits your feature before writing any integration code.

### 1. No change needed

Playback records every packet the client receives, including LeviLamina custom packets, and replays them to your mod's own handlers. Vanilla-synced entity data is replayed too. You need zero SDK code for:

- **Packet-synced visual state:** state carried in a custom packet and only displayed (for example, `TeamColorPacket` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp)).
- **Visuals derived from vanilla entity data:** effects driven by held items, sneak flags, or equipment (`renderTorchGlow` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp)).
- **Server-only logic:** replays never run server code; the packets and entity updates the server sent are what get recorded (`onServerPlayerJoin` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp)).

### 2. One line

If a custom packet handler triggers a one-shot effect (playing a sound, spawning particles, opening a screen, or showing a chat/toast message), wrap that effect in `shouldPlayEffects()` (or `!isCatchingUp()`):

```cpp
if (playback::sdk::shouldPlayEffects()) {
    playSound(packet.soundId, packet.actor);
}
```

Still apply the state change unconditionally. Without this check, seeking a replay fast-forwards packets up to the target position and fires all those one-shot effects at once.

For HUD, input, camera, and viewed-actor gates, `runtime.hpp` provides lock-free one-line policy helpers (all safe without Playback):

- `shouldPlayEffects()` — gates one-shot sounds, particles, screens, and toasts (`!isCatchingUp()`).
- `shouldRenderModHud()` — gates third-party HUD overlays (respects replay camera rules and the editor "Hide HUD" toggle).
- `allowsPlayerInput()` — gates live player gameplay input (`!isReplaying() && !isExporting()`).
- `allowsCameraControl()` — gates mod camera overrides (`!isReplaying() && !isExporting() && !isCameraPreviewing()`).
- `viewActorId(liveLocalActorId)` — returns the actor ID the camera is currently following (`liveLocalActorId` outside replay, `followedActorRuntimeId` in 1st/3rd-person replay, or `0` in freecam).

### 3. Declarative Sync & Semantic Channels

Use channels for data that exists only on the local client and is never sent over the network. You can use either the **L2 declarative API** (recommended) or the **L1 semantic channels** directly underneath:

- **L2 Declarative API (`schema.hpp`, `runtime.hpp`, `sync.hpp`):** built directly on top of `StateChannel<T>` and `EventChannel<T>`.
  - `Schema<T>` + `field(&T::member)` — auto-generates `Codec<T>` with schema versioning (`.since(v, fallback)`), varints (`.varint()`), and per-field sub-tick `Lerp<T>` / `blend()` (`.lerp()`, `.lerpAngleDeg()`, `.lerpAngleRad()`).
  - `LocalVar<T>`, `ActorVar<T>`, `GlobalVar<T>` — high-level synced state with `sync()`, `sample()`, `resolve()`, automatic sub-tick `blend()`, and `onReplayChange` edge callbacks.
  - `Effect<T>` / `Effect<void>` — high-level one-shot effects with `trigger()`, `recordOnly()`, and automatic catch-up suppression.
  - `TimelineClock`, `observeSession()` / `tick()` — unified live/replay delta time and lifecycle transition callbacks.
  - `RenderMirror<T>` — thread-safe snapshot bridge (lock-free seqlock for trivially copyable, default-constructible `T`) from the client thread to render or background threads.
- **L1 Semantic Channels (`playback.hpp`):**
  - **`playback::sdk::StateChannel<T>`** (`PLAYBACK_CHANNEL_STATE`): persistent per-actor or global state (flashlight state, first-person animation state, HUD mode). Playback automatically snapshots the latest payload per `(channel, actor)` at every replay chunk boundary and replays active state on late join. Supports `writeIfChanged()` deduplication, `latest()` / `latestAt()` / `range()` queries, and sub-tick `sample()` (plus `*Global` variants).
  - **`playback::sdk::EventChannel<T>`** (`PLAYBACK_CHANNEL_EVENT`): one-shot edge-triggered effects (sounds, particles, flashes, impulses). Never snapshotted at chunk boundaries, silently drops catch-up events during seeks by default (`deliverCatchUp = false`), and keeps zero history overhead unless opted in (`retainHistory = true`, queried via `history()` / `globalHistory()`).

## Quick Start

```cpp
#include "playback_sdk.hpp"

struct Light {
    bool on = false;
    float brightness = 1.0f;
    bool operator==(Light const&) const = default;
};

template <>
struct playback::sdk::Schema<Light> {
    static constexpr auto fields = std::tuple{
        field(&Light::on),
        field(&Light::brightness).lerp(),
    };
};

playback::sdk::LocalVar<Light> gLight{"mymod:light"};

// Call every client tick (not only while recording) so channels register
// on time and write deduplication resets automatically when recording stops.
void onClientTick(int64_t localPlayer, Light const& live) {
    playback::sdk::tick();
    gLight.sync(localPlayer, live);
}

Light renderLight(int64_t actor, Light const& live, float frameAlpha) {
    return gLight.resolve(actor, live, frameAlpha);
}
```

## Installation

### Single header (recommended)

Copy `dist/playback_sdk.hpp` from `https://github.com/wo55555/playback-sdk` into your mod's source tree. It is generated from `include/playback/sdk/abi.h`, `playback.hpp`, `schema.hpp`, `runtime.hpp`, `sync.hpp`, and `sdk.hpp` via `scripts/generate_single_header.py`, so no other file is needed for C++ mods.

- `dist/playback_sdk.hpp` — generated standalone single-header C++20 SDK (`playback::sdk` L1 + L2 + inlined V1 C ABI).
- `include/playback/sdk/sdk.hpp` — modular C++20 umbrella header (includes `playback.hpp`, `schema.hpp`, `runtime.hpp`, and `sync.hpp`).
- `include/playback/sdk/playback.hpp` — L1 core C++20 SDK (`State`, `Writer`, `Reader`, `Codec`, `StateChannel`, `EventChannel`; includes `abi.h`).
- `include/playback/sdk/schema.hpp` — L2 `Schema<T>`, built-in `Codec<T>` specializations, `Lerp<T>`, and `blend()`.
- `include/playback/sdk/runtime.hpp` — L2 `RunMode`, policy helpers, `TimelineClock`, `SessionTracker`, `observeSession()`, and `tick()`.
- `include/playback/sdk/sync.hpp` — L2 `LocalVar<T>`, `ActorVar<T>`, `GlobalVar<T>`, `Effect<T>`, and `RenderMirror<T>`.
- `include/playback/sdk/abi.h` — canonical C99/C++ V1 C ABI header (`PlaybackApiV1`, `playback_acquire_api`) for C or FFI consumers.
- `include/playback/sdk/testing.hpp` — `playback::sdk::testing::FakePlayback` for unit tests without the game.

### xmake

Add this repository as an xmake package repository (recipe in `packages/p/playback-sdk/xmake.lua`) and require `playback-sdk`:

```lua
add_repositories("playback-sdk https://github.com/wo55555/playback-sdk")
add_requires("playback-sdk 1.0.0-alpha.1") -- v1.0.0-alpha.1 pre-release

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
| `runMode()` | `RunMode::Live` |
| `shouldRenderModHud()` / `shouldPlayEffects()` / `allowsPlayerInput()` / `allowsCameraControl()` | `true` |
| `viewActorId(liveLocalActorId)` | `liveLocalActorId` |
| `TimelineClock::advance(alpha, realDt)` | `dtSeconds = realDt`, `speed = 1.0f`, `inReplay = false` |
| `registerPendingChannels()` / `tick()` | no-op (client thread; `tick()` updates `observeSession()` in `RunMode::Live`) |
| `LocalVar::sample()` / `ActorVar::sample()` / `GlobalVar::sample()` | `std::nullopt` |
| `LocalVar::resolve()` / `ActorVar::resolve()` / `GlobalVar::resolve()` | `liveValue` |
| `Effect::trigger()` | runs local handler (`shouldPlayEffects()` is `true`), `channel().write()` returns `false` |
| `StateChannel::write()` / `writeIfChanged()` / `hasAnyRecords()` / `hasRecords(actor)` / `isRegistered()` | `false` |
| `StateChannel::latest(actor)` / `latestGlobal()` / `latestAt(actor, tick)` / `latestGlobalAt(tick)` / `sample(actor, t)` / `sampleGlobal(t)` | `std::nullopt` |
| `StateChannel::range(actor, from, to)` | empty `std::vector` |
| `StateChannel::clearRecords()` | clears local store (no-op when empty) |
| `EventChannel::write()` / `hasAnyHistory()` / `hasHistory(actor)` / `isRegistered()` | `false` |
| `EventChannel::history(actor)` / `globalHistory()` | empty `std::vector` |
| `StateChannel::status()` / `EventChannel::status()` | `ChannelStatus::NotLoaded` |

## Learning Path

- [Learning Hub & Topic Guides](docs/guides/README.md) — topic-by-topic L2 walkthroughs (Guides 01–04 covering runtime policy, timeline/session lifecycle, declarative sync/effects, and render-thread mirroring).
- [Step-by-Step Tutorial](docs/tutorial.md) — start from a plain flashlight mod and add catch-up suppression, recording, replay, interpolation, and v1-to-v2 migration step by step.
- [Integration Guide](docs/integration.md) — L1 & L2 reference: `StateChannel` vs `EventChannel`, chunk baselines, late-join catch-up, SBO `Writer`/`Reader`, actor IDs, versioning, timing, L2 API tables, testing, and troubleshooting.
- [C ABI Reference](docs/abi.md) — `playback_acquire_api`, `PlaybackApiV1`, `PlaybackState`, `PlaybackRecord`, `PlaybackChannelDesc`, memory lifetimes, and compatibility rules for C/FFI consumers.
- Examples: [examples/high_level/main.cpp](examples/high_level/main.cpp) (L2 showcase), [examples/tutorial/](examples/tutorial/), and [examples/flashlight/](examples/flashlight/) ([Flashlight.hpp](examples/flashlight/Flashlight.hpp), [main.cpp](examples/flashlight/main.cpp)).
- [Contributing](CONTRIBUTING.md) — layered architecture, design invariants, local MSVC/`clang-cl` builds, and single-header regeneration.
- [Changelog](CHANGELOG.md) — release notes and version history.

## License

This SDK is licensed under the MIT License; see [LICENSE](LICENSE). Playback itself is licensed under AGPL-3.0. Mods that use only this SDK do not link against Playback.
