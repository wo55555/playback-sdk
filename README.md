# playback-sdk

Header-only C++20 SDK and stable C ABI for recording and replaying custom client-mod state through Playback, a LeviLamina client mod for Minecraft Bedrock (Windows x64). Mods write opaque per-tick, per-actor records during recording and read them back during replay so custom visuals, animations, and effects match the original session. Mods can also query replay state directly, such as `playback::sdk::isCatchingUp()` to suppress one-shot effects in custom packet handlers during seeks.

## Architecture

Playback exposes a small C ABI from `playback.dll`, and this repository provides the C header (`include/playback/sdk/abi.h`) plus a header-only C++20 wrapper (`include/playback/sdk/playback.hpp`).

- **Optional dependency.** Your mod runs normally when Playback is not installed. Every SDK call becomes a no-op until `playback.dll` is loaded.
- **Nothing to link.** The C++ header resolves exports at runtime via `GetModuleHandleW` and `GetProcAddress`.
- **Append-only ABI.** All ABI structs begin with `structSize` and report `apiVersion`, so new fields can be appended without breaking compiled mods.
- **No C++ across the DLL boundary.** Only plain C structs, scalars, and raw byte buffers cross between your mod and `playback.dll`. No `std` types or C++ exceptions cross the boundary.

## Installation

### xmake

Add this repository as an xmake package repository (recipe in `packages/p/playback-sdk/xmake.lua`) and require `playback-sdk`:

```lua
add_repositories("playback-sdk https://github.com/wo55555/playback-sdk")
add_requires("playback-sdk")

target("my-mod")
    set_languages("c++20")
    add_packages("playback-sdk")
```

In your LeviLamina `manifest.json`, list Playback under `"optionalDependencies": [{ "name": "playback" }]` so Playback loads before your mod when installed.

### Copy headers

Copy the `include/` directory from `https://github.com/wo55555/playback-sdk` into your project and add it to your include path.

- `include/playback/sdk/abi.h` — C99/C++ C ABI declarations.
- `include/playback/sdk/playback.hpp` — C++20 SDK (`playback::sdk`).
- `include/playback/sdk/testing.hpp` — `playback::sdk::testing::FakePlayback` for unit tests without the game.

## Quick Start

Define a state struct, specialize `playback::sdk::Codec<T>`, create a `playback::sdk::Channel<T>`, write state on change during client ticks, and read it with `latest()` during replay:

```cpp
#include "playback/sdk/playback.hpp"
#include <cmath>

struct FlashlightState {
    bool enabled = false;
    float brightness = 1.0f;
    bool operator==(FlashlightState const&) const = default;
};

template <>
struct playback::sdk::Codec<FlashlightState> {
    static void write(Writer& w, FlashlightState const& s) {
        w.putBool(s.enabled);
        w.putF32(s.brightness);
    }

    static bool read(Reader& r, FlashlightState& out) {
        out.enabled = r.getBool();
        out.brightness = r.getF32();
        return r.ok();
    }
};

playback::sdk::Channel<FlashlightState> gChannel("mymod:flashlight", 1);
FlashlightState gLastWritten{};
bool gHasWritten = false;

void onClientTick(int64_t playerActorId, FlashlightState const& liveState) {
    // Register even when not recording so replay-only sessions receive records.
    gChannel.ensureRegistered();

    auto const st = playback::sdk::state();
    if (!st || !st->isRecording || st->isRecordingPaused) {
        gHasWritten = false;
        return;
    }

    if (!gHasWritten || liveState != gLastWritten) {
        if (gChannel.write(playerActorId, liveState)) {
            gLastWritten = liveState;
            gHasWritten = true;
        }
    }
}

FlashlightState effectiveState(int64_t actorId, FlashlightState const& liveState, float frameAlpha = 0.0f) {
    if (auto const st = playback::sdk::state(); st && st->isReplayActive) {
        auto const tick = static_cast<int64_t>(std::floor(playback::sdk::replayTick(*st, frameAlpha)));
        if (auto const rec = gChannel.latest(actorId, tick)) {
            return rec->value;
        }
    }
    return liveState;
}
```

## Documentation and Examples

- [Integration Guide](docs/integration.md) — lifecycle, actor IDs, versioning, replay queries, seek catch-up, timing, testing, and troubleshooting.
- [C ABI Reference](docs/abi.md) — exported functions, struct layouts, memory lifetimes, and compatibility rules for direct C or FFI consumers.
- Flashlight example — [examples/flashlight/Flashlight.hpp](examples/flashlight/Flashlight.hpp) and [examples/flashlight/main.cpp](examples/flashlight/main.cpp).

## License

This SDK is licensed under the MIT License; see [LICENSE](LICENSE). Playback itself is licensed under AGPL-3.0. Mods that use only this SDK do not link against Playback.
