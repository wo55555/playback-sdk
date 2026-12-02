#pragma once
#ifndef PLAYBACK_SDK_HPP
#define PLAYBACK_SDK_HPP

#include "abi.h"

#include <algorithm>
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
// State queries (available(), state(), isRecording(), isReplaying(), isCatchingUp()) are thread-safe once
// Playback is resolved; channel registration, writing, and callbacks run on the Minecraft client thread.
namespace playback::sdk {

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

inline PlaybackApiV1 const*& apiOverrideSlot() noexcept {
    static PlaybackApiV1 const* slot = nullptr;
    return slot;
}

inline uint64_t& apiGenerationSlot() noexcept {
    static uint64_t generation = 0;
    return generation;
}

// Bumped whenever the override changes so channels retry registration immediately.
inline uint64_t apiGeneration() noexcept {
    return apiGenerationSlot();
}

// Replaces playback library lookup for in-process testing; pass nullptr to restore default resolution.
inline void setApiOverride(PlaybackApiV1 const* api) noexcept {
    apiOverrideSlot() = api;
    ++apiGenerationSlot();
}

inline PlaybackApiV1 const* apiOverride() noexcept {
    return apiOverrideSlot();
}

inline ResolvedApi resolveApi() noexcept {
    if (PlaybackApiV1 const* ov = apiOverrideSlot()) {
        if (ov->structSize == 0 && ov->apiVersion == 0 && !ov->getState && !ov->registerChannel
            && !ov->unregisterChannel && !ov->writeRecord) {
            return {};
        }
        if (isValidApiV1(ov)) {
            return {ApiPresence::Ready, ov};
        }
        return {ApiPresence::Unsupported, nullptr};
    }

    static bool resolved = false;
    static ResolvedApi cached{};
    if (resolved) {
        return cached;
    }

    using AcquireFn = PlaybackApiV1 const* (*)(uint32_t);

#if defined(_WIN32)
    HMODULE const mod = ::GetModuleHandleW(L"playback.dll");
    if (!mod) {
        return {};
    }
    auto const acquire = reinterpret_cast<AcquireFn>(::GetProcAddress(mod, "playback_acquire_api"));
    PlaybackApiV1 const* const api = acquire ? acquire(PLAYBACK_API_VERSION) : nullptr;
    cached = isValidApiV1(api) ? ResolvedApi{ApiPresence::Ready, api} : ResolvedApi{ApiPresence::Unsupported, nullptr};
    resolved = true;
    return cached;
#elif defined(__ANDROID__) || defined(__linux__)
    void* const handle = ::dlopen("libplayback.so", RTLD_NOLOAD | RTLD_LAZY);
    if (!handle) {
        return {};
    }
    auto const acquire = reinterpret_cast<AcquireFn>(::dlsym(handle, "playback_acquire_api"));
    PlaybackApiV1 const* const api = acquire ? acquire(PLAYBACK_API_VERSION) : nullptr;
    ::dlclose(handle);
    cached = isValidApiV1(api) ? ResolvedApi{ApiPresence::Ready, api} : ResolvedApi{ApiPresence::Unsupported, nullptr};
    resolved = true;
    return cached;
#else
    return {};
#endif
}

using Clock = std::chrono::steady_clock;
using ClockFn = Clock::time_point (*)() noexcept;

inline ClockFn& clockOverrideSlot() noexcept {
    static ClockFn slot = nullptr;
    return slot;
}

inline void setClockOverride(ClockFn fn) noexcept {
    clockOverrideSlot() = fn;
}

inline Clock::time_point now() noexcept {
    if (auto const fn = clockOverrideSlot()) {
        return fn();
    }
    return Clock::now();
}

// Checks made before calling into Playback from a destructor; overridable for in-process testing.
struct RuntimeHooks {
    bool (*shutdownInProgress)() noexcept = nullptr;
    bool (*playbackLoaded)() noexcept = nullptr;
};

inline RuntimeHooks const*& runtimeHooksSlot() noexcept {
    static RuntimeHooks const* slot = nullptr;
    return slot;
}

inline void setRuntimeHooksOverride(RuntimeHooks const* hooks) noexcept {
    runtimeHooksSlot() = hooks;
}

inline RuntimeHooks const* runtimeHooksOverride() noexcept {
    return runtimeHooksSlot();
}

// True while the process exits (DLL_PROCESS_DETACH from ExitProcess), as opposed to a dynamic unload.
inline bool processShuttingDown() noexcept {
    if (auto const* hooks = runtimeHooksSlot(); hooks && hooks->shutdownInProgress) {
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
    if (auto const* hooks = runtimeHooksSlot(); hooks && hooks->playbackLoaded) {
        return hooks->playbackLoaded();
    }
    if (apiOverrideSlot()) {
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

// Intrusive list of every live channel in this module so state() can register them lazily.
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

enum class CameraMode : uint32_t {
    None = PLAYBACK_CAMERA_NONE,
    Freecam = PLAYBACK_CAMERA_FREECAM,
    FirstPerson = PLAYBACK_CAMERA_FIRST_PERSON,
    ThirdPerson = PLAYBACK_CAMERA_THIRD_PERSON,
};

struct State {
    uint32_t apiVersion = 0;
    uint32_t flags = 0;
    CameraMode cameraMode = CameraMode::None;
    int32_t playheadTick = 0;
    int32_t totalTicks = 0;
    float replaySpeed = 0.0f;
    float tickAlpha = 0.0f;
    double replayTimeSeconds = 0.0;
    int64_t worldTick = 0;
    int64_t followedActorRuntimeId = 0;
    int64_t recordedPlayerRuntimeId = 0;
    uint64_t seekGeneration = 0;

    bool isRecording() const noexcept { return (flags & PLAYBACK_STATE_RECORDING) != 0; }
    bool isRecordingPaused() const noexcept { return (flags & PLAYBACK_STATE_RECORDING_PAUSED) != 0; }
    bool isReplayActive() const noexcept { return (flags & PLAYBACK_STATE_REPLAY_ACTIVE) != 0; }
    bool isReplayPaused() const noexcept { return (flags & PLAYBACK_STATE_REPLAY_PAUSED) != 0; }
    bool isExporting() const noexcept { return (flags & PLAYBACK_STATE_EXPORTING) != 0; }
    bool isPreviewing() const noexcept { return (flags & PLAYBACK_STATE_PREVIEWING) != 0; }
    bool shouldShowModHud() const noexcept { return (flags & PLAYBACK_STATE_SHOW_MOD_HUD) != 0; }
    bool isHideHudActive() const noexcept { return (flags & PLAYBACK_STATE_HIDE_HUD_ACTIVE) != 0; }
    bool hasTickAlpha() const noexcept { return (flags & PLAYBACK_STATE_HAS_TICK_ALPHA) != 0; }
    bool isCatchingUp() const noexcept { return (flags & PLAYBACK_STATE_CATCHING_UP) != 0; }

    bool isFreecam() const noexcept { return cameraMode == CameraMode::Freecam; }
    bool isFirstPerson() const noexcept { return cameraMode == CameraMode::FirstPerson; }
    bool isThirdPerson() const noexcept { return cameraMode == CameraMode::ThirdPerson; }

    double interpolatedWorldTick(float fallbackAlpha = 0.0f) const noexcept {
        float const rawAlpha = hasTickAlpha() ? tickAlpha : fallbackAlpha;
        double const alpha = std::isnan(rawAlpha) ? 0.0 : static_cast<double>(std::clamp(rawAlpha, 0.0f, 1.0f));
        return static_cast<double>(worldTick) + alpha;
    }
};

inline bool available() noexcept {
    auto const resolved = detail::resolveApi();
    return resolved.presence == detail::ApiPresence::Ready && resolved.api != nullptr;
}

// Queries Playback state and lazily registers any pending channels (rate-limited).
// Returns std::nullopt when Playback is not loaded or unsupported.
inline std::optional<State> state() noexcept {
    detail::registerPendingChannels();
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
    if (hasField(offsetof(PlaybackState, worldTick) + sizeof(raw.worldTick))) {
        s.worldTick = raw.worldTick;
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

inline bool isRecording() noexcept {
    auto const s = state();
    return s && s->isRecording();
}

inline bool isReplaying() noexcept {
    auto const s = state();
    return s && s->isReplayActive();
}

inline bool isCatchingUp() noexcept {
    auto const s = state();
    return s && s->isCatchingUp();
}

// Little-endian binary writer with 256-byte small-buffer optimization (zero heap allocation <= 256 bytes).
class Writer {
public:
    static constexpr size_t kInlineCapacity = 256;
    static constexpr size_t kMaxSize = PLAYBACK_MOD_DATA_MAX_RECORD_SIZE;

    Writer() noexcept = default;

    void boolean(bool v) { u8(v ? uint8_t{1} : uint8_t{0}); }
    void u8(uint8_t v) { putUnsigned(v); }
    void u16(uint16_t v) { putUnsigned(v); }
    void u32(uint32_t v) { putUnsigned(v); }
    void u64(uint64_t v) { putUnsigned(v); }
    void i8(int8_t v) { putUnsigned(static_cast<uint8_t>(v)); }
    void i16(int16_t v) { putUnsigned(static_cast<uint16_t>(v)); }
    void i32(int32_t v) { putUnsigned(static_cast<uint32_t>(v)); }
    void i64(int64_t v) { putUnsigned(static_cast<uint64_t>(v)); }
    void f32(float v) { putUnsigned(std::bit_cast<uint32_t>(v)); }
    void f64(double v) { putUnsigned(std::bit_cast<uint64_t>(v)); }

    // Unsigned LEB128 encoding (1..10 bytes).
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

    // ZigZag + LEB128 encoding for signed 64-bit integers.
    void varint(int64_t v) {
        uint64_t const signMask = v < 0 ? ~uint64_t{0} : uint64_t{0};
        uint64_t const zigzag = (static_cast<uint64_t>(v) << 1) ^ signMask;
        varuint(zigzag);
    }

    // Length-prefixed byte array (varuint length followed by raw bytes).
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

    void bytes(void const* dataPtr, size_t len) {
        if (len > 0 && !dataPtr) {
            ok_ = false;
            return;
        }
        bytes(std::span<uint8_t const>(static_cast<uint8_t const*>(dataPtr), len));
    }

    // Length-prefixed UTF-8 string (varuint byte length followed by characters).
    void string(std::string_view text) {
        if (!ok_) {
            return;
        }
        varuint(static_cast<uint64_t>(text.size()));
        if (!text.empty()) {
            appendRaw(reinterpret_cast<uint8_t const*>(text.data()), text.size());
        }
    }

    uint8_t const* data() const noexcept { return usingHeap_ ? heapBuf_.data() : inlineBuf_; }
    size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    std::span<uint8_t const> view() const noexcept { return {data(), size_}; }
    bool ok() const noexcept { return ok_; }
    bool overflowed() const noexcept { return overflowed_; }
    bool usingHeap() const noexcept { return usingHeap_; }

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

// Bounds-checked little-endian binary reader with sticky ok() flag.
class Reader {
public:
    Reader(uint8_t const* data, size_t size) noexcept
        : data_(data)
        , size_(size)
        , ok_(size == 0 || data != nullptr) {}

    explicit Reader(std::span<uint8_t const> payload) noexcept
        : Reader(payload.data(), payload.size()) {}

    bool boolean() noexcept {
        uint8_t const b = u8();
        if (!ok_ || b > 1u) {
            ok_ = false;
            return false;
        }
        return b != 0;
    }

    uint8_t u8() noexcept { return getUnsigned<uint8_t>(); }
    uint16_t u16() noexcept { return getUnsigned<uint16_t>(); }
    uint32_t u32() noexcept { return getUnsigned<uint32_t>(); }
    uint64_t u64() noexcept { return getUnsigned<uint64_t>(); }
    int8_t i8() noexcept { return static_cast<int8_t>(getUnsigned<uint8_t>()); }
    int16_t i16() noexcept { return static_cast<int16_t>(getUnsigned<uint16_t>()); }
    int32_t i32() noexcept { return static_cast<int32_t>(getUnsigned<uint32_t>()); }
    int64_t i64() noexcept { return static_cast<int64_t>(getUnsigned<uint64_t>()); }

    float f32() noexcept {
        uint32_t const bits = getUnsigned<uint32_t>();
        return ok_ ? std::bit_cast<float>(bits) : 0.0f;
    }

    double f64() noexcept {
        uint64_t const bits = getUnsigned<uint64_t>();
        return ok_ ? std::bit_cast<double>(bits) : 0.0;
    }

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

    int64_t varint() noexcept {
        uint64_t const u = varuint();
        if (!ok_) {
            return 0;
        }
        uint64_t const decoded = (u >> 1) ^ (~(u & 1u) + 1u);
        return static_cast<int64_t>(decoded);
    }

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

    std::vector<uint8_t> bytes() {
        auto const view = bytesView();
        if (!ok_) {
            return {};
        }
        return std::vector<uint8_t>(view.begin(), view.end());
    }

    std::string_view stringView() noexcept {
        auto const view = bytesView();
        if (!ok_) {
            return {};
        }
        return std::string_view(reinterpret_cast<char const*>(view.data()), view.size());
    }

    std::string string() {
        auto const sv = stringView();
        if (!ok_) {
            return {};
        }
        return std::string(sv);
    }

    bool skip(size_t n) noexcept {
        if (!ok_ || n > size_ - pos_) {
            ok_ = false;
            return false;
        }
        pos_ += n;
        return true;
    }

    void fail() noexcept { ok_ = false; }

    bool ok() const noexcept { return ok_; }
    bool eof() const noexcept { return pos_ == size_; }
    bool done() const noexcept { return ok_ && pos_ == size_; }
    size_t remaining() const noexcept { return size_ - pos_; }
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

// Primary serialization hook: specialize Codec<T> with:
//   static void write(playback::sdk::Writer&, T const&);
//   static bool read(playback::sdk::Reader&, T&);
//     only records whose version equals the channel's version are decoded; others are dropped.
//   or static bool read(playback::sdk::Reader&, T&, uint32_t recordedVersion);
//     called for every record so older layouts can be migrated; return false to reject a version.
// If both reads exist, the versioned one is used. Writes always use the channel's version.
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

template <class T>
struct Record {
    int64_t tick = 0;
    int64_t actor = 0;
    bool catchUp = false;
    bool baseline = false;
    uint32_t version = 0;
    T value{};
};

// StateChannel::sample result. current and previous point into the channel's store and remain valid until
// the next record delivery, reset, clearStore(), unregister(), or destruction.
template <class T>
struct Sample {
    Record<T> const& current;
    Record<T> const* previous;
    float alpha;
};

enum class ChannelStatus : uint8_t {
    NotLoaded,
    Unsupported,
    Rejected,
    Registered,
};

template <class T>
struct StateChannelCallbacks {
    std::function<void(Record<T> const&)> onRecord = nullptr;
    std::function<void()> onReset = nullptr;
};

// Semantic state channel (PLAYBACK_CHANNEL_STATE).
// Playback snapshots the latest payload per actor at chunk boundaries and replays active state on late join.
// Static-init safe: constructor never calls Playback; registration happens lazily on first use.
template <class T>
class StateChannel : private detail::ChannelBase {
public:
    using Status = ChannelStatus;
    using EncodeFn = std::function<void(Writer&, T const&)>;
    using DecodeFn = std::function<bool(Reader&, T&)>;
    using VersionedDecodeFn = std::function<bool(Reader&, T&, uint32_t)>;
    using RecordCallback = std::function<void(Record<T> const&)>;
    using ResetCallback = std::function<void()>;
    using Callbacks = StateChannelCallbacks<T>;

    StateChannel(std::string name, uint32_t version, Callbacks callbacks = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : ChannelBase(&StateChannel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_([](Writer& w, T const& v) { Codec<T>::write(w, v); })
        , decode_(detail::makeCodecDecode<T>())
        , versionedDecode_(detail::CodecVersionedRead<T>)
        , onRecord_(std::move(callbacks.onRecord))
        , onReset_(std::move(callbacks.onReset)) {}

    template <class DecodeT>
        requires std::invocable<DecodeT&, Reader&, T&>
              && std::convertible_to<std::invoke_result_t<DecodeT&, Reader&, T&>, bool>
              && (!std::invocable<DecodeT&, Reader&, T&, uint32_t>)
    StateChannel(std::string name, uint32_t version, EncodeFn encode, DecodeT decode, Callbacks callbacks = {})
        : ChannelBase(&StateChannel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_(std::move(encode))
        , decode_(adaptDecode(DecodeFn(std::move(decode))))
        , versionedDecode_(false)
        , onRecord_(std::move(callbacks.onRecord))
        , onReset_(std::move(callbacks.onReset)) {}

    template <class DecodeT>
        requires std::invocable<DecodeT&, Reader&, T&, uint32_t>
              && std::convertible_to<std::invoke_result_t<DecodeT&, Reader&, T&, uint32_t>, bool>
    StateChannel(std::string name, uint32_t version, EncodeFn encode, DecodeT decode, Callbacks callbacks = {})
        : ChannelBase(&StateChannel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_(std::move(encode))
        , decode_(VersionedDecodeFn(std::move(decode)))
        , versionedDecode_(true)
        , onRecord_(std::move(callbacks.onRecord))
        , onReset_(std::move(callbacks.onReset)) {}

    ~StateChannel() { unregister(); }

    StateChannel(StateChannel const&) = delete;
    StateChannel& operator=(StateChannel const&) = delete;
    StateChannel(StateChannel&&) = delete;
    StateChannel& operator=(StateChannel&&) = delete;

    bool ensureRegistered() noexcept {
        if (status_ == ChannelStatus::Registered) {
            return true;
        }
        if (registering_) {
            return false;
        }
        uint64_t const gen = detail::apiGeneration();
        if (status_ == ChannelStatus::Unsupported && attemptGeneration_ == gen) {
            return false;
        }
        auto const now = detail::now();
        if (lastAttempt_ && attemptGeneration_ == gen && (now - *lastAttempt_) < std::chrono::seconds(1)) {
            return false;
        }
        lastAttempt_ = now;
        attemptGeneration_ = gen;

        auto const resolved = detail::resolveApi();
        if (resolved.presence == detail::ApiPresence::NotLoaded) {
            status_ = ChannelStatus::NotLoaded;
            return false;
        }
        if (resolved.presence == detail::ApiPresence::Unsupported || !resolved.api) {
            status_ = ChannelStatus::Unsupported;
            return false;
        }

        PlaybackChannelDesc desc{};
        desc.structSize = static_cast<uint32_t>(sizeof(PlaybackChannelDesc));
        desc.kind = PLAYBACK_CHANNEL_STATE;
        desc.version = version_;
        desc.reserved0 = 0;
        desc.name = name_.c_str();
        desc.userData = this;
        desc.onRecord = &StateChannel::recordTrampoline;
        desc.onReset = &StateChannel::resetTrampoline;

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

    // Unregisters from Playback (skipped safely during process shutdown or if Playback already unloaded).
    void unregister() noexcept {
        if (handle_ != 0 && api_ && api_->unregisterChannel && detail::canCallPlayback()) {
            api_->unregisterChannel(handle_);
        }
        handle_ = 0;
        api_ = nullptr;
        status_ = ChannelStatus::NotLoaded;
        lastAttempt_.reset();
        store_.clear();
        resetWriteCache();
    }

    bool write(int64_t actorRuntimeId, T const& value) {
        if (!ensureRegistered() || !encode_) {
            return false;
        }
        auto const current = state();
        if (!current || !current->isRecording() || current->isRecordingPaused()) {
            if (!current || !current->isRecording()) {
                resetWriteCache();
            }
            return false;
        }
        Writer writer;
        encode_(writer, value);
        if (!writer.ok() || writer.overflowed()) {
            return false;
        }
        auto const bytes = writer.view();
        if (bytes.size() > PLAYBACK_MOD_DATA_MAX_RECORD_SIZE) {
            return false;
        }
        bool const written = api_->writeRecord(
            handle_,
            actorRuntimeId,
            bytes.empty() ? nullptr : bytes.data(),
            static_cast<uint32_t>(bytes.size())
        );
        if (written) {
            if constexpr (std::equality_comparable<T>) {
                writeCache_[actorRuntimeId] = value;
                lastWriteTick_ = current->worldTick;
            }
        }
        return written;
    }

    bool write(T const& value) { return write(0, value); }

    bool writeIfChanged(int64_t actorRuntimeId, T const& value)
        requires std::equality_comparable<T>
    {
        if (!ensureRegistered() || !encode_) {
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
        if (lastWriteTick_ && current->worldTick < *lastWriteTick_) {
            resetWriteCache();
        }
        if (auto const it = writeCache_.find(actorRuntimeId); it != writeCache_.end() && it->second == value) {
            return false;
        }
        return write(actorRuntimeId, value);
    }

    bool writeIfChanged(T const& value)
        requires std::equality_comparable<T>
    {
        return writeIfChanged(0, value);
    }

    void resetWriteCache() noexcept {
        if constexpr (std::equality_comparable<T>) {
            writeCache_.clear();
            lastWriteTick_.reset();
        }
    }

    void onRecord(RecordCallback callback) { onRecord_ = std::move(callback); }
    void onReset(ResetCallback callback) { onReset_ = std::move(callback); }

    void clearStore() noexcept { store_.clear(); }

    bool hasRecords() const noexcept {
        touch();
        for (auto const& [actorId, records] : store_) {
            (void)actorId;
            if (!records.empty()) {
                return true;
            }
        }
        return false;
    }

    bool hasRecords(int64_t actorRuntimeId) const noexcept {
        touch();
        auto const it = store_.find(actorRuntimeId);
        return it != store_.end() && !it->second.empty();
    }

    std::optional<Record<T>> latest(int64_t actorRuntimeId = 0) const {
        touch();
        auto const it = store_.find(actorRuntimeId);
        if (it == store_.end() || it->second.empty()) {
            return std::nullopt;
        }
        return it->second.back();
    }

    std::optional<Record<T>> latest(int64_t actorRuntimeId, int64_t tick) const {
        touch();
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

    // Records around interpolatedTick (e.g. state->interpolatedWorldTick()) for smooth blending.
    std::optional<Sample<T>> sample(int64_t actorRuntimeId, double interpolatedTick) const {
        touch();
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
        if (current->tick == tick && !current->baseline) {
            auto const before = std::upper_bound(records.begin(), current, tick - 1, byTick);
            previous = before != records.begin() ? &*std::prev(before) : nullptr;
        }
        float const alpha = (std::min)(static_cast<float>(interpolatedTick - whole), std::nextafter(1.0f, 0.0f));
        return Sample<T>{*current, previous, alpha};
    }

    std::vector<Record<T>> range(int64_t actorRuntimeId, int64_t fromTick, int64_t toTick) const {
        touch();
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

    ChannelStatus status() const noexcept { return status_; }
    bool isRegistered() const noexcept { return status_ == ChannelStatus::Registered; }
    std::string const& name() const noexcept { return name_; }
    uint32_t version() const noexcept { return version_; }
    uint64_t resetCount() const noexcept { return resetCount_; }
    uint64_t decodeErrors() const noexcept { return decodeErrors_; }

private:
    static bool registerThunk(detail::ChannelBase& base) noexcept {
        return static_cast<StateChannel&>(base).ensureRegistered();
    }

    void touch() const noexcept { const_cast<StateChannel*>(this)->ensureRegistered(); }

    static VersionedDecodeFn adaptDecode(DecodeFn decode) {
        if (!decode) {
            return {};
        }
        return [fn = std::move(decode)](Reader& r, T& out, uint32_t) { return fn(r, out); };
    }

    static void recordTrampoline(void* userData, PlaybackRecord const* raw) noexcept {
        if (!userData) {
            return;
        }
        auto* self = static_cast<StateChannel*>(userData);
        try {
            self->handleRecord(raw);
        } catch (...) {
            ++self->decodeErrors_;
        }
    }

    static void resetTrampoline(void* userData) noexcept {
        if (!userData) {
            return;
        }
        auto* self = static_cast<StateChannel*>(userData);
        try {
            self->handleReset();
        } catch (...) {
            ++self->decodeErrors_;
        }
    }

    void handleRecord(PlaybackRecord const* raw) {
        if (!raw || raw->structSize < sizeof(PlaybackRecord)
            || (!versionedDecode_ && raw->channelVersion != version_) || (raw->size > 0 && !raw->data) || !decode_) {
            ++decodeErrors_;
            return;
        }

        Reader reader(raw->data, raw->size);
        T value{};
        if (!decode_(reader, value, raw->channelVersion) || !reader.done()) {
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

        auto& records = store_[rec.actor];
        Record<T> const* delivered = nullptr;
        if (rec.baseline) {
            // Baseline snapshot seeds/resets this actor's timeline cleanly.
            records.clear();
            records.push_back(std::move(rec));
            delivered = &records.back();
        } else if (records.empty() || rec.tick >= records.back().tick) {
            records.push_back(std::move(rec));
            delivered = &records.back();
        } else {
            auto const at = std::upper_bound(
                records.begin(),
                records.end(),
                rec.tick,
                [](int64_t t, Record<T> const& existing) noexcept { return t < existing.tick; }
            );
            auto const inserted = records.insert(at, std::move(rec));
            delivered = &(*inserted);
        }

        if (onRecord_) {
            onRecord_(*delivered);
        }
    }

    void handleReset() {
        store_.clear();
        resetWriteCache();
        ++resetCount_;
        if (onReset_) {
            onReset_();
        }
    }

    std::string name_;
    uint32_t version_ = 0;
    EncodeFn encode_;
    VersionedDecodeFn decode_;
    bool versionedDecode_ = false;
    RecordCallback onRecord_;
    ResetCallback onReset_;

    PlaybackApiV1 const* api_ = nullptr;
    uint32_t handle_ = 0;
    ChannelStatus status_ = ChannelStatus::NotLoaded;
    bool registering_ = false;
    std::optional<detail::Clock::time_point> lastAttempt_{};
    uint64_t attemptGeneration_ = 0;

    std::unordered_map<int64_t, std::vector<Record<T>>> store_{};
    std::conditional_t<std::equality_comparable<T>, std::unordered_map<int64_t, T>, detail::EmptyCache> writeCache_{};
    std::optional<int64_t> lastWriteTick_{};
    uint64_t resetCount_ = 0;
    uint64_t decodeErrors_ = 0;
};

template <class T>
struct EventChannelCallbacks {
    std::function<void(Record<T> const&)> onEvent = nullptr;
    std::function<void()> onReset = nullptr;
    // Default false: silently drops PLAYBACK_RECORD_CATCH_UP events so seeks do not spam one-shot effects.
    bool deliverCatchUp = false;
    // Default false: zero history memory overhead unless opted in.
    bool retainHistory = false;
};

// Semantic event channel (PLAYBACK_CHANNEL_EVENT) for one-shot edge-triggered events
// (sounds, particles, flashes, impulses). Never snapshotted at chunk boundaries.
template <class T>
class EventChannel : private detail::ChannelBase {
public:
    using Status = ChannelStatus;
    using EncodeFn = std::function<void(Writer&, T const&)>;
    using DecodeFn = std::function<bool(Reader&, T&)>;
    using VersionedDecodeFn = std::function<bool(Reader&, T&, uint32_t)>;
    using EventCallback = std::function<void(Record<T> const&)>;
    using ResetCallback = std::function<void()>;
    using Callbacks = EventChannelCallbacks<T>;

    EventChannel(std::string name, uint32_t version, Callbacks callbacks = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : ChannelBase(&EventChannel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_([](Writer& w, T const& v) { Codec<T>::write(w, v); })
        , decode_(detail::makeCodecDecode<T>())
        , versionedDecode_(detail::CodecVersionedRead<T>)
        , onEvent_(std::move(callbacks.onEvent))
        , onReset_(std::move(callbacks.onReset))
        , deliverCatchUp_(callbacks.deliverCatchUp)
        , retainHistory_(callbacks.retainHistory) {}

    template <class DecodeT>
        requires std::invocable<DecodeT&, Reader&, T&>
              && std::convertible_to<std::invoke_result_t<DecodeT&, Reader&, T&>, bool>
              && (!std::invocable<DecodeT&, Reader&, T&, uint32_t>)
    EventChannel(std::string name, uint32_t version, EncodeFn encode, DecodeT decode, Callbacks callbacks = {})
        : ChannelBase(&EventChannel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_(std::move(encode))
        , decode_(adaptDecode(DecodeFn(std::move(decode))))
        , versionedDecode_(false)
        , onEvent_(std::move(callbacks.onEvent))
        , onReset_(std::move(callbacks.onReset))
        , deliverCatchUp_(callbacks.deliverCatchUp)
        , retainHistory_(callbacks.retainHistory) {}

    template <class DecodeT>
        requires std::invocable<DecodeT&, Reader&, T&, uint32_t>
              && std::convertible_to<std::invoke_result_t<DecodeT&, Reader&, T&, uint32_t>, bool>
    EventChannel(std::string name, uint32_t version, EncodeFn encode, DecodeT decode, Callbacks callbacks = {})
        : ChannelBase(&EventChannel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_(std::move(encode))
        , decode_(VersionedDecodeFn(std::move(decode)))
        , versionedDecode_(true)
        , onEvent_(std::move(callbacks.onEvent))
        , onReset_(std::move(callbacks.onReset))
        , deliverCatchUp_(callbacks.deliverCatchUp)
        , retainHistory_(callbacks.retainHistory) {}

    ~EventChannel() { unregister(); }

    EventChannel(EventChannel const&) = delete;
    EventChannel& operator=(EventChannel const&) = delete;
    EventChannel(EventChannel&&) = delete;
    EventChannel& operator=(EventChannel&&) = delete;

    bool ensureRegistered() noexcept {
        if (status_ == ChannelStatus::Registered) {
            return true;
        }
        if (registering_) {
            return false;
        }
        uint64_t const gen = detail::apiGeneration();
        if (status_ == ChannelStatus::Unsupported && attemptGeneration_ == gen) {
            return false;
        }
        auto const now = detail::now();
        if (lastAttempt_ && attemptGeneration_ == gen && (now - *lastAttempt_) < std::chrono::seconds(1)) {
            return false;
        }
        lastAttempt_ = now;
        attemptGeneration_ = gen;

        auto const resolved = detail::resolveApi();
        if (resolved.presence == detail::ApiPresence::NotLoaded) {
            status_ = ChannelStatus::NotLoaded;
            return false;
        }
        if (resolved.presence == detail::ApiPresence::Unsupported || !resolved.api) {
            status_ = ChannelStatus::Unsupported;
            return false;
        }

        PlaybackChannelDesc desc{};
        desc.structSize = static_cast<uint32_t>(sizeof(PlaybackChannelDesc));
        desc.kind = PLAYBACK_CHANNEL_EVENT;
        desc.version = version_;
        desc.reserved0 = 0;
        desc.name = name_.c_str();
        desc.userData = this;
        desc.onRecord = &EventChannel::recordTrampoline;
        desc.onReset = &EventChannel::resetTrampoline;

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
        if (handle_ != 0 && api_ && api_->unregisterChannel && detail::canCallPlayback()) {
            api_->unregisterChannel(handle_);
        }
        handle_ = 0;
        api_ = nullptr;
        status_ = ChannelStatus::NotLoaded;
        lastAttempt_.reset();
        history_.clear();
    }

    bool write(int64_t actorRuntimeId, T const& value) {
        if (!ensureRegistered() || !encode_) {
            return false;
        }
        auto const current = state();
        if (!current || !current->isRecording() || current->isRecordingPaused()) {
            return false;
        }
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

    bool write(T const& value) { return write(0, value); }

    void onEvent(EventCallback callback) { onEvent_ = std::move(callback); }
    void onReset(ResetCallback callback) { onReset_ = std::move(callback); }

    void setDeliverCatchUp(bool enabled) noexcept { deliverCatchUp_ = enabled; }
    bool deliverCatchUp() const noexcept { return deliverCatchUp_; }

    void setRetainHistory(bool enabled) noexcept { retainHistory_ = enabled; }
    bool retainHistory() const noexcept { return retainHistory_; }

    void clearHistory() noexcept { history_.clear(); }

    bool hasHistory() const noexcept {
        touch();
        for (auto const& [actorId, records] : history_) {
            (void)actorId;
            if (!records.empty()) {
                return true;
            }
        }
        return false;
    }

    bool hasHistory(int64_t actorRuntimeId) const noexcept {
        touch();
        auto const it = history_.find(actorRuntimeId);
        return it != history_.end() && !it->second.empty();
    }

    std::vector<Record<T>> history(int64_t actorRuntimeId = 0) const {
        touch();
        auto const it = history_.find(actorRuntimeId);
        if (it == history_.end()) {
            return {};
        }
        return it->second;
    }

    ChannelStatus status() const noexcept { return status_; }
    bool isRegistered() const noexcept { return status_ == ChannelStatus::Registered; }
    std::string const& name() const noexcept { return name_; }
    uint32_t version() const noexcept { return version_; }
    uint64_t resetCount() const noexcept { return resetCount_; }
    uint64_t decodeErrors() const noexcept { return decodeErrors_; }

private:
    static bool registerThunk(detail::ChannelBase& base) noexcept {
        return static_cast<EventChannel&>(base).ensureRegistered();
    }

    void touch() const noexcept { const_cast<EventChannel*>(this)->ensureRegistered(); }

    static VersionedDecodeFn adaptDecode(DecodeFn decode) {
        if (!decode) {
            return {};
        }
        return [fn = std::move(decode)](Reader& r, T& out, uint32_t) { return fn(r, out); };
    }

    static void recordTrampoline(void* userData, PlaybackRecord const* raw) noexcept {
        if (!userData) {
            return;
        }
        auto* self = static_cast<EventChannel*>(userData);
        try {
            self->handleRecord(raw);
        } catch (...) {
            ++self->decodeErrors_;
        }
    }

    static void resetTrampoline(void* userData) noexcept {
        if (!userData) {
            return;
        }
        auto* self = static_cast<EventChannel*>(userData);
        try {
            self->handleReset();
        } catch (...) {
            ++self->decodeErrors_;
        }
    }

    void handleRecord(PlaybackRecord const* raw) {
        if (!raw || raw->structSize < sizeof(PlaybackRecord)
            || (!versionedDecode_ && raw->channelVersion != version_) || (raw->size > 0 && !raw->data) || !decode_) {
            ++decodeErrors_;
            return;
        }

        bool const isCatchUp = (raw->flags & PLAYBACK_RECORD_CATCH_UP) != 0;
        if (isCatchUp && !deliverCatchUp_) {
            return;
        }

        Reader reader(raw->data, raw->size);
        T value{};
        if (!decode_(reader, value, raw->channelVersion) || !reader.done()) {
            ++decodeErrors_;
            return;
        }

        Record<T> rec{
            raw->tick,
            raw->actorRuntimeId,
            isCatchUp,
            (raw->flags & PLAYBACK_RECORD_BASELINE) != 0,
            raw->channelVersion,
            std::move(value),
        };

        Record<T> const* delivered = &rec;
        if (retainHistory_) {
            auto& records = history_[rec.actor];
            if (records.empty() || rec.tick >= records.back().tick) {
                records.push_back(std::move(rec));
                delivered = &records.back();
            } else {
                auto const at = std::upper_bound(
                    records.begin(),
                    records.end(),
                    rec.tick,
                    [](int64_t t, Record<T> const& existing) noexcept { return t < existing.tick; }
                );
                auto const inserted = records.insert(at, std::move(rec));
                delivered = &(*inserted);
            }
        }

        if (onEvent_) {
            onEvent_(*delivered);
        }
    }

    void handleReset() {
        history_.clear();
        ++resetCount_;
        if (onReset_) {
            onReset_();
        }
    }

    std::string name_;
    uint32_t version_ = 0;
    EncodeFn encode_;
    VersionedDecodeFn decode_;
    bool versionedDecode_ = false;
    EventCallback onEvent_;
    ResetCallback onReset_;
    bool deliverCatchUp_ = false;
    bool retainHistory_ = false;

    PlaybackApiV1 const* api_ = nullptr;
    uint32_t handle_ = 0;
    ChannelStatus status_ = ChannelStatus::NotLoaded;
    bool registering_ = false;
    std::optional<detail::Clock::time_point> lastAttempt_{};
    uint64_t attemptGeneration_ = 0;

    std::unordered_map<int64_t, std::vector<Record<T>>> history_{};
    uint64_t resetCount_ = 0;
    uint64_t decodeErrors_ = 0;
};

} // namespace playback::sdk

#endif // PLAYBACK_SDK_HPP
