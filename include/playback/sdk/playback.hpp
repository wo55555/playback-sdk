#pragma once
#ifndef PLAYBACK_SDK_HPP
#define PLAYBACK_SDK_HPP

#include "abi.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#elif defined(__ANDROID__) || defined(__linux__)
#include <dlfcn.h>
#endif

// Playback SDK v1 (C++20).
// Read-only state queries (available(), state(), isRecording(), isReplaying(), isCatchingUp()) are
// lock-free and thread-safe. Channel registration, registerPendingChannels(), writing, reading stored
// records, and Playback callbacks run on the Minecraft client thread.
namespace playback::sdk {

/// Actor runtime ID used for world-global records not associated with a specific actor.
inline constexpr int64_t kGlobalActorId = 0;

namespace detail {

enum class ApiPresence : uint8_t {
    NotLoaded,
    Unsupported,
    Ready,
};

struct ResolvedApi {
    ApiPresence presence = ApiPresence::NotLoaded;
    PlaybackApiV1 const* api = nullptr;
};

inline bool isValidApiV1(PlaybackApiV1 const* api) noexcept {
    return api != nullptr
        && api->apiVersion == PLAYBACK_API_VERSION
        && api->structSize >= sizeof(PlaybackApiV1)
        && api->getState != nullptr
        && api->registerChannel != nullptr
        && api->unregisterChannel != nullptr
        && api->writeRecord != nullptr;
}

inline std::atomic<PlaybackApiV1 const*>& apiOverrideSlot() noexcept {
    static std::atomic<PlaybackApiV1 const*> slot{nullptr};
    return slot;
}

inline std::atomic<uint64_t>& apiGenerationSlot() noexcept {
    static std::atomic<uint64_t> generation{0};
    return generation;
}

// Bumped whenever the override changes so channels retry registration immediately.
inline uint64_t apiGeneration() noexcept {
    return apiGenerationSlot().load(std::memory_order_acquire);
}

// Replaces playback library lookup for in-process testing; pass nullptr to restore default resolution.
inline void setApiOverride(PlaybackApiV1 const* api) noexcept {
    apiOverrideSlot().store(api, std::memory_order_release);
    apiGenerationSlot().fetch_add(1, std::memory_order_acq_rel);
}

inline PlaybackApiV1 const* apiOverride() noexcept {
    return apiOverrideSlot().load(std::memory_order_acquire);
}

inline ResolvedApi resolveApi() noexcept {
    if (PlaybackApiV1 const* const ov = apiOverrideSlot().load(std::memory_order_acquire)) {
        if (ov->structSize == 0 && ov->apiVersion == 0 && !ov->getState && !ov->registerChannel
            && !ov->unregisterChannel && !ov->writeRecord) {
            return {};
        }
        if (isValidApiV1(ov)) {
            return {ApiPresence::Ready, ov};
        }
        return {ApiPresence::Unsupported, nullptr};
    }

    // Lock-free cache state: 0 = unresolved (retry while Playback is not yet loaded), 1 = Ready, 2 = Unsupported.
    static std::atomic<uint8_t> state{0};
    static std::atomic<PlaybackApiV1 const*> cachedApi{nullptr};

    uint8_t const current = state.load(std::memory_order_acquire);
    if (current == 1u) {
        return {ApiPresence::Ready, cachedApi.load(std::memory_order_relaxed)};
    }
    if (current == 2u) {
        return {ApiPresence::Unsupported, nullptr};
    }

#if defined(_WIN32) || defined(__ANDROID__) || defined(__linux__)
    using AcquireFn = PlaybackApiV1 const* (*)(uint32_t);
    PlaybackApiV1 const* api = nullptr;

#if defined(_WIN32)
    HMODULE const mod = ::GetModuleHandleW(L"playback.dll");
    if (!mod) {
        return {};
    }
    auto const acquire = reinterpret_cast<AcquireFn>(::GetProcAddress(mod, "playback_acquire_api"));
    api = acquire ? acquire(PLAYBACK_API_VERSION) : nullptr;
#else
    void* const handle = ::dlopen("libplayback.so", RTLD_NOLOAD | RTLD_LAZY);
    if (!handle) {
        return {};
    }
    auto const acquire = reinterpret_cast<AcquireFn>(::dlsym(handle, "playback_acquire_api"));
    api = acquire ? acquire(PLAYBACK_API_VERSION) : nullptr;
    ::dlclose(handle);
#endif

    if (isValidApiV1(api)) {
        cachedApi.store(api, std::memory_order_relaxed);
        state.store(1u, std::memory_order_release);
        return {ApiPresence::Ready, api};
    }
    state.store(2u, std::memory_order_release);
    return {ApiPresence::Unsupported, nullptr};
#else
    return {};
#endif
}

using Clock = std::chrono::steady_clock;
using ClockFn = Clock::time_point (*)() noexcept;

inline std::atomic<ClockFn>& clockOverrideSlot() noexcept {
    static std::atomic<ClockFn> slot{nullptr};
    return slot;
}

inline void setClockOverride(ClockFn fn) noexcept {
    clockOverrideSlot().store(fn, std::memory_order_release);
}

inline Clock::time_point now() noexcept {
    if (auto const fn = clockOverrideSlot().load(std::memory_order_acquire)) {
        return fn();
    }
    return Clock::now();
}

// Checks made before calling into Playback from a destructor; overridable for in-process testing.
struct RuntimeHooks {
    bool (*shutdownInProgress)() noexcept = nullptr;
    bool (*playbackLoaded)() noexcept = nullptr;
};

inline std::atomic<RuntimeHooks const*>& runtimeHooksSlot() noexcept {
    static std::atomic<RuntimeHooks const*> slot{nullptr};
    return slot;
}

inline void setRuntimeHooksOverride(RuntimeHooks const* hooks) noexcept {
    runtimeHooksSlot().store(hooks, std::memory_order_release);
}

inline RuntimeHooks const* runtimeHooksOverride() noexcept {
    return runtimeHooksSlot().load(std::memory_order_acquire);
}

// True while the process exits (DLL_PROCESS_DETACH from ExitProcess), as opposed to a dynamic unload.
inline bool processShuttingDown() noexcept {
    if (auto const* hooks = runtimeHooksSlot().load(std::memory_order_acquire); hooks && hooks->shutdownInProgress) {
        return hooks->shutdownInProgress();
    }
#if defined(_WIN32)
    using ShutdownFn = BOOLEAN(NTAPI*)();
    static ShutdownFn const fn = []() noexcept -> ShutdownFn {
        HMODULE const ntdll = ::GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<ShutdownFn>(::GetProcAddress(ntdll, "RtlDllShutdownInProgress")) : nullptr;
    }();
    return fn && fn() != 0;
#else
    return false;
#endif
}

inline bool playbackLoaded() noexcept {
    if (auto const* hooks = runtimeHooksSlot().load(std::memory_order_acquire); hooks && hooks->playbackLoaded) {
        return hooks->playbackLoaded();
    }
    if (apiOverrideSlot().load(std::memory_order_acquire) != nullptr) {
        return true;
    }
#if defined(_WIN32)
    return ::GetModuleHandleW(L"playback.dll") != nullptr;
#elif defined(__ANDROID__) || defined(__linux__)
    void* const handle = ::dlopen("libplayback.so", RTLD_NOLOAD | RTLD_LAZY);
    if (handle) {
        ::dlclose(handle);
        return true;
    }
    return false;
#else
    return false;
#endif
}

inline bool canCallPlayback() noexcept {
    return !processShuttingDown() && playbackLoaded();
}

// Intrusive list of every live channel in this module so registerPendingChannels() can register them lazily.
// Linking only touches pointers, keeping static channel construction safe inside DllMain / static init.
class ChannelBase {
public:
    ChannelBase(ChannelBase const&) = delete;
    ChannelBase& operator=(ChannelBase const&) = delete;

protected:
    using RegisterFn = bool (*)(ChannelBase&) noexcept;

    explicit ChannelBase(RegisterFn registerFn) noexcept
        : registerFn_(registerFn)
        , next_(head()) {
        if (next_) {
            next_->prev_ = this;
        }
        head() = this;
    }

    ~ChannelBase() {
        if (prev_) {
            prev_->next_ = next_;
        } else {
            head() = next_;
        }
        if (next_) {
            next_->prev_ = prev_;
        }
    }

private:
    friend void registerPendingChannels() noexcept;

    static ChannelBase*& head() noexcept {
        static ChannelBase* first = nullptr;
        return first;
    }

    RegisterFn registerFn_ = nullptr;
    ChannelBase* prev_ = nullptr;
    ChannelBase* next_ = nullptr;
};

inline void registerPendingChannels() noexcept {
    for (ChannelBase* ch = ChannelBase::head(); ch; ch = ch->next_) {
        ch->registerFn_(*ch);
    }
}

struct EmptyCache {};

} // namespace detail

/// Active camera mode reported in `State::cameraMode`.
enum class CameraMode : uint32_t {
    /// Outside replay or camera mode unavailable.
    None = PLAYBACK_CAMERA_NONE,
    /// Free-flying replay editor camera.
    Freecam = PLAYBACK_CAMERA_FREECAM,
    /// First-person camera attached to `State::followedActorRuntimeId`.
    FirstPerson = PLAYBACK_CAMERA_FIRST_PERSON,
    /// Third-person camera attached to `State::followedActorRuntimeId`.
    ThirdPerson = PLAYBACK_CAMERA_THIRD_PERSON,
};

/// Snapshot of Playback's recording, replay, camera, and timeline state.
struct State {
    /// Playback ABI version that produced this snapshot (`PLAYBACK_API_VERSION`).
    uint32_t apiVersion = 0;
    /// Bitmask of `PlaybackStateFlags`.
    uint32_t flags = 0;
    /// Active replay camera mode (`CameraMode::None` outside replay).
    CameraMode cameraMode = CameraMode::None;
    /// 0-based editor timeline playhead tick (`0` outside replay).
    int32_t playheadTick = 0;
    /// Total ticks in the loaded replay (`0` outside replay).
    int32_t totalTicks = 0;
    /// Effective replay speed multiplier (`0.0f` outside replay).
    float replaySpeed = 0.0f;
    /// Sub-tick fraction in `[0, 1)` paired with `currentTick`; valid when `hasTickAlpha()` is true.
    float tickAlpha = 0.0f;
    /// Playhead position in seconds (`0.0` outside replay).
    double replayTimeSeconds = 0.0;
    /// 0-based Playback timeline tick (NOT Minecraft `Level::getTime()`).
    /// Recorded tick count while recording, replay simulation tick paired with `tickAlpha` during replay
    /// (same coordinate space as `Record<T>::tick`), and `0` when idle.
    int64_t currentTick = 0;
    /// Replay-level runtime ID of the actor followed by the replay camera (`0` outside replay or when none).
    int64_t followedActorRuntimeId = 0;
    /// Replay-level runtime ID of the recorded local player (`0` outside replay or when none).
    int64_t recordedPlayerRuntimeId = 0;
    /// Monotonically incremented on seek, replay restart, or replay exit; unchanged during normal forward playback.
    uint64_t seekGeneration = 0;

    /// True while a recording session is active (remains true while paused; check `isRecordingPaused()`).
    bool isRecording() const noexcept { return (flags & PLAYBACK_STATE_RECORDING) != 0; }
    /// True while the active recording session is paused.
    bool isRecordingPaused() const noexcept { return (flags & PLAYBACK_STATE_RECORDING_PAUSED) != 0; }
    /// True while a replay session is loaded and active (editor playback or video export).
    bool isReplaying() const noexcept { return (flags & PLAYBACK_STATE_REPLAY_ACTIVE) != 0; }
    /// True while replay simulation playback is paused.
    bool isReplayPaused() const noexcept { return (flags & PLAYBACK_STATE_REPLAY_PAUSED) != 0; }
    /// True while a replay video/frame export is running.
    bool isExporting() const noexcept { return (flags & PLAYBACK_STATE_EXPORTING) != 0; }
    /// True while the replay editor camera/timeline preview is active (distinct from normal free-edit replay).
    bool isCameraPreviewing() const noexcept { return (flags & PLAYBACK_STATE_PREVIEWING) != 0; }
    /// True when third-party mod HUD overlays should be rendered.
    /// Set outside replay/export; during replay, set only when mod HUD display is permitted
    /// (for example, first-person camera with mod HUD enabled). Prefer this over `isHudHidden()` to gate mod HUDs.
    bool shouldShowModHud() const noexcept { return (flags & PLAYBACK_STATE_SHOW_MOD_HUD) != 0; }
    /// True when the replay editor's "Hide HUD" toggle is enabled (independent of `shouldShowModHud()` camera rules).
    bool isHudHidden() const noexcept { return (flags & PLAYBACK_STATE_HIDE_HUD_ACTIVE) != 0; }
    /// True when `tickAlpha` holds a valid sub-tick interpolation fraction for this frame.
    bool hasTickAlpha() const noexcept { return (flags & PLAYBACK_STATE_HAS_TICK_ALPHA) != 0; }
    /// True while Playback is fast-forwarding to a seek target or delivering late-join state catch-up.
    /// Skip one-shot effects such as sounds, particles, and screen flashes while true.
    bool isCatchingUp() const noexcept { return (flags & PLAYBACK_STATE_CATCHING_UP) != 0; }

    /// True when `cameraMode == CameraMode::Freecam`.
    bool isFreecam() const noexcept { return cameraMode == CameraMode::Freecam; }
    /// True when `cameraMode == CameraMode::FirstPerson`.
    bool isFirstPerson() const noexcept { return cameraMode == CameraMode::FirstPerson; }
    /// True when `cameraMode == CameraMode::ThirdPerson`.
    bool isThirdPerson() const noexcept { return cameraMode == CameraMode::ThirdPerson; }

    /// Continuous 0-based timeline tick (`currentTick + alpha`) suitable for `StateChannel::sample()`.
    /// Uses `tickAlpha` when `hasTickAlpha()` is true; otherwise falls back to `fallbackAlpha`.
    /// NaN is treated as `0.0`, and the fraction is clamped to `[0, 1]`.
    double interpolatedTick(float fallbackAlpha = 0.0f) const noexcept {
        float const rawAlpha = hasTickAlpha() ? tickAlpha : fallbackAlpha;
        double const alpha = std::isnan(rawAlpha) ? 0.0 : static_cast<double>(std::clamp(rawAlpha, 0.0f, 1.0f));
        return static_cast<double>(currentTick) + alpha;
    }
};

/// Returns true if a compatible Playback runtime (`PLAYBACK_API_VERSION`) is loaded and ready.
/// Thread-safe and lock-free.
inline bool available() noexcept {
    auto const resolved = detail::resolveApi();
    return resolved.presence == detail::ApiPresence::Ready && resolved.api != nullptr;
}

/// Queries the current Playback state snapshot without mutating channels.
/// Pure read-only, lock-free, and thread-safe.
/// Returns `std::nullopt` when Playback is not loaded, unsupported, or `getState()` fails.
inline std::optional<State> state() noexcept {
    auto const resolved = detail::resolveApi();
    if (resolved.presence != detail::ApiPresence::Ready || !resolved.api) {
        return std::nullopt;
    }
    PlaybackState raw{};
    raw.structSize = static_cast<uint32_t>(sizeof(PlaybackState));
    if (!resolved.api->getState(&raw)) {
        return std::nullopt;
    }
    uint32_t const written = raw.structSize;
    auto hasField = [written](size_t endOffset) noexcept { return endOffset <= written; };

    State s{};
    if (hasField(offsetof(PlaybackState, apiVersion) + sizeof(raw.apiVersion))) {
        s.apiVersion = raw.apiVersion;
    }
    if (hasField(offsetof(PlaybackState, flags) + sizeof(raw.flags))) {
        s.flags = raw.flags;
    }
    if (hasField(offsetof(PlaybackState, cameraMode) + sizeof(raw.cameraMode))) {
        s.cameraMode = raw.cameraMode <= PLAYBACK_CAMERA_THIRD_PERSON
            ? static_cast<CameraMode>(raw.cameraMode)
            : CameraMode::None;
    }
    if (hasField(offsetof(PlaybackState, playheadTick) + sizeof(raw.playheadTick))) {
        s.playheadTick = raw.playheadTick;
    }
    if (hasField(offsetof(PlaybackState, totalTicks) + sizeof(raw.totalTicks))) {
        s.totalTicks = raw.totalTicks;
    }
    if (hasField(offsetof(PlaybackState, replaySpeed) + sizeof(raw.replaySpeed))) {
        s.replaySpeed = raw.replaySpeed;
    }
    if (hasField(offsetof(PlaybackState, tickAlpha) + sizeof(raw.tickAlpha))) {
        s.tickAlpha = raw.tickAlpha;
    }
    if (hasField(offsetof(PlaybackState, replayTimeSeconds) + sizeof(raw.replayTimeSeconds))) {
        s.replayTimeSeconds = raw.replayTimeSeconds;
    }
    if (hasField(offsetof(PlaybackState, currentTick) + sizeof(raw.currentTick))) {
        s.currentTick = raw.currentTick;
    }
    if (hasField(offsetof(PlaybackState, followedActorRuntimeId) + sizeof(raw.followedActorRuntimeId))) {
        s.followedActorRuntimeId = raw.followedActorRuntimeId;
    }
    if (hasField(offsetof(PlaybackState, recordedPlayerRuntimeId) + sizeof(raw.recordedPlayerRuntimeId))) {
        s.recordedPlayerRuntimeId = raw.recordedPlayerRuntimeId;
    }
    if (hasField(offsetof(PlaybackState, seekGeneration) + sizeof(raw.seekGeneration))) {
        s.seekGeneration = raw.seekGeneration;
    }
    return s;
}

/// Returns true when Playback is loaded and a recording session is active (including while paused).
/// Pure read-only and thread-safe.
inline bool isRecording() noexcept {
    auto const s = state();
    return s && s->isRecording();
}

/// Returns true when Playback is loaded and a replay session is active.
/// Pure read-only and thread-safe.
inline bool isReplaying() noexcept {
    auto const s = state();
    return s && s->isReplaying();
}

/// Returns true when Playback is fast-forwarding to a seek target or delivering late-join state catch-up.
/// Pure read-only and thread-safe.
inline bool isCatchingUp() noexcept {
    auto const s = state();
    return s && s->isCatchingUp();
}

/// Attempts registration for all live `StateChannel` and `EventChannel` instances in this module that are not yet
/// registered (each channel obeys its 1-second retry throttle).
/// Client thread only; never call from background or render threads.
/// Call this on a client tick when using callback-only channels (for example, an `EventChannel` that only listens
/// to `onEvent` during replay without calling `write()`, `hasHistory()`, or `history()`).
inline void registerPendingChannels() noexcept {
    detail::registerPendingChannels();
}

/// Little-endian binary encoder with a 256-byte small-buffer optimization (zero heap allocation up to
/// `kInlineCapacity` bytes) and a hard payload ceiling of `kMaxSize` (`PLAYBACK_MOD_DATA_MAX_RECORD_SIZE`).
/// Errors are sticky: once `ok()` becomes false, subsequent writes are no-ops until `clear()`.
class Writer {
public:
    /// Inline buffer capacity in bytes; payloads at or below this size avoid heap allocation.
    static constexpr size_t kInlineCapacity = 256;
    /// Maximum encoded payload size in bytes (`PLAYBACK_MOD_DATA_MAX_RECORD_SIZE`, 16 KiB).
    static constexpr size_t kMaxSize = PLAYBACK_MOD_DATA_MAX_RECORD_SIZE;

    Writer() noexcept = default;

    /// Writes a boolean as a single byte (`0` or `1`).
    void boolean(bool v) { u8(v ? uint8_t{1} : uint8_t{0}); }
    /// Writes an unsigned 8-bit integer.
    void u8(uint8_t v) { putUnsigned(v); }
    /// Writes a little-endian unsigned 16-bit integer.
    void u16(uint16_t v) { putUnsigned(v); }
    /// Writes a little-endian unsigned 32-bit integer.
    void u32(uint32_t v) { putUnsigned(v); }
    /// Writes a little-endian unsigned 64-bit integer.
    void u64(uint64_t v) { putUnsigned(v); }
    /// Writes a signed 8-bit integer.
    void i8(int8_t v) { putUnsigned(static_cast<uint8_t>(v)); }
    /// Writes a little-endian signed 16-bit integer.
    void i16(int16_t v) { putUnsigned(static_cast<uint16_t>(v)); }
    /// Writes a little-endian signed 32-bit integer.
    void i32(int32_t v) { putUnsigned(static_cast<uint32_t>(v)); }
    /// Writes a little-endian signed 64-bit integer.
    void i64(int64_t v) { putUnsigned(static_cast<uint64_t>(v)); }
    /// Writes an IEEE-754 32-bit float in little-endian bit order.
    void f32(float v) { putUnsigned(std::bit_cast<uint32_t>(v)); }
    /// Writes an IEEE-754 64-bit double in little-endian bit order.
    void f64(double v) { putUnsigned(std::bit_cast<uint64_t>(v)); }

    /// Writes an unsigned 64-bit integer using unsigned LEB128 encoding (1..10 bytes).
    void varuint(uint64_t v) {
        if (!ok_) {
            return;
        }
        uint8_t tmp[10]{};
        size_t count = 0;
        do {
            uint8_t byte = static_cast<uint8_t>(v & 0x7Fu);
            v >>= 7;
            if (v != 0) {
                byte |= 0x80u;
            }
            tmp[count++] = byte;
        } while (v != 0);
        appendRaw(tmp, count);
    }

    /// Writes a signed 64-bit integer using ZigZag + unsigned LEB128 encoding (1..10 bytes).
    void varint(int64_t v) {
        uint64_t const signMask = v < 0 ? ~uint64_t{0} : uint64_t{0};
        uint64_t const zigzag = (static_cast<uint64_t>(v) << 1) ^ signMask;
        varuint(zigzag);
    }

    /// Writes a length-prefixed byte array (`varuint` byte length followed by raw bytes).
    void bytes(std::span<uint8_t const> payload) {
        if (!ok_) {
            return;
        }
        if (!payload.empty() && payload.data() == nullptr) {
            ok_ = false;
            return;
        }
        varuint(static_cast<uint64_t>(payload.size()));
        if (!payload.empty()) {
            appendRaw(payload.data(), payload.size());
        }
    }

    /// Writes a length-prefixed byte array from a raw pointer and byte length.
    /// Marks `ok()` false (without setting `overflowed()`) if `len > 0 && dataPtr == nullptr`.
    void bytes(void const* dataPtr, size_t len) {
        if (len > 0 && !dataPtr) {
            ok_ = false;
            return;
        }
        bytes(std::span<uint8_t const>(static_cast<uint8_t const*>(dataPtr), len));
    }

    /// Writes a length-prefixed UTF-8 string (`varuint` byte length followed by raw UTF-8 bytes).
    void string(std::string_view text) {
        if (!ok_) {
            return;
        }
        varuint(static_cast<uint64_t>(text.size()));
        if (!text.empty()) {
            appendRaw(reinterpret_cast<uint8_t const*>(text.data()), text.size());
        }
    }

    /// Pointer to the encoded bytes (points into inline storage until promoted to heap).
    uint8_t const* data() const noexcept { return usingHeap_ ? heapBuf_.data() : inlineBuf_; }
    /// Number of bytes written so far.
    size_t size() const noexcept { return size_; }
    /// True when no bytes have been written.
    bool empty() const noexcept { return size_ == 0; }
    /// Contiguous view of all bytes written so far.
    std::span<uint8_t const> view() const noexcept { return {data(), size_}; }
    /// Sticky success flag: false if any write overflowed `kMaxSize` or received an invalid null buffer with `len > 0`.
    bool ok() const noexcept { return ok_; }
    /// True specifically when a write attempted to exceed `kMaxSize` (always implies `!ok()`).
    bool overflowed() const noexcept { return overflowed_; }
    /// True if payload size exceeded `kInlineCapacity` and spilled to heap storage.
    bool usingHeap() const noexcept { return usingHeap_; }

    /// Resets the buffer, switches back to inline storage, and clears sticky error flags.
    void clear() noexcept {
        size_ = 0;
        usingHeap_ = false;
        heapBuf_.clear();
        ok_ = true;
        overflowed_ = false;
    }

private:
    template <class U>
    void putUnsigned(U value) {
        if (!ok_) {
            return;
        }
        if constexpr (sizeof(U) == 1) {
            uint8_t const b = static_cast<uint8_t>(value);
            appendRaw(&b, 1);
        } else {
            uint8_t tmp[sizeof(U)]{};
            for (size_t i = 0; i < sizeof(U); ++i) {
                tmp[i] = static_cast<uint8_t>((value >> (i * 8)) & U{0xFFu});
            }
            appendRaw(tmp, sizeof(U));
        }
    }

    void appendRaw(uint8_t const* src, size_t n) {
        if (!ok_ || n == 0) {
            return;
        }
        if (n > kMaxSize || size_ > kMaxSize - n) {
            ok_ = false;
            overflowed_ = true;
            return;
        }
        size_t const newSize = size_ + n;
        if (!usingHeap_) {
            if (newSize <= kInlineCapacity) {
                std::memcpy(inlineBuf_ + size_, src, n);
                size_ = newSize;
                return;
            }
            heapBuf_.reserve((std::max)(newSize, kInlineCapacity * 2));
            heapBuf_.assign(inlineBuf_, inlineBuf_ + size_);
            usingHeap_ = true;
        }
        heapBuf_.insert(heapBuf_.end(), src, src + n);
        size_ = newSize;
    }

    alignas(8) uint8_t inlineBuf_[kInlineCapacity]{};
    std::vector<uint8_t> heapBuf_{};
    size_t size_ = 0;
    bool usingHeap_ = false;
    bool ok_ = true;
    bool overflowed_ = false;
};

/// Bounds-checked little-endian binary decoder with a sticky `ok()` flag.
/// Once a read fails (truncated input, invalid boolean byte, malformed varint, or `fail()`),
/// `ok()` stays false and subsequent reads return zero/empty values.
/// Note: `StateChannel` and `EventChannel` require `reader.done()` (`ok() && eof()`) after decoding,
/// automatically rejecting records that leave unread trailing bytes.
class Reader {
public:
    /// Constructs a reader over `[data, data + size)`. Marks `ok()` false if `size > 0 && data == nullptr`.
    Reader(uint8_t const* data, size_t size) noexcept
        : data_(data)
        , size_(size)
        , ok_(size == 0 || data != nullptr) {}

    /// Constructs a reader over a contiguous byte span.
    explicit Reader(std::span<uint8_t const> payload) noexcept
        : Reader(payload.data(), payload.size()) {}

    /// Reads a boolean byte (`0` or `1`); any other value marks `ok()` false.
    bool boolean() noexcept {
        uint8_t const b = u8();
        if (!ok_ || b > 1u) {
            ok_ = false;
            return false;
        }
        return b != 0;
    }

    /// Reads an unsigned 8-bit integer.
    uint8_t u8() noexcept { return getUnsigned<uint8_t>(); }
    /// Reads a little-endian unsigned 16-bit integer.
    uint16_t u16() noexcept { return getUnsigned<uint16_t>(); }
    /// Reads a little-endian unsigned 32-bit integer.
    uint32_t u32() noexcept { return getUnsigned<uint32_t>(); }
    /// Reads a little-endian unsigned 64-bit integer.
    uint64_t u64() noexcept { return getUnsigned<uint64_t>(); }
    /// Reads a signed 8-bit integer.
    int8_t i8() noexcept { return static_cast<int8_t>(getUnsigned<uint8_t>()); }
    /// Reads a little-endian signed 16-bit integer.
    int16_t i16() noexcept { return static_cast<int16_t>(getUnsigned<uint16_t>()); }
    /// Reads a little-endian signed 32-bit integer.
    int32_t i32() noexcept { return static_cast<int32_t>(getUnsigned<uint32_t>()); }
    /// Reads a little-endian signed 64-bit integer.
    int64_t i64() noexcept { return static_cast<int64_t>(getUnsigned<uint64_t>()); }

    /// Reads an IEEE-754 32-bit float in little-endian bit order.
    float f32() noexcept {
        uint32_t const bits = getUnsigned<uint32_t>();
        return ok_ ? std::bit_cast<float>(bits) : 0.0f;
    }

    /// Reads an IEEE-754 64-bit double in little-endian bit order.
    double f64() noexcept {
        uint64_t const bits = getUnsigned<uint64_t>();
        return ok_ ? std::bit_cast<double>(bits) : 0.0;
    }

    /// Reads an unsigned 64-bit LEB128 integer (at most 10 bytes, rejecting 64-bit overflow).
    uint64_t varuint() noexcept {
        if (!ok_) {
            return 0;
        }
        uint64_t result = 0;
        unsigned shift = 0;
        for (int i = 0; i < 10; ++i) {
            if (pos_ >= size_) {
                ok_ = false;
                return 0;
            }
            uint8_t const byte = data_[pos_++];
            if (i == 9 && byte > 1u) {
                ok_ = false;
                return 0;
            }
            result |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
            if ((byte & 0x80u) == 0) {
                return result;
            }
            shift += 7;
        }
        ok_ = false;
        return 0;
    }

    /// Reads a ZigZag + unsigned LEB128 signed 64-bit integer.
    int64_t varint() noexcept {
        uint64_t const u = varuint();
        if (!ok_) {
            return 0;
        }
        uint64_t const decoded = (u >> 1) ^ (~(u & 1u) + 1u);
        return static_cast<int64_t>(decoded);
    }

    /// Reads a length-prefixed byte array as a zero-copy span into the underlying buffer.
    std::span<uint8_t const> bytesView() noexcept {
        uint64_t const len = varuint();
        if (!ok_ || len > size_ - pos_) {
            ok_ = false;
            return {};
        }
        auto const n = static_cast<size_t>(len);
        std::span<uint8_t const> out(data_ + pos_, n);
        pos_ += n;
        return out;
    }

    /// Reads a length-prefixed byte array into an owning `std::vector<uint8_t>`.
    std::vector<uint8_t> bytes() {
        auto const view = bytesView();
        if (!ok_) {
            return {};
        }
        return std::vector<uint8_t>(view.begin(), view.end());
    }

    /// Reads a length-prefixed UTF-8 string as a zero-copy `std::string_view` into the underlying buffer.
    std::string_view stringView() noexcept {
        auto const view = bytesView();
        if (!ok_) {
            return {};
        }
        return std::string_view(reinterpret_cast<char const*>(view.data()), view.size());
    }

    /// Reads a length-prefixed UTF-8 string into an owning `std::string`.
    std::string string() {
        auto const sv = stringView();
        if (!ok_) {
            return {};
        }
        return std::string(sv);
    }

    /// Advances the cursor by `n` bytes; returns false and marks `ok()` false if fewer than `n` bytes remain.
    bool skip(size_t n) noexcept {
        if (!ok_ || n > size_ - pos_) {
            ok_ = false;
            return false;
        }
        pos_ += n;
        return true;
    }

    /// Explicitly marks the reader as failed (`ok()` becomes false).
    void fail() noexcept { ok_ = false; }

    /// Sticky success flag; true if no read error has occurred so far.
    bool ok() const noexcept { return ok_; }
    /// Position-only end-of-buffer check (`position() == size`); does NOT check `ok()`.
    bool eof() const noexcept { return pos_ == size_; }
    /// True iff all reads succeeded and every input byte was consumed (`ok() && eof()`).
    /// Channels automatically reject decoded records when `done()` is false.
    bool done() const noexcept { return ok_ && pos_ == size_; }
    /// Number of unread bytes remaining in the buffer.
    size_t remaining() const noexcept { return size_ - pos_; }
    /// Current read cursor offset in bytes from the start of the buffer.
    size_t position() const noexcept { return pos_; }

private:
    template <class U>
    U getUnsigned() noexcept {
        if (!ok_ || size_ - pos_ < sizeof(U)) {
            ok_ = false;
            return U{0};
        }
        if constexpr (sizeof(U) == 1) {
            return static_cast<U>(data_[pos_++]);
        } else {
            U value{0};
            for (size_t i = 0; i < sizeof(U); ++i) {
                value |= static_cast<U>(data_[pos_ + i]) << (i * 8);
            }
            pos_ += sizeof(U);
            return value;
        }
    }

    uint8_t const* data_ = nullptr;
    size_t size_ = 0;
    size_t pos_ = 0;
    bool ok_ = true;
};

/// Primary serialization customization point. Specialize `playback::sdk::Codec<T>` with:
/// - `static void write(playback::sdk::Writer&, T const&);`
/// - `static bool read(playback::sdk::Reader&, T&);`
///     (only records whose `channelVersion` equals the channel's `version()` are decoded; others are rejected), OR
/// - `static bool read(playback::sdk::Reader&, T&, uint32_t recordedVersion);`
///     (called for every record so older layouts can be migrated; return `false` to reject an unsupported version).
/// If both `read` overloads exist, the 3-argument versioned overload is preferred. Writes always stamp the channel's `version()`.
template <class T>
struct Codec;

namespace detail {

template <class T>
concept CodecWrite = requires(Writer& w, T const& v) { Codec<T>::write(w, v); };

template <class T>
concept CodecRead = requires(Reader& r, T& v) {
    { Codec<T>::read(r, v) } -> std::convertible_to<bool>;
};

template <class T>
concept CodecVersionedRead = requires(Reader& r, T& v, uint32_t recordedVersion) {
    { Codec<T>::read(r, v, recordedVersion) } -> std::convertible_to<bool>;
};

template <class T>
using VersionedDecodeFn = std::function<bool(Reader&, T&, uint32_t)>;

template <class T>
inline VersionedDecodeFn<T> makeCodecDecode() {
    if constexpr (CodecVersionedRead<T>) {
        return [](Reader& r, T& out, uint32_t recordedVersion) {
            return static_cast<bool>(Codec<T>::read(r, out, recordedVersion));
        };
    } else {
        return [](Reader& r, T& out, uint32_t) { return static_cast<bool>(Codec<T>::read(r, out)); };
    }
}

} // namespace detail

/// Decoded mod-data record delivered by Playback during replay.
template <class T>
struct Record {
    /// 0-based Playback timeline tick (recorded tick, chunk start tick for chunk baselines,
    /// or last written tick for late-join state catch-up).
    int64_t tick = 0;
    /// Replay-level actor runtime ID, or `kGlobalActorId` (`0`) for world-global records.
    int64_t actorRuntimeId = 0;
    /// True when delivered during seek fast-forward or late-join state catch-up; skip one-shot effects.
    bool isCatchUp = false;
    /// True when delivered from a chunk boundary state baseline snapshot or late-join state catch-up.
    bool isBaseline = false;
    /// Producer schema version that encoded this record.
    uint32_t channelVersion = 0;
    /// Decoded payload value.
    T value{};
};

/// Result of `StateChannel<T>::sample()` / `sampleGlobal()` for smooth sub-tick interpolation.
/// `current` and `previous` point into the channel's internal store and remain valid until the next
/// record delivery, reset, `clearRecords()`, `unregister()`, or channel destruction.
template <class T>
struct Sample {
    /// Latest record for the queried actor with `record.tick <= floor(interpolatedTick)`.
    Record<T> const& current;
    /// Previous record strictly before `current.tick`, populated ONLY when
    /// `current.tick == floor(interpolatedTick) && !current.isBaseline`.
    /// `nullptr` otherwise, so held values across unchanged ticks and chunk baseline jumps are not falsely interpolated.
    Record<T> const* previous;
    /// Sub-tick fraction in `[0, 1)` within the single current tick `[floor(interpolatedTick), floor(interpolatedTick) + 1)`
    /// (NOT normalized across multi-tick gaps between `previous->tick` and `current.tick`).
    float alpha;
};

/// Registration status of a `StateChannel` or `EventChannel`.
enum class ChannelStatus : uint8_t {
    /// Playback library is not currently loaded, or the channel has not yet registered / was unregistered.
    NotLoaded,
    /// Playback is loaded, but does not expose a compatible `PLAYBACK_API_VERSION` table.
    Unsupported,
    /// Playback rejected `registerChannel()` (for example, invalid/overlong name or duplicate channel name).
    Rejected,
    /// Channel is actively registered with Playback.
    Registered,
};

namespace detail {

// Shared CRTP core for StateChannel and EventChannel: registration lifecycle, C ABI trampolines,
// payload encoding, decode/callback exception isolation, and diagnostics.
template <class Derived, class T, uint32_t Kind>
class ChannelCore : private ChannelBase {
public:
    using EncodeFn = std::function<void(Writer&, T const&)>;
    using DecodeFn = std::function<bool(Reader&, T&)>;
    using VersionedDecodeFn = std::function<bool(Reader&, T&, uint32_t)>;
    using ResetCallback = std::function<void()>;

    ChannelCore(ChannelCore const&) = delete;
    ChannelCore& operator=(ChannelCore const&) = delete;
    ChannelCore(ChannelCore&&) = delete;
    ChannelCore& operator=(ChannelCore&&) = delete;

protected:
    ChannelCore(
        std::string name,
        uint32_t version,
        EncodeFn encode,
        VersionedDecodeFn decode,
        bool versionedDecode,
        ResetCallback onReset
    ) noexcept(std::is_nothrow_move_constructible_v<std::string>)
        : ChannelBase(&ChannelCore::registerThunk)
        , encode_(std::move(encode))
        , name_(std::move(name))
        , version_(version)
        , decode_(std::move(decode))
        , versionedDecode_(versionedDecode)
        , onReset_(std::move(onReset)) {}

    ~ChannelCore() = default;

    static VersionedDecodeFn adaptDecode(DecodeFn decode) {
        if (!decode) {
            return {};
        }
        return [fn = std::move(decode)](Reader& r, T& out, uint32_t) { return fn(r, out); };
    }

    bool ensureRegistered() noexcept {
        if (status_ == ChannelStatus::Registered) {
            return true;
        }
        if (registering_) {
            return false;
        }
        uint64_t const gen = apiGeneration();
        if (status_ == ChannelStatus::Unsupported && attemptGeneration_ == gen) {
            return false;
        }
        auto const currentTime = now();
        if (lastAttempt_ && attemptGeneration_ == gen && (currentTime - *lastAttempt_) < std::chrono::seconds(1)) {
            return false;
        }
        lastAttempt_ = currentTime;
        attemptGeneration_ = gen;

        auto const resolved = resolveApi();
        if (resolved.presence == ApiPresence::NotLoaded) {
            status_ = ChannelStatus::NotLoaded;
            return false;
        }
        if (resolved.presence == ApiPresence::Unsupported || !resolved.api) {
            status_ = ChannelStatus::Unsupported;
            return false;
        }

        PlaybackChannelDesc desc{};
        desc.structSize = static_cast<uint32_t>(sizeof(PlaybackChannelDesc));
        desc.kind = Kind;
        desc.version = version_;
        desc.reserved0 = 0;
        desc.name = name_.c_str();
        desc.userData = this;
        desc.onRecord = &ChannelCore::recordTrampoline;
        desc.onReset = &ChannelCore::resetTrampoline;

        registering_ = true;
        uint32_t const handle = resolved.api->registerChannel(&desc);
        registering_ = false;

        if (handle == 0) {
            status_ = ChannelStatus::Rejected;
            return false;
        }

        api_ = resolved.api;
        handle_ = handle;
        status_ = ChannelStatus::Registered;
        return true;
    }

    void unregister() noexcept {
        if (handle_ != 0 && api_ && api_->unregisterChannel && canCallPlayback()) {
            api_->unregisterChannel(handle_);
        }
        handle_ = 0;
        api_ = nullptr;
        status_ = ChannelStatus::NotLoaded;
        lastAttempt_.reset();
        derived().onUnregistered();
    }

    void touch() const noexcept { const_cast<ChannelCore*>(this)->ensureRegistered(); }

    bool writePayload(int64_t actorRuntimeId, T const& value) {
        Writer writer;
        encode_(writer, value);
        if (!writer.ok() || writer.overflowed()) {
            return false;
        }
        auto const bytes = writer.view();
        if (bytes.size() > PLAYBACK_MOD_DATA_MAX_RECORD_SIZE) {
            return false;
        }
        return api_->writeRecord(
            handle_,
            actorRuntimeId,
            bytes.empty() ? nullptr : bytes.data(),
            static_cast<uint32_t>(bytes.size())
        );
    }

    void setOnReset(ResetCallback callback) { onReset_ = std::move(callback); }

    ChannelStatus status() const noexcept { return status_; }
    bool isRegistered() const noexcept { return status_ == ChannelStatus::Registered; }
    std::string const& name() const noexcept { return name_; }
    uint32_t version() const noexcept { return version_; }
    uint64_t resetCount() const noexcept { return resetCount_; }
    uint64_t decodeErrors() const noexcept { return decodeErrors_; }
    uint64_t callbackErrors() const noexcept { return callbackErrors_; }

    EncodeFn encode_;

private:
    Derived& derived() noexcept { return static_cast<Derived&>(*this); }
    Derived const& derived() const noexcept { return static_cast<Derived const&>(*this); }

    static bool registerThunk(ChannelBase& base) noexcept {
        return static_cast<ChannelCore&>(base).ensureRegistered();
    }

    static void recordTrampoline(void* userData, PlaybackRecord const* raw) noexcept {
        if (!userData) {
            return;
        }
        auto* self = static_cast<ChannelCore*>(userData);
        try {
            self->handleRecord(raw);
        } catch (...) {
            // Last-resort guard (e.g. OOM while storing a decoded record) so exceptions never unwind across C ABI.
            ++self->decodeErrors_;
        }
    }

    static void resetTrampoline(void* userData) noexcept {
        if (!userData) {
            return;
        }
        auto* self = static_cast<ChannelCore*>(userData);
        self->handleReset();
    }

    void handleRecord(PlaybackRecord const* raw) {
        if (!raw || raw->structSize < sizeof(PlaybackRecord)
            || (!versionedDecode_ && raw->channelVersion != version_)
            || (raw->size > 0 && !raw->data)
            || !decode_) {
            ++decodeErrors_;
            return;
        }

        if (derived().shouldSkipRecord(*raw)) {
            return;
        }

        Reader reader(raw->data, raw->size);
        T value{};
        bool decoded = false;
        try {
            decoded = decode_(reader, value, raw->channelVersion);
        } catch (...) {
            ++decodeErrors_;
            return;
        }
        if (!decoded || !reader.done()) {
            ++decodeErrors_;
            return;
        }

        Record<T> rec{
            raw->tick,
            raw->actorRuntimeId,
            (raw->flags & PLAYBACK_RECORD_CATCH_UP) != 0,
            (raw->flags & PLAYBACK_RECORD_BASELINE) != 0,
            raw->channelVersion,
            std::move(value),
        };

        Record<T> const* delivered = derived().storeRecord(rec);
        try {
            derived().invokeRecordCallback(*delivered);
        } catch (...) {
            ++callbackErrors_;
        }
    }

    void handleReset() noexcept {
        derived().onResetState();
        ++resetCount_;
        if (onReset_) {
            try {
                onReset_();
            } catch (...) {
                ++callbackErrors_;
            }
        }
    }

    std::string name_;
    uint32_t version_ = 0;
    VersionedDecodeFn decode_;
    bool versionedDecode_ = false;
    ResetCallback onReset_;

    PlaybackApiV1 const* api_ = nullptr;
    uint32_t handle_ = 0;
    ChannelStatus status_ = ChannelStatus::NotLoaded;
    bool registering_ = false;
    std::optional<Clock::time_point> lastAttempt_{};
    uint64_t attemptGeneration_ = 0;

    uint64_t resetCount_ = 0;
    uint64_t decodeErrors_ = 0;
    uint64_t callbackErrors_ = 0;
};

} // namespace detail

/// Configuration options for `StateChannel<T>`.
template <class T>
struct StateChannelOptions {
    /// Optional callback invoked on the client thread after each valid record is decoded and stored.
    std::function<void(Record<T> const&)> onRecord = nullptr;
    /// Optional callback invoked on the client thread after Playback resets replay state and local records are cleared.
    std::function<void()> onReset = nullptr;
};

/// Semantic state channel (`PLAYBACK_CHANNEL_STATE`).
/// Playback snapshots the latest payload per `(channel, actor)` at every replay chunk boundary and
/// synchronously delivers active state on late join.
/// Static-init safe: constructing a `StateChannel` never calls into Playback; registration happens lazily on
/// first use or via `registerPendingChannels()` on the client thread.
template <class T>
class StateChannel : private detail::ChannelCore<StateChannel<T>, T, PLAYBACK_CHANNEL_STATE> {
    using Core = detail::ChannelCore<StateChannel<T>, T, PLAYBACK_CHANNEL_STATE>;
    friend Core;

public:
    using Status = ChannelStatus;
    using EncodeFn = typename Core::EncodeFn;
    using DecodeFn = typename Core::DecodeFn;
    using VersionedDecodeFn = typename Core::VersionedDecodeFn;
    using RecordCallback = std::function<void(Record<T> const&)>;
    using ResetCallback = typename Core::ResetCallback;
    using Options = StateChannelOptions<T>;

    /// Constructs a state channel using `Codec<T>` for encoding and decoding.
    StateChannel(std::string name, uint32_t version, Options options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : Core(
              std::move(name),
              version,
              [](Writer& w, T const& v) { Codec<T>::write(w, v); },
              detail::makeCodecDecode<T>(),
              detail::CodecVersionedRead<T>,
              std::move(options.onReset)
          )
        , onRecord_(std::move(options.onRecord)) {}

    /// Constructs a state channel with explicit encoder and unversioned decoder (drops records whose
    /// `channelVersion != version`).
    template <class DecodeT>
        requires std::invocable<DecodeT&, Reader&, T&>
              && std::convertible_to<std::invoke_result_t<DecodeT&, Reader&, T&>, bool>
              && (!std::invocable<DecodeT&, Reader&, T&, uint32_t>)
    StateChannel(std::string name, uint32_t version, EncodeFn encode, DecodeT decode, Options options = {})
        : Core(
              std::move(name),
              version,
              std::move(encode),
              Core::adaptDecode(DecodeFn(std::move(decode))),
              false,
              std::move(options.onReset)
          )
        , onRecord_(std::move(options.onRecord)) {}

    /// Constructs a state channel with explicit encoder and versioned decoder (receives `recordedVersion` for
    /// schema migration).
    template <class DecodeT>
        requires std::invocable<DecodeT&, Reader&, T&, uint32_t>
              && std::convertible_to<std::invoke_result_t<DecodeT&, Reader&, T&, uint32_t>, bool>
    StateChannel(std::string name, uint32_t version, EncodeFn encode, DecodeT decode, Options options = {})
        : Core(
              std::move(name),
              version,
              std::move(encode),
              VersionedDecodeFn(std::move(decode)),
              true,
              std::move(options.onReset)
          )
        , onRecord_(std::move(options.onRecord)) {}

    ~StateChannel() { unregister(); }

    StateChannel(StateChannel const&) = delete;
    StateChannel& operator=(StateChannel const&) = delete;
    StateChannel(StateChannel&&) = delete;
    StateChannel& operator=(StateChannel&&) = delete;

    /// Ensures this channel is registered with Playback (client thread only).
    /// Failed or not-loaded attempts are throttled to at most once per second.
    /// If registered during an active replay, Playback synchronously delivers late-join baselines before returning.
    bool ensureRegistered() noexcept { return Core::ensureRegistered(); }

    /// Unregisters from Playback (safely skipped during process shutdown or if Playback already unloaded)
    /// and clears all locally stored records and write-deduplication cache.
    void unregister() noexcept { Core::unregister(); }

    /// Encodes and appends a state record for `actorRuntimeId` on the current recorded tick (client thread only).
    /// Returns false if not actively recording, recording is paused, channel is unregistered, or encoding fails.
    bool write(int64_t actorRuntimeId, T const& value) {
        if (!ensureRegistered() || !this->encode_) {
            return false;
        }
        auto const current = state();
        if (!current || !current->isRecording() || current->isRecordingPaused()) {
            if (!current || !current->isRecording()) {
                resetWriteCache();
            }
            return false;
        }
        bool const written = this->writePayload(actorRuntimeId, value);
        if (written) {
            if constexpr (std::equality_comparable<T>) {
                writeCache_[actorRuntimeId] = value;
                lastWriteTick_ = current->currentTick;
            }
        }
        return written;
    }

    /// Encodes and appends a world-global state record (`kGlobalActorId`) on the current recorded tick.
    bool write(T const& value) { return write(kGlobalActorId, value); }

    /// Writes `value` for `actorRuntimeId` only if it differs from the last written value for that actor during
    /// the current recording session (client thread only).
    /// Returns `false` either when the unchanged value was skipped OR when not recording, paused, or encoding fails.
    /// Call on every client tick so stopping or restarting recording automatically clears the deduplication cache.
    bool writeIfChanged(int64_t actorRuntimeId, T const& value)
        requires std::equality_comparable<T>
    {
        if (!ensureRegistered() || !this->encode_) {
            return false;
        }
        auto const current = state();
        if (!current || !current->isRecording()) {
            resetWriteCache();
            return false;
        }
        if (current->isRecordingPaused()) {
            return false;
        }
        if (lastWriteTick_ && current->currentTick < *lastWriteTick_) {
            resetWriteCache();
        }
        if (auto const it = writeCache_.find(actorRuntimeId); it != writeCache_.end() && it->second == value) {
            return false;
        }
        bool const written = this->writePayload(actorRuntimeId, value);
        if (written) {
            writeCache_[actorRuntimeId] = value;
            lastWriteTick_ = current->currentTick;
        }
        return written;
    }

    /// Writes a world-global state record (`kGlobalActorId`) only if it differs from the last written global value.
    bool writeIfChanged(T const& value)
        requires std::equality_comparable<T>
    {
        return writeIfChanged(kGlobalActorId, value);
    }

    /// Clears the `writeIfChanged()` deduplication cache so the next write is always emitted.
    void resetWriteCache() noexcept {
        if constexpr (std::equality_comparable<T>) {
            writeCache_.clear();
            lastWriteTick_.reset();
        }
    }

    /// Replaces the callback invoked after each decoded record is stored.
    void setOnRecord(RecordCallback callback) { onRecord_ = std::move(callback); }
    /// Replaces the callback invoked after Playback resets replay state and clears local records.
    void setOnReset(ResetCallback callback) { Core::setOnReset(std::move(callback)); }

    /// Clears all locally buffered replay records without unregistering the channel.
    void clearRecords() noexcept { store_.clear(); }

    /// Returns true if at least one record is stored for any actor (including `kGlobalActorId`).
    bool hasAnyRecords() const noexcept {
        this->touch();
        for (auto const& [actorId, records] : store_) {
            (void)actorId;
            if (!records.empty()) {
                return true;
            }
        }
        return false;
    }

    /// Returns true if at least one record is stored for `actorRuntimeId`.
    bool hasRecords(int64_t actorRuntimeId) const noexcept {
        this->touch();
        auto const it = store_.find(actorRuntimeId);
        return it != store_.end() && !it->second.empty();
    }

    /// Returns a copy of the most recently stored record for `actorRuntimeId`, or `std::nullopt` if none exist.
    std::optional<Record<T>> latest(int64_t actorRuntimeId) const {
        this->touch();
        auto const it = store_.find(actorRuntimeId);
        if (it == store_.end() || it->second.empty()) {
            return std::nullopt;
        }
        return it->second.back();
    }

    /// Returns a copy of the most recently stored world-global record (`kGlobalActorId`).
    std::optional<Record<T>> latestGlobal() const { return latest(kGlobalActorId); }

    /// Returns a copy of the latest record for `actorRuntimeId` with `record.tick <= tick`, or `std::nullopt`.
    std::optional<Record<T>> latestAt(int64_t actorRuntimeId, int64_t tick) const {
        this->touch();
        auto const it = store_.find(actorRuntimeId);
        if (it == store_.end()) {
            return std::nullopt;
        }
        auto const& records = it->second;
        auto const at = std::upper_bound(
            records.begin(),
            records.end(),
            tick,
            [](int64_t t, Record<T> const& r) noexcept { return t < r.tick; }
        );
        if (at == records.begin()) {
            return std::nullopt;
        }
        return *std::prev(at);
    }

    /// Returns a copy of the latest world-global record (`kGlobalActorId`) with `record.tick <= tick`.
    std::optional<Record<T>> latestGlobalAt(int64_t tick) const { return latestAt(kGlobalActorId, tick); }

    /// Samples records for `actorRuntimeId` around `interpolatedTick` (e.g. `state->interpolatedTick()`) for
    /// smooth sub-tick blending. See `Sample<T>` for `current`, `previous`, and `alpha` semantics.
    std::optional<Sample<T>> sample(int64_t actorRuntimeId, double interpolatedTick) const {
        this->touch();
        auto const it = store_.find(actorRuntimeId);
        if (it == store_.end() || !(interpolatedTick >= 0.0)) {
            return std::nullopt;
        }
        double const whole = (std::min)(std::floor(interpolatedTick), 9.0e18);
        auto const tick = static_cast<int64_t>(whole);
        auto const& records = it->second;
        auto const byTick = [](int64_t value, Record<T> const& r) noexcept { return value < r.tick; };
        auto const at = std::upper_bound(records.begin(), records.end(), tick, byTick);
        if (at == records.begin()) {
            return std::nullopt;
        }
        auto const current = std::prev(at);
        Record<T> const* previous = nullptr;
        if (current->tick == tick && !current->isBaseline) {
            auto const before = std::upper_bound(records.begin(), current, tick - 1, byTick);
            previous = before != records.begin() ? &*std::prev(before) : nullptr;
        }
        float const alpha = (std::min)(static_cast<float>(interpolatedTick - whole), std::nextafter(1.0f, 0.0f));
        return Sample<T>{*current, previous, alpha};
    }

    /// Samples world-global records (`kGlobalActorId`) around `interpolatedTick`.
    std::optional<Sample<T>> sampleGlobal(double interpolatedTick) const {
        return sample(kGlobalActorId, interpolatedTick);
    }

    /// Returns a copy of all stored records for `actorRuntimeId` in the closed tick interval `[fromTick, toTick]`.
    std::vector<Record<T>> range(int64_t actorRuntimeId, int64_t fromTick, int64_t toTick) const {
        this->touch();
        auto const it = store_.find(actorRuntimeId);
        if (it == store_.end() || fromTick > toTick) {
            return {};
        }
        auto const& records = it->second;
        auto const first = std::lower_bound(
            records.begin(),
            records.end(),
            fromTick,
            [](Record<T> const& r, int64_t t) noexcept { return r.tick < t; }
        );
        auto const last = std::upper_bound(
            first,
            records.end(),
            toTick,
            [](int64_t t, Record<T> const& r) noexcept { return t < r.tick; }
        );
        return {first, last};
    }

    /// Current channel registration status.
    ChannelStatus status() const noexcept { return Core::status(); }
    /// True when `status() == ChannelStatus::Registered`.
    bool isRegistered() const noexcept { return Core::isRegistered(); }
    /// Registered UTF-8 channel name.
    std::string const& name() const noexcept { return Core::name(); }
    /// Producer schema version stamped on written records.
    uint32_t version() const noexcept { return Core::version(); }
    /// Number of replay reset notifications received.
    uint64_t resetCount() const noexcept { return Core::resetCount(); }
    /// Count of malformed records, version mismatches, failed/throwing decodes, or records with unread trailing bytes.
    uint64_t decodeErrors() const noexcept { return Core::decodeErrors(); }
    /// Count of uncaught exceptions thrown by user `onRecord` or `onReset` callbacks (caught before the C ABI boundary).
    uint64_t callbackErrors() const noexcept { return Core::callbackErrors(); }

private:
    bool shouldSkipRecord(PlaybackRecord const&) const noexcept { return false; }

    Record<T> const* storeRecord(Record<T>& rec) {
        auto& records = store_[rec.actorRuntimeId];
        if (rec.isBaseline) {
            // Baseline snapshot seeds/resets this actor's timeline cleanly.
            records.clear();
            records.push_back(std::move(rec));
            return &records.back();
        }
        if (records.empty() || rec.tick >= records.back().tick) {
            records.push_back(std::move(rec));
            return &records.back();
        }
        auto const at = std::upper_bound(
            records.begin(),
            records.end(),
            rec.tick,
            [](int64_t t, Record<T> const& existing) noexcept { return t < existing.tick; }
        );
        auto const inserted = records.insert(at, std::move(rec));
        return &(*inserted);
    }

    void invokeRecordCallback(Record<T> const& record) {
        if (onRecord_) {
            onRecord_(record);
        }
    }

    void onResetState() noexcept {
        store_.clear();
        resetWriteCache();
    }

    void onUnregistered() noexcept {
        store_.clear();
        resetWriteCache();
    }

    RecordCallback onRecord_;
    std::unordered_map<int64_t, std::vector<Record<T>>> store_{};
    std::conditional_t<std::equality_comparable<T>, std::unordered_map<int64_t, T>, detail::EmptyCache> writeCache_{};
    std::optional<int64_t> lastWriteTick_{};
};

/// Configuration options for `EventChannel<T>`.
template <class T>
struct EventChannelOptions {
    /// Optional callback invoked on the client thread for each delivered event record.
    std::function<void(Record<T> const&)> onEvent = nullptr;
    /// Optional callback invoked on the client thread after Playback resets replay state and clears retained history.
    std::function<void()> onReset = nullptr;
    /// When false (default), records flagged with `PLAYBACK_RECORD_CATCH_UP` are silently dropped so seeks do not
    /// spam one-shot effects.
    bool deliverCatchUp = false;
    /// When false (default), decoded events are not stored in memory (`history()` returns empty).
    bool retainHistory = false;
};

/// Semantic event channel (`PLAYBACK_CHANNEL_EVENT`) for one-shot edge-triggered events
/// (sounds, particles, flashes, impulses). Never snapshotted at chunk boundaries and not replayed on late join.
/// Static-init safe: constructing an `EventChannel` never calls into Playback; call `registerPendingChannels()`
/// or `ensureRegistered()` on the client thread for callback-only channels.
template <class T>
class EventChannel : private detail::ChannelCore<EventChannel<T>, T, PLAYBACK_CHANNEL_EVENT> {
    using Core = detail::ChannelCore<EventChannel<T>, T, PLAYBACK_CHANNEL_EVENT>;
    friend Core;

public:
    using Status = ChannelStatus;
    using EncodeFn = typename Core::EncodeFn;
    using DecodeFn = typename Core::DecodeFn;
    using VersionedDecodeFn = typename Core::VersionedDecodeFn;
    using EventCallback = std::function<void(Record<T> const&)>;
    using ResetCallback = typename Core::ResetCallback;
    using Options = EventChannelOptions<T>;

    /// Constructs an event channel using `Codec<T>` for encoding and decoding.
    EventChannel(std::string name, uint32_t version, Options options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : Core(
              std::move(name),
              version,
              [](Writer& w, T const& v) { Codec<T>::write(w, v); },
              detail::makeCodecDecode<T>(),
              detail::CodecVersionedRead<T>,
              std::move(options.onReset)
          )
        , onEvent_(std::move(options.onEvent))
        , deliverCatchUp_(options.deliverCatchUp)
        , retainHistory_(options.retainHistory) {}

    /// Constructs an event channel with explicit encoder and unversioned decoder (drops records whose
    /// `channelVersion != version`).
    template <class DecodeT>
        requires std::invocable<DecodeT&, Reader&, T&>
              && std::convertible_to<std::invoke_result_t<DecodeT&, Reader&, T&>, bool>
              && (!std::invocable<DecodeT&, Reader&, T&, uint32_t>)
    EventChannel(std::string name, uint32_t version, EncodeFn encode, DecodeT decode, Options options = {})
        : Core(
              std::move(name),
              version,
              std::move(encode),
              Core::adaptDecode(DecodeFn(std::move(decode))),
              false,
              std::move(options.onReset)
          )
        , onEvent_(std::move(options.onEvent))
        , deliverCatchUp_(options.deliverCatchUp)
        , retainHistory_(options.retainHistory) {}

    /// Constructs an event channel with explicit encoder and versioned decoder (receives `recordedVersion` for
    /// schema migration).
    template <class DecodeT>
        requires std::invocable<DecodeT&, Reader&, T&, uint32_t>
              && std::convertible_to<std::invoke_result_t<DecodeT&, Reader&, T&, uint32_t>, bool>
    EventChannel(std::string name, uint32_t version, EncodeFn encode, DecodeT decode, Options options = {})
        : Core(
              std::move(name),
              version,
              std::move(encode),
              VersionedDecodeFn(std::move(decode)),
              true,
              std::move(options.onReset)
          )
        , onEvent_(std::move(options.onEvent))
        , deliverCatchUp_(options.deliverCatchUp)
        , retainHistory_(options.retainHistory) {}

    ~EventChannel() { unregister(); }

    EventChannel(EventChannel const&) = delete;
    EventChannel& operator=(EventChannel const&) = delete;
    EventChannel(EventChannel&&) = delete;
    EventChannel& operator=(EventChannel&&) = delete;

    /// Ensures this channel is registered with Playback (client thread only).
    /// Failed or not-loaded attempts are throttled to at most once per second.
    bool ensureRegistered() noexcept { return Core::ensureRegistered(); }

    /// Unregisters from Playback (safely skipped during process shutdown or if Playback already unloaded)
    /// and clears retained event history.
    void unregister() noexcept { Core::unregister(); }

    /// Encodes and appends an event record for `actorRuntimeId` on the current recorded tick (client thread only).
    /// Returns false if not actively recording, recording is paused, channel is unregistered, or encoding fails.
    bool write(int64_t actorRuntimeId, T const& value) {
        if (!ensureRegistered() || !this->encode_) {
            return false;
        }
        auto const current = state();
        if (!current || !current->isRecording() || current->isRecordingPaused()) {
            return false;
        }
        return this->writePayload(actorRuntimeId, value);
    }

    /// Encodes and appends a world-global event record (`kGlobalActorId`) on the current recorded tick.
    bool write(T const& value) { return write(kGlobalActorId, value); }

    /// Replaces the callback invoked for each delivered event record.
    void setOnEvent(EventCallback callback) { onEvent_ = std::move(callback); }
    /// Replaces the callback invoked after Playback resets replay state and clears retained history.
    void setOnReset(ResetCallback callback) { Core::setOnReset(std::move(callback)); }

    /// Enables or disables delivery of records flagged with `PLAYBACK_RECORD_CATCH_UP`.
    void setDeliverCatchUp(bool enabled) noexcept { deliverCatchUp_ = enabled; }
    /// True if catch-up event records are decoded and delivered.
    bool deliverCatchUp() const noexcept { return deliverCatchUp_; }

    /// Enables or disables in-memory retention of delivered events for `history()` queries.
    void setRetainHistory(bool enabled) noexcept { retainHistory_ = enabled; }
    /// True if delivered events are buffered in memory.
    bool retainHistory() const noexcept { return retainHistory_; }

    /// Clears all retained event history without unregistering the channel.
    void clearHistory() noexcept { history_.clear(); }

    /// Returns true if any retained event history exists for any actor (including `kGlobalActorId`).
    bool hasAnyHistory() const noexcept {
        this->touch();
        for (auto const& [actorId, records] : history_) {
            (void)actorId;
            if (!records.empty()) {
                return true;
            }
        }
        return false;
    }

    /// Returns true if any retained event history exists for `actorRuntimeId`.
    bool hasHistory(int64_t actorRuntimeId) const noexcept {
        this->touch();
        auto const it = history_.find(actorRuntimeId);
        return it != history_.end() && !it->second.empty();
    }

    /// Returns a copy of retained event records for `actorRuntimeId` in tick order.
    /// Always empty when `retainHistory()` is false.
    std::vector<Record<T>> history(int64_t actorRuntimeId) const {
        this->touch();
        auto const it = history_.find(actorRuntimeId);
        if (it == history_.end()) {
            return {};
        }
        return it->second;
    }

    /// Returns a copy of retained world-global event records (`kGlobalActorId`).
    std::vector<Record<T>> globalHistory() const { return history(kGlobalActorId); }

    /// Current channel registration status.
    ChannelStatus status() const noexcept { return Core::status(); }
    /// True when `status() == ChannelStatus::Registered`.
    bool isRegistered() const noexcept { return Core::isRegistered(); }
    /// Registered UTF-8 channel name.
    std::string const& name() const noexcept { return Core::name(); }
    /// Producer schema version stamped on written records.
    uint32_t version() const noexcept { return Core::version(); }
    /// Number of replay reset notifications received.
    uint64_t resetCount() const noexcept { return Core::resetCount(); }
    /// Count of malformed records, version mismatches, failed/throwing decodes, or records with unread trailing bytes.
    uint64_t decodeErrors() const noexcept { return Core::decodeErrors(); }
    /// Count of uncaught exceptions thrown by user `onEvent` or `onReset` callbacks (caught before the C ABI boundary).
    uint64_t callbackErrors() const noexcept { return Core::callbackErrors(); }

private:
    bool shouldSkipRecord(PlaybackRecord const& raw) const noexcept {
        bool const isCatchUp = (raw.flags & PLAYBACK_RECORD_CATCH_UP) != 0;
        return isCatchUp && !deliverCatchUp_;
    }

    Record<T> const* storeRecord(Record<T>& rec) {
        if (!retainHistory_) {
            return &rec;
        }
        auto& records = history_[rec.actorRuntimeId];
        if (records.empty() || rec.tick >= records.back().tick) {
            records.push_back(std::move(rec));
            return &records.back();
        }
        auto const at = std::upper_bound(
            records.begin(),
            records.end(),
            rec.tick,
            [](int64_t t, Record<T> const& existing) noexcept { return t < existing.tick; }
        );
        auto const inserted = records.insert(at, std::move(rec));
        return &(*inserted);
    }

    void invokeRecordCallback(Record<T> const& record) {
        if (onEvent_) {
            onEvent_(record);
        }
    }

    void onResetState() noexcept { history_.clear(); }
    void onUnregistered() noexcept { history_.clear(); }

    EventCallback onEvent_;
    bool deliverCatchUp_ = false;
    bool retainHistory_ = false;
    std::unordered_map<int64_t, std::vector<Record<T>>> history_{};
};

} // namespace playback::sdk

#endif // PLAYBACK_SDK_HPP
