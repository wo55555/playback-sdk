#pragma once

// Verbatim copy of abi.h so this header can be vendored on its own; tests check the two stay identical.
// <abi.h>
#ifndef PLAYBACK_COMPAT_API_H
#define PLAYBACK_COMPAT_API_H

#ifdef __cplusplus
#include <cstdint>
#else
#include <stdbool.h>
#include <stdint.h>
#endif

#if defined(_WIN32)
#ifdef PLAYBACK_COMPAT_API_EXPORTS
#define PLAYBACK_COMPAT_API __declspec(dllexport)
#else
#define PLAYBACK_COMPAT_API
#endif
#else
#define PLAYBACK_COMPAT_API
#endif

#define PLAYBACK_COMPAT_API_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PlaybackCompatState {
    uint32_t structSize;
    uint32_t apiVersion;
    uint8_t  isRecording;
    uint8_t  isRecordingPaused;
    uint8_t  isReplayActive;
    uint8_t  isReplayPaused;
    uint8_t  isExporting;
    uint8_t  isPreviewing;
    uint8_t  isFirstPersonFollow;
    uint8_t  isThirdPersonFollow;
    uint8_t  isFreecam;
    uint8_t  shouldShowModHud;
    uint8_t  isHideHudActive;
    uint8_t  hasReplayPartial;
    uint8_t  reserved0[4];
    int32_t  currentTick;
    int32_t  totalTicks;
    float    replaySpeed;
    float    replayPartial;
    double   replayTimeSeconds;
    int64_t  followedActorRuntimeId;
    int64_t  recordedPlayerRuntimeId;
    uint64_t seekGeneration;
    int64_t  replayClockTick;
    // Set while Playback fast-forwards recorded packets and records to reach a seek target. Code running now
    // rebuilds state; skip one-shot effects such as sounds, particles and screens.
    uint8_t  isCatchingUp;
    uint8_t  reserved1[7];
} PlaybackCompatState;

PLAYBACK_COMPAT_API uint32_t playback_get_compat_api_version(void);
PLAYBACK_COMPAT_API bool     playback_get_compat_state(PlaybackCompatState* outState);

// Mod data channels let a mod store its own client-side state in a recording and receive it again on replay.
// All functions and callbacks run on the client thread.

#define PLAYBACK_MOD_DATA_MAX_NAME_LENGTH 64u
#define PLAYBACK_MOD_DATA_MAX_RECORD_SIZE 16384u

// Set while Playback replays records to rebuild state for a seek; skip one-shot effects such as sounds.
#define PLAYBACK_MOD_DATA_FLAG_CATCH_UP 0x1u

typedef struct PlaybackModDataRecord {
    uint32_t structSize;
    uint32_t flags;
    int64_t  tick;
    // Runtime id in the replay level. Records written for the recording player carry recordedPlayerRuntimeId.
    int64_t        actorRuntimeId;
    uint32_t       channelVersion;
    uint32_t       size;
    uint8_t const* data;
} PlaybackModDataRecord;

typedef void (*PlaybackModDataRecordFn)(void* userData, PlaybackModDataRecord const* record);
// Previously delivered records no longer apply: the replay started, stopped, or is about to be rebuilt from tick 0.
typedef void (*PlaybackModDataResetFn)(void* userData);

typedef struct PlaybackModDataCallbacks {
    uint32_t                structSize;
    uint32_t                reserved0;
    void*                   userData;
    PlaybackModDataRecordFn onRecord;
    PlaybackModDataResetFn  onReset;
} PlaybackModDataCallbacks;

// Returns a non-zero handle, or 0 when the name is empty, too long, or already registered.
PLAYBACK_COMPAT_API uint32_t
playback_compat_register_channel(char const* name, uint32_t version, PlaybackModDataCallbacks const* callbacks);
PLAYBACK_COMPAT_API void playback_compat_unregister_channel(uint32_t channel);
// Appends a record to the current recorded tick. Pass the live runtime id of the actor the data belongs to, or 0.
// Returns false when nothing is recording, recording is paused, or the record is too large.
PLAYBACK_COMPAT_API bool
playback_compat_write(uint32_t channel, int64_t actorRuntimeId, void const* data, uint32_t size);

#ifdef __cplusplus
}
#endif

#endif // PLAYBACK_COMPAT_API_H
// </abi.h>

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
#endif

// All SDK functions and callbacks must be used on the Minecraft client thread only.
namespace playback::sdk {

namespace detail {

struct Api {
    decltype(&playback_get_compat_state) getState = nullptr;
    decltype(&playback_compat_register_channel) registerChannel = nullptr;
    decltype(&playback_compat_unregister_channel) unregisterChannel = nullptr;
    decltype(&playback_compat_write) write = nullptr;
};

enum class ApiPresence : uint8_t {
    NotLoaded,
    Unsupported,
    Ready,
};

struct ResolvedApi {
    ApiPresence presence = ApiPresence::NotLoaded;
    Api api{};
};

inline Api const*& apiOverrideSlot() noexcept {
    static Api const* slot = nullptr;
    return slot;
}

// Replaces playback.dll lookup for in-process testing; pass nullptr to restore default resolution.
inline uint64_t& apiGenerationSlot() noexcept {
    static uint64_t generation = 0;
    return generation;
}

// Bumped whenever the override changes so channels retry registration immediately.
inline uint64_t apiGeneration() noexcept {
    return apiGenerationSlot();
}

inline void setApiOverride(Api const* api) noexcept {
    apiOverrideSlot() = api;
    ++apiGenerationSlot();
}

inline Api const* apiOverride() noexcept {
    return apiOverrideSlot();
}

inline ResolvedApi resolveApi() noexcept {
    if (Api const* ov = apiOverrideSlot()) {
        if (!ov->getState && !ov->registerChannel && !ov->unregisterChannel && !ov->write) {
            return {};
        }
        bool const ready = ov->getState && ov->registerChannel && ov->unregisterChannel && ov->write;
        return {ready ? ApiPresence::Ready : ApiPresence::Unsupported, *ov};
    }

    static bool resolved = false;
    static ResolvedApi cached{};
    if (resolved) {
        return cached;
    }

#if defined(_WIN32)
    HMODULE const mod = ::GetModuleHandleW(L"playback.dll");
    if (!mod) {
        return {};
    }
    auto lookup = [mod]<class Fn>(Fn& out, char const* symbol) noexcept {
        out = reinterpret_cast<Fn>(::GetProcAddress(mod, symbol));
    };
    Api found{};
    lookup(found.getState, "playback_get_compat_state");
    lookup(found.registerChannel, "playback_compat_register_channel");
    lookup(found.unregisterChannel, "playback_compat_unregister_channel");
    lookup(found.write, "playback_compat_write");

    bool const ready = found.getState && found.registerChannel && found.unregisterChannel && found.write;
    cached = {ready ? ApiPresence::Ready : ApiPresence::Unsupported, found};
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

// Checks made before calling into playback.dll from a destructor; overridable for in-process testing.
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

// True while the process exits (DLL_PROCESS_DETACH from ExitProcess), as opposed to a FreeLibrary unload.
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
#else
    return false;
#endif
}

inline bool canCallPlayback() noexcept {
    return !processShuttingDown() && playbackLoaded();
}

// Every live Channel in this module, so state() can register them without the mod asking.
// Linking only touches pointers, which keeps static Channel construction safe inside DllMain.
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

} // namespace detail

struct State {
    uint32_t apiVersion = 0;
    bool isRecording = false;
    bool isRecordingPaused = false;
    bool isReplayActive = false;
    bool isReplayPaused = false;
    bool isExporting = false;
    bool isPreviewing = false;
    bool isFirstPersonFollow = false;
    bool isThirdPersonFollow = false;
    bool isFreecam = false;
    bool shouldShowModHud = false;
    bool isHideHudActive = false;
    bool hasReplayPartial = false;
    // Editor playhead; may jump ahead to a pending seek target.
    int32_t currentTick = 0;
    int32_t totalTicks = 0;
    float replaySpeed = 0.0f;
    float replayPartial = 0.0f;
    // Playhead time; not smooth during export.
    double replayTimeSeconds = 0.0;
    int64_t followedActorRuntimeId = 0;
    int64_t recordedPlayerRuntimeId = 0;
    uint64_t seekGeneration = 0;
    // World tick; pair with replayPartial.
    int64_t replayClockTick = 0;
    // Playback is fast-forwarding to a seek target; skip one-shot effects. False on Playback builds without it.
    bool isCatchingUp = false;
};

inline bool available() noexcept {
    return detail::resolveApi().api.getState != nullptr;
}

// Call on the client thread, including render hooks that run on it; not from render worker threads.
// Also registers this module's channels that are not registered yet (rate-limited).
inline std::optional<State> state() noexcept {
    detail::registerPendingChannels();
    auto const resolved = detail::resolveApi();
    if (!resolved.api.getState) {
        return std::nullopt;
    }
    PlaybackCompatState raw{};
    raw.structSize = static_cast<uint32_t>(sizeof(PlaybackCompatState));
    if (!resolved.api.getState(&raw)) {
        return std::nullopt;
    }
    State s{};
    s.apiVersion = raw.apiVersion;
    s.isRecording = raw.isRecording != 0;
    s.isRecordingPaused = raw.isRecordingPaused != 0;
    s.isReplayActive = raw.isReplayActive != 0;
    s.isReplayPaused = raw.isReplayPaused != 0;
    s.isExporting = raw.isExporting != 0;
    s.isPreviewing = raw.isPreviewing != 0;
    s.isFirstPersonFollow = raw.isFirstPersonFollow != 0;
    s.isThirdPersonFollow = raw.isThirdPersonFollow != 0;
    s.isFreecam = raw.isFreecam != 0;
    s.shouldShowModHud = raw.shouldShowModHud != 0;
    s.isHideHudActive = raw.isHideHudActive != 0;
    s.hasReplayPartial = raw.hasReplayPartial != 0;
    s.currentTick = raw.currentTick;
    s.totalTicks = raw.totalTicks;
    s.replaySpeed = raw.replaySpeed;
    s.replayPartial = raw.replayPartial;
    s.replayTimeSeconds = raw.replayTimeSeconds;
    s.followedActorRuntimeId = raw.followedActorRuntimeId;
    s.recordedPlayerRuntimeId = raw.recordedPlayerRuntimeId;
    s.seekGeneration = raw.seekGeneration;
    s.replayClockTick = raw.replayClockTick;
    // Older Playback builds report a smaller structSize and do not write fields past it.
    if (offsetof(PlaybackCompatState, isCatchingUp) + 1 <= raw.structSize) {
        s.isCatchingUp = raw.isCatchingUp != 0;
    }
    return s;
}

// Shortcut for code that does not otherwise read state(), such as custom packet handlers. False without Playback.
inline bool isCatchingUp() noexcept {
    auto const s = state();
    return s && s->isCatchingUp;
}

// Replay time in ticks on the same timeline as Record::tick: state recorded at tick N applies from N.
// Playback publishes the frame's partial in preview and export. Pass the frame alpha your render hook
// receives as a fallback for builds that don't (hasReplayPartial == 0).
inline double replayTick(State const& s, float frameAlpha = 0.0f) noexcept {
    if (!s.isReplayActive) {
        return 0.0;
    }
    float const raw = s.hasReplayPartial ? s.replayPartial : frameAlpha;
    double const partial = std::isnan(raw) ? 0.0 : static_cast<double>(std::clamp(raw, 0.0f, 1.0f));
    return (std::max)(0.0, static_cast<double>(s.replayClockTick) - 1.0 + partial);
}

inline double replaySeconds(State const& s, float frameAlpha = 0.0f) noexcept {
    return replayTick(s, frameAlpha) / 20.0;
}

class Writer {
public:
    Writer() = default;

    explicit Writer(size_t reserveBytes) {
        buf_.reserve(reserveBytes);
    }

    template <class T>
        requires(std::is_same_v<T, bool> || std::integral<T> || std::floating_point<T>)
    void put(T value) {
        if (!ok_) {
            return;
        }
        if constexpr (std::is_same_v<T, bool>) {
            buf_.push_back(value ? uint8_t{1} : uint8_t{0});
        } else if constexpr (std::is_floating_point_v<T>) {
            static_assert(sizeof(T) == 4 || sizeof(T) == 8, "Unsupported floating-point size");
            if constexpr (sizeof(T) == 4) {
                putUnsigned(std::bit_cast<uint32_t>(value));
            } else {
                putUnsigned(std::bit_cast<uint64_t>(value));
            }
        } else {
            using U = std::make_unsigned_t<T>;
            putUnsigned(static_cast<U>(value));
        }
    }

    void putBool(bool v) { put<bool>(v); }
    void putU8(uint8_t v) { put<uint8_t>(v); }
    void putI8(int8_t v) { put<int8_t>(v); }
    void putU16(uint16_t v) { put<uint16_t>(v); }
    void putI16(int16_t v) { put<int16_t>(v); }
    void putU32(uint32_t v) { put<uint32_t>(v); }
    void putI32(int32_t v) { put<int32_t>(v); }
    void putU64(uint64_t v) { put<uint64_t>(v); }
    void putI64(int64_t v) { put<int64_t>(v); }
    void putF32(float v) { put<float>(v); }
    void putF64(double v) { put<double>(v); }

    void putString(std::string_view s) {
        if (!ok_) {
            return;
        }
        if (s.size() > (std::numeric_limits<uint16_t>::max)()) {
            ok_ = false;
            return;
        }
        putU16(static_cast<uint16_t>(s.size()));
        if (!s.empty()) {
            auto const* ptr = reinterpret_cast<uint8_t const*>(s.data());
            buf_.insert(buf_.end(), ptr, ptr + s.size());
        }
    }

    void putBytes(std::span<uint8_t const> bytes) {
        if (!ok_) {
            return;
        }
        if (bytes.size() > (std::numeric_limits<uint32_t>::max)()) {
            ok_ = false;
            return;
        }
        putU32(static_cast<uint32_t>(bytes.size()));
        if (!bytes.empty()) {
            buf_.insert(buf_.end(), bytes.begin(), bytes.end());
        }
    }

    void putBytes(void const* data, size_t size) {
        if (!ok_) {
            return;
        }
        if (size > 0 && !data) {
            ok_ = false;
            return;
        }
        putBytes(std::span<uint8_t const>(static_cast<uint8_t const*>(data), size));
    }

    bool ok() const noexcept { return ok_; }
    size_t size() const noexcept { return buf_.size(); }
    std::vector<uint8_t> const& data() const noexcept { return buf_; }
    std::vector<uint8_t> take() noexcept { return std::move(buf_); }

    void clear() noexcept {
        buf_.clear();
        ok_ = true;
    }

private:
    template <class U>
    void putUnsigned(U value) {
        if constexpr (sizeof(U) == 1) {
            buf_.push_back(static_cast<uint8_t>(value));
        } else {
            uint8_t tmp[sizeof(U)]{};
            for (size_t i = 0; i < sizeof(U); ++i) {
                tmp[i] = static_cast<uint8_t>((value >> (i * 8)) & U{0xFFu});
            }
            buf_.insert(buf_.end(), tmp, tmp + sizeof(U));
        }
    }

    std::vector<uint8_t> buf_{};
    bool ok_ = true;
};

class Reader {
public:
    Reader(uint8_t const* data, size_t size) noexcept
        : data_(data)
        , size_(size)
        , ok_(size == 0 || data != nullptr) {}

    explicit Reader(std::span<uint8_t const> bytes) noexcept
        : Reader(bytes.data(), bytes.size()) {}

    template <class T>
        requires(std::is_same_v<T, bool> || std::integral<T> || std::floating_point<T>)
    T get() noexcept {
        if (!ok_) {
            return T{};
        }
        if constexpr (std::is_same_v<T, bool>) {
            uint8_t const b = getUnsigned<uint8_t>();
            if (!ok_ || b > 1) {
                ok_ = false;
                return false;
            }
            return b != 0;
        } else if constexpr (std::is_floating_point_v<T>) {
            static_assert(sizeof(T) == 4 || sizeof(T) == 8, "Unsupported floating-point size");
            if constexpr (sizeof(T) == 4) {
                uint32_t const bits = getUnsigned<uint32_t>();
                return ok_ ? std::bit_cast<float>(bits) : 0.0f;
            } else {
                uint64_t const bits = getUnsigned<uint64_t>();
                return ok_ ? std::bit_cast<double>(bits) : 0.0;
            }
        } else {
            using U = std::make_unsigned_t<T>;
            U const u = getUnsigned<U>();
            return ok_ ? static_cast<T>(u) : T{};
        }
    }

    bool getBool() noexcept { return get<bool>(); }
    uint8_t getU8() noexcept { return get<uint8_t>(); }
    int8_t getI8() noexcept { return get<int8_t>(); }
    uint16_t getU16() noexcept { return get<uint16_t>(); }
    int16_t getI16() noexcept { return get<int16_t>(); }
    uint32_t getU32() noexcept { return get<uint32_t>(); }
    int32_t getI32() noexcept { return get<int32_t>(); }
    uint64_t getU64() noexcept { return get<uint64_t>(); }
    int64_t getI64() noexcept { return get<int64_t>(); }
    float getF32() noexcept { return get<float>(); }
    double getF64() noexcept { return get<double>(); }

    std::string getString() {
        uint16_t const len = getU16();
        if (!ok_ || len > size_ - pos_) {
            ok_ = false;
            return {};
        }
        std::string out(reinterpret_cast<char const*>(data_ + pos_), len);
        pos_ += len;
        return out;
    }

    std::vector<uint8_t> getBytes() {
        uint32_t const len = getU32();
        if (!ok_ || len > size_ - pos_) {
            ok_ = false;
            return {};
        }
        std::vector<uint8_t> out(data_ + pos_, data_ + pos_ + len);
        pos_ += len;
        return out;
    }

    void fail() noexcept { ok_ = false; }

    bool ok() const noexcept { return ok_; }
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
// Alternatively, pass encode/decode callables directly to Channel's constructor.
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

} // namespace detail

template <class T>
struct Record {
    int64_t tick = 0;
    int64_t actor = 0;
    bool catchUp = false;
    T value{};
    uint32_t version = 0; // channelVersion the record was written with
};

// Callbacks given where the channel is defined; storing them makes no Playback call, so this is safe in
// static initialization: Channel<T> ch{"mod:name", 1, {.onRecord = ..., .onReset = ...}};
template <class T>
struct ChannelCallbacks {
    // Called after the record is stored (when storeRecords is enabled).
    // Skip one-shot effects (sounds, particles) when record.catchUp is true.
    std::function<void(Record<T> const&)> onRecord = nullptr;
    // Previously delivered records no longer apply; the store has already been cleared.
    std::function<void()> onReset = nullptr;
};

// Channel::sample result. During a replay the store holds records up to floor(t), so a smooth value is
// lerp(previous ? previous->value : current.value, current.value, alpha): one tick behind, like entities.
// current and previous point into the channel's store: they stay valid until the next record delivery,
// reset, clearStore() or the channel's destruction, so copy what you keep.
template <class T>
struct Sample {
    // Latest record at or before floor(t), the same as latest(actor, floor(t)). Use it for discrete state.
    Record<T> const& current;
    // The record to blend from: the latest one before current, but only when current is at floor(t).
    // Null when current is older (nothing changed during the last tick, so hold it) or is the first record.
    Record<T> const* previous;
    float alpha; // t - floor(t), in [0, 1)
};

enum class ChannelStatus : uint8_t {
    NotLoaded,
    Unsupported,
    Rejected,
    Registered,
};

// Typed mod data channel. Client thread only. Safe as a static: the constructor never calls Playback.
// Registration is automatic: write(), latest(), hasRecords(), range() and state() register pending channels.
// Records only arrive while registered, so a replay-only consumer must touch one of those (or
// ensureRegistered()) before the replay starts, e.g. by calling state() each client tick.
template <class T>
class Channel : private detail::ChannelBase {
public:
    using Status = ChannelStatus;
    using EncodeFn = std::function<void(Writer&, T const&)>;
    using DecodeFn = std::function<bool(Reader&, T&)>;
    using VersionedDecodeFn = std::function<bool(Reader&, T&, uint32_t)>;
    using RecordCallback = std::function<void(Record<T> const&)>;
    using ResetCallback = std::function<void()>;
    using Callbacks = ChannelCallbacks<T>;

    Channel(std::string name, uint32_t version, Callbacks callbacks = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : ChannelBase(&Channel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_([](Writer& w, T const& v) { Codec<T>::write(w, v); })
        , decode_(codecDecode())
        , versionedDecode_(detail::CodecVersionedRead<T>)
        , onRecord_(std::move(callbacks.onRecord))
        , onReset_(std::move(callbacks.onReset)) {}

    // decode only sees records written with exactly this channel's version.
    Channel(std::string name, uint32_t version, EncodeFn encode, DecodeFn decode, Callbacks callbacks = {})
        : ChannelBase(&Channel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_(std::move(encode))
        , decode_(adaptDecode(std::move(decode)))
        , onRecord_(std::move(callbacks.onRecord))
        , onReset_(std::move(callbacks.onReset)) {}

    // decode sees every record with its recorded version; return false to reject it.
    Channel(std::string name, uint32_t version, EncodeFn encode, VersionedDecodeFn decode, Callbacks callbacks = {})
        : ChannelBase(&Channel::registerThunk)
        , name_(std::move(name))
        , version_(version)
        , encode_(std::move(encode))
        , decode_(std::move(decode))
        , versionedDecode_(true)
        , onRecord_(std::move(callbacks.onRecord))
        , onReset_(std::move(callbacks.onReset)) {}

    ~Channel() noexcept {
        reset();
    }

    Channel(Channel const&) = delete;
    Channel& operator=(Channel const&) = delete;
    Channel(Channel&&) = delete;
    Channel& operator=(Channel&&) = delete;

    // Registers now if possible. Called automatically; use it to force an attempt or to log status().
    // Retries at most once per second while Playback is absent or rejected the channel (Rejected);
    // stops on Unsupported (Playback without mod data exports) until reset().
    bool ensureRegistered() noexcept {
        if (status_ == ChannelStatus::Registered) {
            return true;
        }
        if (status_ == ChannelStatus::Unsupported) {
            return false;
        }

        auto const now = detail::now();
        auto const generation = detail::apiGeneration();
        if (lastAttempt_ && attemptGeneration_ == generation && (now - *lastAttempt_) < std::chrono::seconds(1)) {
            return false;
        }
        lastAttempt_ = now;
        attemptGeneration_ = generation;

        auto const resolved = detail::resolveApi();
        if (resolved.presence == detail::ApiPresence::NotLoaded) {
            return false;
        }
        if (resolved.presence == detail::ApiPresence::Unsupported) {
            status_ = ChannelStatus::Unsupported;
            return false;
        }

        PlaybackModDataCallbacks callbacks{};
        callbacks.structSize = static_cast<uint32_t>(sizeof(PlaybackModDataCallbacks));
        callbacks.reserved0 = 0;
        callbacks.userData = this;
        callbacks.onRecord = &Channel::recordTrampoline;
        callbacks.onReset = &Channel::resetTrampoline;

        uint32_t const handle = resolved.api.registerChannel(name_.c_str(), version_, &callbacks);
        if (handle == 0) {
            status_ = ChannelStatus::Rejected;
            return false;
        }

        handle_ = handle;
        api_ = resolved.api;
        status_ = ChannelStatus::Registered;
        return true;
    }

    // Unregisters unless the process is exiting or playback.dll is no longer loaded; Playback drops
    // all registrations itself then, and calling into it could crash.
    void reset() noexcept {
        if (handle_ != 0 && api_.unregisterChannel && detail::canCallPlayback()) {
            api_.unregisterChannel(handle_);
        }
        handle_ = 0;
        api_ = {};
        status_ = ChannelStatus::NotLoaded;
        lastAttempt_.reset();
        store_.clear();
    }

    bool write(int64_t actorRuntimeId, T const& value) {
        if (!ensureRegistered() || !encode_) {
            return false;
        }
        auto const current = state();
        if (!current || !current->isRecording || current->isRecordingPaused) {
            return false;
        }
        Writer writer;
        encode_(writer, value);
        if (!writer.ok()) {
            return false;
        }
        auto const& bytes = writer.data();
        if (bytes.size() > PLAYBACK_MOD_DATA_MAX_RECORD_SIZE) {
            return false;
        }
        return api_.write(
            handle_,
            actorRuntimeId,
            bytes.empty() ? nullptr : bytes.data(),
            static_cast<uint32_t>(bytes.size())
        );
    }

    // Called after the record is stored (when storeRecords is enabled).
    // Skip one-shot effects (sounds, particles) when record.catchUp is true.
    void onRecord(RecordCallback callback) {
        onRecord_ = std::move(callback);
    }

    void onReset(ResetCallback callback) {
        onReset_ = std::move(callback);
    }

    void setStoreRecords(bool enabled) noexcept {
        storeRecords_ = enabled;
    }

    bool storeRecords() const noexcept {
        return storeRecords_;
    }

    void clearStore() noexcept {
        store_.clear();
    }

    bool hasRecords(int64_t actorRuntimeId) const noexcept {
        touch();
        auto const it = store_.find(actorRuntimeId);
        return it != store_.end() && !it->second.empty();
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

    // Records around replay time t (e.g. replayTick(state, frameAlpha)) for interpolation. nullopt when
    // t is negative or NaN, or the actor has no record at or before floor(t). See Sample for the rules.
    std::optional<Sample<T>> sample(int64_t actorRuntimeId, double t) const {
        touch();
        auto const it = store_.find(actorRuntimeId);
        if (it == store_.end() || !(t >= 0.0)) {
            return std::nullopt;
        }
        double const whole = (std::min)(std::floor(t), 9.0e18);
        auto const tick = static_cast<int64_t>(whole);
        auto const& records = it->second;
        auto const byTick = [](int64_t value, Record<T> const& r) noexcept { return value < r.tick; };
        auto const at = std::upper_bound(records.begin(), records.end(), tick, byTick);
        if (at == records.begin()) {
            return std::nullopt;
        }
        auto const current = std::prev(at);
        Record<T> const* previous = nullptr;
        if (current->tick == tick) {
            auto const before = std::upper_bound(records.begin(), current, tick - 1, byTick);
            previous = before != records.begin() ? &*std::prev(before) : nullptr;
        }
        float const alpha = (std::min)(static_cast<float>(t - whole), std::nextafter(1.0f, 0.0f));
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
        return static_cast<Channel&>(base).ensureRegistered();
    }

    // Queries are const for callers but may register; a Channel is never itself a const object.
    void touch() const noexcept {
        const_cast<Channel*>(this)->ensureRegistered();
    }

    static VersionedDecodeFn codecDecode() {
        if constexpr (detail::CodecVersionedRead<T>) {
            return [](Reader& r, T& out, uint32_t recordedVersion) {
                return static_cast<bool>(Codec<T>::read(r, out, recordedVersion));
            };
        } else {
            return [](Reader& r, T& out, uint32_t) { return static_cast<bool>(Codec<T>::read(r, out)); };
        }
    }

    static VersionedDecodeFn adaptDecode(DecodeFn decode) {
        if (!decode) {
            return {};
        }
        return [fn = std::move(decode)](Reader& r, T& out, uint32_t) { return fn(r, out); };
    }

    static void recordTrampoline(void* userData, PlaybackModDataRecord const* raw) noexcept {
        if (!userData) {
            return;
        }
        auto* self = static_cast<Channel*>(userData);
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
        auto* self = static_cast<Channel*>(userData);
        try {
            self->handleReset();
        } catch (...) {
            ++self->decodeErrors_;
        }
    }

    void handleRecord(PlaybackModDataRecord const* raw) {
        if (!raw || raw->structSize < sizeof(PlaybackModDataRecord)
            || (!versionedDecode_ && raw->channelVersion != version_) || (raw->size > 0 && !raw->data)
            || !decode_) {
            ++decodeErrors_;
            return;
        }

        // raw->data is only valid for the duration of this C callback; decode copies into T.
        Reader reader(raw->data, raw->size);
        T value{};
        if (!decode_(reader, value, raw->channelVersion) || !reader.done()) {
            ++decodeErrors_;
            return;
        }

        Record<T> rec{
            raw->tick,
            raw->actorRuntimeId,
            (raw->flags & PLAYBACK_MOD_DATA_FLAG_CATCH_UP) != 0,
            std::move(value),
            raw->channelVersion,
        };

        Record<T> const* delivered = &rec;
        if (storeRecords_) {
            auto& records = store_[rec.actor];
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

    detail::Api api_{};
    uint32_t handle_ = 0;
    ChannelStatus status_ = ChannelStatus::NotLoaded;
    std::optional<detail::Clock::time_point> lastAttempt_{};
    uint64_t attemptGeneration_ = 0;
    bool storeRecords_ = true;

    std::unordered_map<int64_t, std::vector<Record<T>>> store_{};
    uint64_t resetCount_ = 0;
    uint64_t decodeErrors_ = 0;
};

} // namespace playback::sdk
