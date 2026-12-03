English | [简体中文](01-compatibility-and-gating.zh-CN.md)

# Guide 1: Compatibility, HUD, Input & Camera Gating

| Level | Estimated time | Prerequisites |
| --- | --- | --- |
| **Beginner** | **5 minutes** | A C++20 LeviLamina client mod |

**What you'll learn**
- How to add Playback as an optional dependency with zero link-time coupling.
- Why many mods never need to register a data channel at all.
- How to gate HUDs, hotkeys, camera overrides, and packet-driven effects using lock-free policy helpers.
- How to resolve the currently viewed player in first-person and third-person replays with `viewActorId()`.

---

## Overview: zero-channel integration

Playback already records and replays every Minecraft network packet automatically. That means a huge category of client mods—HUD overlays, minimaps, keystrokes, freecam, zoom, and mods whose visuals are driven by server packets—**do not need to record any custom data**.

What they *do* need is to cooperate with Playback's runtime states:
- Don't draw mod HUDs over cinematic exports or when the user hides HUDs in the replay editor.
- Don't hijack the camera or process live gameplay hotkeys while replaying, previewing a camera path, or exporting video.
- Don't spam one-shot sounds or particles while Playback fast-forwards packets during a timeline seek.
- Read stats for the actor the replay camera is actually spectating, not the dummy local entity.

Every helper in this guide is **pure read-only, lock-free, and safe to call from any thread** (client tick, input hook, or render thread).

---

## Before you begin

### 1. Include the SDK header

Vendor `dist/playback_sdk.hpp` into your mod (or include `<playback/sdk/runtime.hpp>` / `<playback/sdk/sdk.hpp>` if consuming modular headers):

```cpp
#include "playback_sdk.hpp"
```

### 2. Declare Playback as an optional dependency

Add `playback` to `optionalDependencies` in your mod's `manifest.json`:

```json
{
  "name": "my-hud-mod",
  "entry": "my-hud-mod.dll",
  "version": "1.0.0",
  "type": "native",
  "platform": "client",
  "optionalDependencies": [{ "name": "playback" }]
}
```

> [!NOTE]
> Listing Playback under `optionalDependencies` ensures LeviLamina loads Playback before your mod when installed, while allowing your mod to load normally when Playback is absent. No `.lib` linking is required.

---

## Step 1: Understand `RunMode` and policy helpers

All helpers live in `namespace playback::sdk` (defined in `include/playback/sdk/runtime.hpp`).

**Thread safety:** `Lock-free · Any thread` (pure read-only; never triggers channel registration).

| Function | Return when Playback is absent | Purpose |
| --- | --- | --- |
| `runMode()` | `RunMode::Live` | Maps Playback state to `Live`, `Recording`, `RecordingPaused`, `Replay`, `ReplayPaused`, `Preview`, or `Exporting` |
| `shouldRenderModHud()` | `true` | `true` outside replay/export; during replay, `true` only when Playback permits third-party mod HUDs |
| `shouldPlayEffects()` | `true` | `!isCatchingUp()` — `false` while fast-forwarding to a seek target or delivering late-join catch-up |
| `allowsPlayerInput()` | `true` | `!isReplaying() && !isExporting()` — `false` during replay and export |
| `allowsCameraControl()` | `true` | `!isReplaying() && !isExporting() && !isCameraPreviewing()` — `false` whenever Playback owns the camera |
| `viewActorId(liveLocalActorId)` | `liveLocalActorId` | Outside replay: `liveLocalActorId`. First/third-person replay: `followedActorRuntimeId`. Freecam/none: `0` |

### Passing a cached `State const&`

If you check several policies in the same tick or frame, fetch `playback::sdk::state()` once and pass `*pb` to each overload to avoid repeated ABI calls:

```cpp
namespace pb = playback::sdk;

void onFrame(int64_t liveLocalId) {
    auto const s = pb::state();

    bool const showHud   = s ? pb::shouldRenderModHud(*s) : true;
    bool const allowCam  = s ? pb::allowsCameraControl(*s) : true;
    int64_t const target = s ? pb::viewActorId(*s, liveLocalId) : liveLocalId;
    pb::RunMode const mode = s ? pb::runMode(*s) : pb::RunMode::Live;

    (void)showHud;
    (void)allowCam;
    (void)target;
    (void)mode;
}
```

> [!TIP]
> When Playback is not installed, `pb::state()` returns `std::nullopt`, and every no-arg helper (`pb::shouldRenderModHud()`, `pb::allowsCameraControl()`, etc.) automatically falls back to its live-gameplay default.

---

## Step 2: Copy-paste integration recipes

### Recipe A: ImGui / HUD overlay mod

Gate rendering with `shouldRenderModHud()` and query the viewed actor with `viewActorId(liveLocalActorId)` so your HUD shows the followed player's health/armor/items during first-person replay and hides cleanly in freecam:

```cpp
#include "playback_sdk.hpp"

namespace pb = playback::sdk;

void renderStatusHud(int64_t liveLocalActorId) {
    auto const s = pb::state();
    if (s && !pb::shouldRenderModHud(*s)) {
        return; // Hidden by replay editor, freecam HUD policy, or export settings
    }

    int64_t const viewedActor = s ? pb::viewActorId(*s, liveLocalActorId) : liveLocalActorId;
    if (viewedActor == 0) {
        return; // Freecam or no followed actor in replay
    }

    drawActorStatsOverlay(viewedActor);
}
```

### Recipe B: Freecam, Zoom, or gameplay hotkey mod

Yield input and camera hooks whenever Playback is replaying, previewing a camera path, or exporting:

```cpp
#include "playback_sdk.hpp"

namespace pb = playback::sdk;

void onKeyPress(int keyCode) {
    if (!pb::allowsPlayerInput()) {
        return; // Ignore live gameplay hotkeys during replay / export
    }
    handleModHotkey(keyCode);
}

void onApplyCameraFov(float& fov) {
    if (!pb::allowsCameraControl()) {
        return; // Do not fight Playback's replay camera, preview, or export camera
    }
    if (gZoomActive) {
        fov = 30.0f;
    }
}
```

### Recipe C: Custom packet handler with one-shot sounds or particles

Always update persistent actor state from packets (even during catch-up so seeking lands on the right visual state), but wrap one-shot sounds, particles, and screen flashes in `shouldPlayEffects()`:

```cpp
#include "playback_sdk.hpp"

namespace pb = playback::sdk;

void onSpellCastPacket(int64_t actorId, SpellId spell) {
    // 1. Always update persistent state so seeks reconstruct the right world state.
    gActiveSpells[actorId] = spell;

    // 2. Skip one-shot audio/particles during seek catch-up.
    if (pb::shouldPlayEffects()) {
        playSpellSound(actorId, spell);
        spawnSpellBurstParticles(actorId, spell);
    }
}
```

---

## Common pitfalls

> [!WARNING]
> **Don't use `s.isHudHidden()` to gate mod HUDs.**
> `State::isHudHidden()` only reflects the replay editor's "Hide HUD" toggle. It ignores camera mode and export HUD rules. Always use `shouldRenderModHud()` (which wraps `State::shouldShowModHud()`).

> [!WARNING]
> **Don't hardcode `liveLocalPlayer` in HUD queries.**
> During a replay, the local client entity is an invisible spectator stub. If your HUD reads stats from `liveLocalActorId` instead of `viewActorId(liveLocalActorId)`, it will display empty or stale values in first-person replay and still attempt to draw for a bogus entity in freecam.

> [!IMPORTANT]
> **Policy helpers do not register channels.**
> Because `state()`, `runMode()`, and all policy helpers are pure read-only, calling them never triggers lazy channel registration. If your mod also declares channels in Guides 3–4, call `playback::sdk::tick()` (or `registerPendingChannels()`) on the client tick.

---

## Verify with `FakePlayback`

You can unit-test your gating logic offline without launching Minecraft using `include/playback/sdk/testing.hpp`:

```cpp
#include <cassert>
#include <playback/sdk/runtime.hpp>
#include <playback/sdk/testing.hpp>

namespace pb = playback::sdk;

void testGatingPolicies() {
    // 1. Playback absent -> all live-gameplay defaults apply.
    {
        pb::testing::FakePlayback fake;
        fake.setLoaded(false);
        assert(pb::runMode() == pb::RunMode::Live);
        assert(pb::shouldRenderModHud());
        assert(pb::shouldPlayEffects());
        assert(pb::allowsPlayerInput());
        assert(pb::allowsCameraControl());
        assert(pb::viewActorId(42) == 42);
    }

    // 2. First-person replay with HUD allowed.
    {
        pb::testing::FakePlayback fake;
        fake.setReplay(true);
        fake.setShowModHud(true);
        fake.setCameraMode(pb::CameraMode::FirstPerson);
        fake.setFollowedActor(99);

        assert(pb::runMode() == pb::RunMode::Replay);
        assert(pb::shouldRenderModHud());
        assert(!pb::allowsPlayerInput());
        assert(!pb::allowsCameraControl());
        assert(pb::viewActorId(42) == 99);
    }

    // 3. Freecam replay + catch-up + exporting.
    {
        pb::testing::FakePlayback fake;
        fake.setReplay(true);
        fake.setCameraMode(pb::CameraMode::Freecam);
        fake.setShowModHud(false);
        fake.setCatchingUp(true);
        fake.setExporting(true);

        assert(pb::runMode() == pb::RunMode::Exporting);
        assert(!pb::shouldRenderModHud());
        assert(!pb::shouldPlayEffects());
        assert(pb::viewActorId(42) == 0);
    }
}
```

---

## What's next

- **Previous:** [Playback SDK Learning Hub](README.md)
- **Next:** [Guide 2: Timeline Clock & Session Lifecycle](02-timeline-and-lifecycle.md) — drive animations, physics, and particle resets across slow-mo, pause, seek, and video export.
