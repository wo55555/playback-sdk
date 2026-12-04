# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.0.0-alpha.1] - 2026-12-03

Initial `v1.0.0-alpha.1` pre-release of `playback-sdk`. The V1 C ABI in [`abi.h`](include/playback/sdk/abi.h) is frozen and byte-synced with Playback, while the declarative & runtime C++20 API (`schema.hpp`, `runtime.hpp`, `sync.hpp`) is in alpha pre-release for early adopter feedback before `1.0.0`.

### Added

- **Frozen V1 C ABI ([`include/playback/sdk/abi.h`](include/playback/sdk/abi.h))**: Single exported entry point `playback_acquire_api(1u)` returning `PlaybackApiV1`, 72-byte `PlaybackState` (flags, camera mode, tick, sub-tick alpha, replay time/speed, followed/recorded actor IDs, seek generation), `PLAYBACK_CHANNEL_STATE` / `PLAYBACK_CHANNEL_EVENT` contracts, and zero-dependency runtime discovery on Windows (`playback.dll`) and Android/Linux (`libplayback.so`).
- **Core C++20 Channels ([`include/playback/sdk/playback.hpp`](include/playback/sdk/playback.hpp))**: Type-safe `StateChannel<T>` and `EventChannel<T>`, `Codec<T>` with SBO `Writer`/`Reader`, deduplicated `writeIfChanged()`, chunk-boundary baseline & late-join catch-up support, sub-tick `sample()`, safe lazy channel registration, and Playback-absent no-op fallbacks.
- **Declarative & Runtime C++20 API ([`schema.hpp`](include/playback/sdk/schema.hpp), [`runtime.hpp`](include/playback/sdk/runtime.hpp), [`sync.hpp`](include/playback/sdk/sync.hpp), [`sdk.hpp`](include/playback/sdk/sdk.hpp))**:
  - Declarative `Schema<T>` + `field()` with built-in codecs, `.varint()`, `.since(v, fallback)` schema migration, and per-field `Lerp<T>` / `blend()` (linear & shortest-arc angles).
  - Lock-free `RunMode` and policy helpers (`shouldRenderModHud`, `shouldPlayEffects`, `allowsPlayerInput`, `allowsCameraControl`, `viewActorId`).
  - `TimelineClock` & `ClockStep`.
  - `SessionTracker`, RAII `SessionSubscription`, `observeSession()`, and `tick()`.
  - `LocalVar<T>`, `ActorVar<T>`, `GlobalVar<T>`, `Effect<T>` / `Effect<void>`, and `RenderMirror<T>` (lock-free seqlock for trivially copyable types, mutex fallback otherwise).
- **Single-Header Distribution & Package ([`dist/playback_sdk.hpp`](dist/playback_sdk.hpp), [`scripts/generate_single_header.py`](scripts/generate_single_header.py), [`packages/p/playback-sdk/xmake.lua`](packages/p/playback-sdk/xmake.lua))**: Deterministic single-header generation from `sdk.hpp` (complete C++20 SDK and inlined V1 C ABI) and xmake package definition.
- **Offline Testing Harness & Examples ([`include/playback/sdk/testing.hpp`](include/playback/sdk/testing.hpp), [`examples/`](examples/), [`tests/`](tests/))**: `FakePlayback` harness (including chunk baselines, seek catch-up, late-join, HUD/camera/speed controls), core channel & high-level API unit tests, standalone single-header verification, [`examples/high_level/main.cpp`](examples/high_level/main.cpp), [`examples/tutorial/`](examples/tutorial/) (`step0`–`step5`), and [`examples/flashlight/`](examples/flashlight/).
- **Bilingual Documentation & Community Templates ([`docs/guides/`](docs/guides/README.md), [`docs/`](docs/), [`.github/`](.github/), [`CONTRIBUTING.md`](CONTRIBUTING.md))**: Progressive topic guides (Guides 01–04, EN & ZH-CN), step-by-step tutorial, integration & C ABI references, GitHub YAML issue forms, PR template, and CI/release workflows.

### Fixed

- Resolved `clang-cl /W4` warnings (`ChannelCore` constructor member initializer order and `Schema<T>::version` unused-variable warnings) for warning-free builds across both MSVC and `clang-cl`.

[unreleased]: https://github.com/wo55555/playback-sdk/compare/v1.0.0-alpha.1...HEAD
[1.0.0-alpha.1]: https://github.com/wo55555/playback-sdk/releases/tag/v1.0.0-alpha.1
