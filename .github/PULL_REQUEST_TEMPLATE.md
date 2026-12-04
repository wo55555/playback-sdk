## Summary

<!-- Briefly describe what this PR changes and why. -->

## Related Issues

<!-- e.g., Closes #123 -->

## Change Scope

- [ ] C ABI (`include/playback/sdk/abi.h`)
- [ ] Core Channels (`include/playback/sdk/playback.hpp`)
- [ ] Declarative & Runtime API (`include/playback/sdk/{schema,runtime,sync,sdk}.hpp`)
- [ ] Single-header distribution (`dist/playback_sdk.hpp`)
- [ ] Testing harness / unit tests (`include/playback/sdk/testing.hpp`, `tests/`)
- [ ] Examples / tutorials (`examples/`)
- [ ] Documentation (English `*.md` and Simplified Chinese `*.zh-CN.md`)
- [ ] Build / CI / packaging (`xmake.lua`, `packages/`, `.github/`)

## ABI & Compatibility Impact

> [!IMPORTANT]
> - `include/playback/sdk/abi.h` (V1) is **frozen** and must remain byte-synced with Playback. Do not reorder, resize, or remove existing structs, enum values, or function-table slots.
> - `playback-sdk` must remain **header-only C++20** with **zero Minecraft Bedrock or LeviLamina headers**.
> - Existing Core Channel APIs (`State`, `Writer`, `Reader`, `Codec`, `StateChannel`, `EventChannel`) must remain backwards-compatible.

- Describe any ABI, wire-format, or public API surface impact (or write "None"):

## Verification

- [ ] Single-header check passes: `py -3 -B scripts/generate_single_header.py --check`
- [ ] Builds and passes all targets on **MSVC** (`xmake f -y -m release --toolchain=msvc && xmake -y`)
- [ ] Builds and passes all targets on **clang-cl** (`xmake f -y -m release --toolchain=clang-cl && xmake -y`)
- [ ] Ran `playback-sdk-tests`, `playback-sdk-dist-test`, `flashlight-example`, and `tutorial-step0`..`tutorial-step5`
- [ ] Clean whitespace & line endings: `git diff --check`

## Documentation

- [ ] Updated both English (`*.md`) and Simplified Chinese (`*.zh-CN.md`) documentation where applicable
