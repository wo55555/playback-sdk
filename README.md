English | [简体中文](README.zh-CN.md)

# playback-sdk

Header-only C++20 SDK and stable C ABI for recording and replaying custom client-mod state through Playback, a LeviLamina client mod for Minecraft Bedrock (Windows x64). Copy one header (`playback.hpp`) into your mod with nothing to link; players do not install the SDK.

## Do you need it?

Check which tier fits your feature before writing any integration code.

### 1. No change needed

Playback records every packet the client receives, including LeviLamina custom packets, and replays them to your mod's own handlers. Vanilla-synced entity data is replayed too. You need zero SDK code for:

- **Packet-synced visual state:** state carried in a custom packet and only displayed (for example, `TeamColorPacket` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp), or TACZ other players' third-person aim pose, which replays as-is because its sync packet is recorded).
- **Visuals derived from vanilla entity data:** effects driven by held items, sneak flags, or equipment (`renderTorchGlow` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp)).
- **Server-only logic:** replays never run server code; the packets and entity updates the server sent are what get recorded (`onServerPlayerJoin` in [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp)).

### 2. One line

If a custom packet handler triggers a one-shot effect (playing a sound, spawning particles, opening a screen, or showing a chat/toast message), wrap that effect in `isCatchingUp()`:

```cpp
if (!playback::sdk::isCatchingUp()) {
    playSound(packet.soundId, packet.actor);
}
```

Still apply the state change unconditionally. Without this check, seeking a replay fast-forwards every packet up to the new position and fires all those one-shot effects at once.

### 3. Channels

Use a `playback::sdk::Channel<T>` for state that exists only on the local client and is never sent over the network, such as the local player's input-driven first-person animation or a client-only flashlight toggle.

## Quick Start

```cpp
#include "playback.hpp"
struct Light { bool on = false; };
template <> struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) { w.putBool(v.on); }
    static bool read(Reader& r, Light& v) { v.on = r.getBool(); return r.ok(); }
};
playback::sdk::Channel<Light> gLight{"mymod:light", 1};
void onClientTick(int64_t localPlayer, bool liveOn) {
    if (auto const pb = playback::sdk::state(); pb && pb->isRecording) gLight.write(localPlayer, {liveOn});
}
bool renderOn(int64_t actor, bool liveOn, float frameAlpha) {
    if (auto const pb = playback::sdk::state(); pb && pb->isReplayActive)
        if (auto const s = gLight.sample(actor, playback::sdk::replayTick(*pb, frameAlpha))) return s->current.value.on;
    return liveOn;
}
```

## Installation

### Single header (recommended)

Copy `include/playback/sdk/playback.hpp` from `https://github.com/wo55555/playback-sdk` into your mod's source tree. It embeds the C ABI verbatim, so no other file is needed for C++ mods.

- `include/playback/sdk/playback.hpp` — self-contained C++20 SDK (`playback::sdk`).
- `include/playback/sdk/abi.h` — standalone C99/C++ C ABI header for C or FFI consumers.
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

Players never download this SDK; it compiles directly into your mod DLL. Playback stays an optional runtime dependency resolved via `GetModuleHandleW` and `GetProcAddress`, with no C++ types or exceptions crossing the DLL boundary.

Declare Playback as optional in your mod's LeviLamina `manifest.json` so Playback loads first when installed, while your mod still loads when Playback is absent:

```json
"optionalDependencies": [{ "name": "playback" }]
```

When `playback.dll` is not loaded, every SDK call is a safe no-op:

| Call | Return value without Playback |
| --- | --- |
| `available()` / `isCatchingUp()` | `false` |
| `state()` | `std::nullopt` |
| `Channel::write()` / `Channel::hasRecords()` / `Channel::isRegistered()` | `false` |
| `Channel::latest()` / `Channel::sample()` | `std::nullopt` |
| `Channel::range()` | empty `std::vector` |
| `Channel::status()` | `ChannelStatus::NotLoaded` |

## Documentation and Examples

- [Step-by-Step Tutorial](docs/tutorial.md) — start from a plain flashlight mod and add catch-up suppression, recording, replay, interpolation, and v1-to-v2 migration step by step.
- [Integration Guide](docs/integration.md) — lifecycle, automatic registration, callbacks, actor IDs, versioning, timing, testing, known limitations, and troubleshooting.
- [C ABI Reference](docs/abi.md) — exported functions, struct layouts, memory lifetimes, and append-only compatibility rules for direct C or FFI consumers.
- Examples: [examples/tutorial/](examples/tutorial/), [examples/flashlight/Flashlight.hpp](examples/flashlight/Flashlight.hpp), and [examples/flashlight/main.cpp](examples/flashlight/main.cpp).

## License

This SDK is licensed under the MIT License; see [LICENSE](LICENSE). Playback itself is licensed under AGPL-3.0. Mods that use only this SDK do not link against Playback.
