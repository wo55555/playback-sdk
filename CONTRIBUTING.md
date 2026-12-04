# Contributing to playback-sdk

Thank you for contributing to `playback-sdk`. This guide covers the SDK's components, non-negotiable invariants, local build/test commands, and pull request checklist.

## SDK Components

`playback-sdk` is organized into focused components plus a generated single-header distribution and an offline test harness:

| Component | Files | Purpose |
| --- | --- | --- |
| **C ABI** | `include/playback/sdk/abi.h` | Frozen V1 C99/C++ ABI (`PlaybackApiV1`, `playback_acquire_api`). Zero C++ types across DLL/SO boundaries; byte-synced with Playback. |
| **Core Channels** | `include/playback/sdk/playback.hpp` | Low-level C++20 primitives (`State`, `Writer`, `Reader`, `Codec`, `StateChannel`, `EventChannel`, `registerPendingChannels`). |
| **Declarative & Runtime API** | `include/playback/sdk/schema.hpp`, `runtime.hpp`, `sync.hpp`, `sdk.hpp` | Ergonomic C++20 helpers (`Schema`, `Lerp`, `RunMode`, `TimelineClock`, `SessionTracker`, `LocalVar`, `ActorVar`, `GlobalVar`, `Effect`, `RenderMirror`). |
| **Single Header** | `dist/playback_sdk.hpp` | Generated standalone header bundling the V1 C ABI, Core Channels, and Declarative & Runtime API for single-file vendoring. |
| **Test Harness** | `include/playback/sdk/testing.hpp` | `FakePlayback` in-memory runtime for unit tests without running Minecraft Bedrock. |

## Design Invariants

All changes must preserve these core constraints:

1. **Zero game/mod-loader headers.** `playback-sdk` must compile standalone with standard C++20 (plus minimal OS dynamic-lookup headers: `<Windows.h>` on Windows, `<dlfcn.h>` on Android/Linux). Never include Minecraft Bedrock, LeviLamina, or external library headers.
2. **Frozen V1 C ABI.** `include/playback/sdk/abi.h` is binary-frozen and byte-synced with the Playback mod repository. Never modify, reorder, resize, or remove existing structs, enum values, or `PlaybackApiV1` slots.
3. **Static-initialization & unload safety.** Static/global channels (`StateChannel`, `EventChannel`, `LocalVar`, `ActorVar`, `GlobalVar`, `Effect`) must only perform module-local intrusive list registration during static initialization—never call into Playback from constructors. Destructors must guard against process shutdown and unloaded Playback DLL/SO instances.
4. **Thread-safety contract.**
   - Lock-free & thread-safe from any thread: pure read-only queries (`available()`, `state()`, `isRecording()`, `isReplaying()`, `isCatchingUp()`, `RenderMirror` snapshot reads). They must never trigger channel registration.
   - Client thread only: channel registration, `write()` / `writeIfChanged()`, channel history queries, and Playback callbacks (`onRecord`, `onEvent`, `onReset`).
5. **No exceptions across ABI & `/W4` clean.** Keep the codebase warning-free at `/W4` (MSVC and `clang-cl`) under C++20.

## Local Build & Testing

The repository uses [xmake](https://xmake.io/) and tests both `msvc` and `clang-cl` toolchains in CI (`.github/workflows/ci.yml`).

### Build and run all tests (MSVC)

```powershell
xmake f -y -m release --toolchain=msvc
xmake -y
xmake run playback-sdk-tests
xmake run playback-sdk-high-level-tests
xmake run playback-sdk-dist-test
xmake run flashlight-example
xmake run high-level-example
foreach ($step in 0..5) { xmake run tutorial-step$step; if ($LASTEXITCODE) { exit $LASTEXITCODE } }
```

### Build and run all tests (clang-cl)

```powershell
xmake f -y -m release --toolchain=clang-cl
xmake -y
xmake run playback-sdk-tests
xmake run playback-sdk-high-level-tests
xmake run playback-sdk-dist-test
xmake run flashlight-example
xmake run high-level-example
foreach ($step in 0..5) { xmake run tutorial-step$step; if ($LASTEXITCODE) { exit $LASTEXITCODE } }
```

> [!TIP]
> `playback-sdk-dist-test` and `tutorial-step0`..`tutorial-step5` compile directly against `dist/playback_sdk.hpp` without `-I include`, verifying single-header self-containment.

## Regenerating `dist/playback_sdk.hpp`

Whenever any header under `include/playback/sdk/` changes, regenerate the single-header distribution and verify it is up to date:

```powershell
py -3 -B scripts/generate_single_header.py
py -3 -B scripts/generate_single_header.py --check
```

Do not hand-edit `dist/playback_sdk.hpp`.

## Bilingual Documentation Convention

Documentation is maintained in both **English** (`*.md`) and **Simplified Chinese** (`*.zh-CN.md`), including topic guides under `docs/guides/` and core references (`README.md`, `docs/tutorial.md`, `docs/integration.md`, `docs/abi.md`).

- When adding or updating user-facing documentation, keep the corresponding `*.zh-CN.md` (or `*.md`) counterpart in sync.
- Keep code examples compilable and aligned with the current headers and `dist/playback_sdk.hpp`.

## Pull Request Checklist

Before opening a pull request:

- [ ] Regenerated `dist/playback_sdk.hpp` if headers changed (`py -3 -B scripts/generate_single_header.py --check` passes).
- [ ] Built and ran `playback-sdk-tests`, `playback-sdk-high-level-tests`, `playback-sdk-dist-test`, `flashlight-example`, `high-level-example`, and `tutorial-step0`..`tutorial-step5` on both `msvc` and `clang-cl`.
- [ ] Preserved frozen V1 `abi.h` layout and kept zero MC/LeviLamina dependencies.
- [ ] Updated both English and `*.zh-CN.md` docs if behavior or APIs changed.
- [ ] Verified LF line endings and clean diffs (`git diff --check`).
