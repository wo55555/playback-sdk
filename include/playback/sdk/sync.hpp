#pragma once
#ifndef PLAYBACK_SDK_SYNC_HPP
#define PLAYBACK_SDK_SYNC_HPP

#include "playback.hpp"
#include "schema.hpp"
#include "runtime.hpp"

#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace playback::sdk {

namespace detail {

struct EmptyPayload {};

} // namespace detail

template <>
struct Codec<detail::EmptyPayload> {
    static void write(Writer&, detail::EmptyPayload const&) noexcept {}
    static bool read(Reader& r, detail::EmptyPayload&) noexcept { return r.ok(); }
};

/// Configuration options for `LocalVar<T>` and `ActorVar<T>`.
template <class T>
struct VarOptions {
    /// Invoked on the client thread during normal (non-catch-up, non-baseline) replay delivery when an actor's
    /// state transitions from a previous value to a new value.
    std::function<void(int64_t actorId, T const& prev, T const& curr)> onReplayChange = nullptr;
    /// Invoked on the client thread after Playback resets replay state.
    std::function<void()> onReset = nullptr;
    /// When true (default), `sample()` / `resolve()` smoothly blend between previous and current tick records
    /// using `playback::sdk::blend()`. Set to false to force step sampling.
    bool interpolate = true;
};

/// Configuration options for `GlobalVar<T>`.
template <class T>
struct GlobalVarOptions {
    /// Invoked on the client thread during normal (non-catch-up, non-baseline) replay delivery when the global
    /// state transitions from a previous value to a new value.
    std::function<void(T const& prev, T const& curr)> onReplayChange = nullptr;
    /// Invoked on the client thread after Playback resets replay state.
    std::function<void()> onReset = nullptr;
    /// When true (default), `sample()` / `resolve()` smoothly blend between previous and current tick records
    /// using `playback::sdk::blend()`. Set to false to force step sampling.
    bool interpolate = true;
};

/// Configuration options for `Effect<T>` and `Effect<void>`.
struct EffectOptions {
    /// Invoked on the client thread after Playback resets replay state.
    std::function<void()> onReset = nullptr;
    /// When false (default), catch-up event records delivered during seeks are skipped.
    bool deliverCatchUp = false;
    /// When false (default), delivered events are not buffered in `channel().history()`.
    bool retainHistory = false;
};

/// Declarative synced variable for client-only local player state.
/// During recording, writes under the live local player's actor ID (which Playback remaps to the replay player ID).
/// During replay, applies only to `State::recordedPlayerRuntimeId`.
/// Static-init safe, non-copyable, and non-movable.
template <class T>
class LocalVar {
public:
    using Options = VarOptions<T>;

    explicit LocalVar(std::string name, VarOptions<T> options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : LocalVar(std::move(name), detail::schemaVersion<T>(), std::move(options)) {}

    LocalVar(std::string name, uint32_t version, VarOptions<T> options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : onReplayChange_(std::move(options.onReplayChange))
        , onReset_(std::move(options.onReset))
        , interpolate_(options.interpolate)
        , channel_(std::move(name), version, makeChannelOptions()) {}

    ~LocalVar() = default;

    LocalVar(LocalVar const&) = delete;
    LocalVar& operator=(LocalVar const&) = delete;
    LocalVar(LocalVar&&) = delete;
    LocalVar& operator=(LocalVar&&) = delete;

    /// Records the live local player's value during active recording (deduplicated when `T` is equality comparable).
    bool sync(int64_t liveLocalActorId, T const& liveValue) {
        if constexpr (std::equality_comparable<T>) {
            return channel_.writeIfChanged(liveLocalActorId, liveValue);
        } else {
            return channel_.write(liveLocalActorId, liveValue);
        }
    }

    /// Samples the replayed value for `actorId` if actively replaying and `actorId` matches the recorded local player.
    [[nodiscard]] std::optional<T> sample(int64_t actorId, float frameAlpha = 0.0f) const {
        auto const pb = state();
        if (!pb || !pb->isReplaying()) {
            return std::nullopt;
        }
        if (pb->recordedPlayerRuntimeId != 0 && actorId != pb->recordedPlayerRuntimeId) {
            return std::nullopt;
        }
        return sampleWithState(*pb, actorId, frameAlpha);
    }

    /// Samples the replayed value for the recorded local player (`State::recordedPlayerRuntimeId`).
    [[nodiscard]] std::optional<T> sampleLocal(float frameAlpha = 0.0f) const {
        auto const pb = state();
        if (!pb || !pb->isReplaying() || pb->recordedPlayerRuntimeId == 0) {
            return std::nullopt;
        }
        return sampleWithState(*pb, pb->recordedPlayerRuntimeId, frameAlpha);
    }

    /// Returns the replayed value for `actorId` when available, otherwise `liveValue`.
    [[nodiscard]] T resolve(int64_t actorId, T const& liveValue, float frameAlpha = 0.0f) const {
        if (auto v = sample(actorId, frameAlpha)) {
            return std::move(*v);
        }
        return liveValue;
    }

    /// Returns the replayed value for the recorded local player when available, otherwise `liveValue`.
    [[nodiscard]] T resolveLocal(T const& liveValue, float frameAlpha = 0.0f) const {
        if (auto v = sampleLocal(frameAlpha)) {
            return std::move(*v);
        }
        return liveValue;
    }

    StateChannel<T>& channel() noexcept { return channel_; }
    StateChannel<T> const& channel() const noexcept { return channel_; }

    bool ensureRegistered() noexcept { return channel_.ensureRegistered(); }
    void unregister() noexcept {
        channel_.unregister();
        lastReplayValues_.clear();
    }
    [[nodiscard]] ChannelStatus status() const noexcept { return channel_.status(); }
    [[nodiscard]] bool isRegistered() const noexcept { return channel_.isRegistered(); }
    [[nodiscard]] std::string const& name() const noexcept { return channel_.name(); }
    [[nodiscard]] uint32_t version() const noexcept { return channel_.version(); }

private:
    StateChannelOptions<T> makeChannelOptions() {
        StateChannelOptions<T> opts{};
        if (onReplayChange_) {
            opts.onRecord = [this](Record<T> const& rec) { handleRecord(rec); };
        }
        if (onReplayChange_ || onReset_) {
            opts.onReset = [this]() { handleReset(); };
        }
        return opts;
    }

    void handleRecord(Record<T> const& rec) {
        if (!onReplayChange_) {
            return;
        }
        std::optional<T> prev;
        if (auto const it = lastReplayValues_.find(rec.actorRuntimeId); it != lastReplayValues_.end()) {
            prev.emplace(std::move(it->second));
            it->second = rec.value;
        } else {
            lastReplayValues_.emplace(rec.actorRuntimeId, rec.value);
        }
        if (!rec.isCatchUp && !rec.isBaseline && prev.has_value()) {
            bool changed = true;
            if constexpr (std::equality_comparable<T>) {
                changed = (*prev != rec.value);
            }
            if (changed) {
                onReplayChange_(rec.actorRuntimeId, *prev, rec.value);
            }
        }
    }

    void handleReset() {
        lastReplayValues_.clear();
        if (onReset_) {
            onReset_();
        }
    }

    std::optional<T> sampleWithState(State const& pb, int64_t actorId, float frameAlpha) const {
        auto const s = channel_.sample(actorId, pb.interpolatedTick(frameAlpha));
        if (!s) {
            return std::nullopt;
        }
        if (interpolate_ && s->previous) {
            return blend(s->previous->value, s->current.value, s->alpha);
        }
        return s->current.value;
    }

    // Declared before `channel_` so `channel_` is destroyed (and unregisters) first.
    std::function<void(int64_t, T const&, T const&)> onReplayChange_;
    std::function<void()> onReset_;
    bool interpolate_ = true;
    std::unordered_map<int64_t, T> lastReplayValues_{};
    StateChannel<T> channel_;
};

/// Declarative synced variable for per-actor client state.
/// Static-init safe, non-copyable, and non-movable.
template <class T>
class ActorVar {
public:
    using Options = VarOptions<T>;

    explicit ActorVar(std::string name, VarOptions<T> options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : ActorVar(std::move(name), detail::schemaVersion<T>(), std::move(options)) {}

    ActorVar(std::string name, uint32_t version, VarOptions<T> options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : onReplayChange_(std::move(options.onReplayChange))
        , onReset_(std::move(options.onReset))
        , interpolate_(options.interpolate)
        , channel_(std::move(name), version, makeChannelOptions()) {}

    ~ActorVar() = default;

    ActorVar(ActorVar const&) = delete;
    ActorVar& operator=(ActorVar const&) = delete;
    ActorVar(ActorVar&&) = delete;
    ActorVar& operator=(ActorVar&&) = delete;

    /// Records the live actor's value during active recording (deduplicated when `T` is equality comparable).
    bool sync(int64_t actorId, T const& liveValue) {
        if constexpr (std::equality_comparable<T>) {
            return channel_.writeIfChanged(actorId, liveValue);
        } else {
            return channel_.write(actorId, liveValue);
        }
    }

    /// Samples the replayed value for `actorId` during active replay.
    [[nodiscard]] std::optional<T> sample(int64_t actorId, float frameAlpha = 0.0f) const {
        auto const pb = state();
        if (!pb || !pb->isReplaying()) {
            return std::nullopt;
        }
        auto const s = channel_.sample(actorId, pb->interpolatedTick(frameAlpha));
        if (!s) {
            return std::nullopt;
        }
        if (interpolate_ && s->previous) {
            return blend(s->previous->value, s->current.value, s->alpha);
        }
        return s->current.value;
    }

    /// Returns the replayed value for `actorId` when available, otherwise `liveValue`.
    [[nodiscard]] T resolve(int64_t actorId, T const& liveValue, float frameAlpha = 0.0f) const {
        if (auto v = sample(actorId, frameAlpha)) {
            return std::move(*v);
        }
        return liveValue;
    }

    StateChannel<T>& channel() noexcept { return channel_; }
    StateChannel<T> const& channel() const noexcept { return channel_; }

    bool ensureRegistered() noexcept { return channel_.ensureRegistered(); }
    void unregister() noexcept {
        channel_.unregister();
        lastReplayValues_.clear();
    }
    [[nodiscard]] ChannelStatus status() const noexcept { return channel_.status(); }
    [[nodiscard]] bool isRegistered() const noexcept { return channel_.isRegistered(); }
    [[nodiscard]] std::string const& name() const noexcept { return channel_.name(); }
    [[nodiscard]] uint32_t version() const noexcept { return channel_.version(); }

private:
    StateChannelOptions<T> makeChannelOptions() {
        StateChannelOptions<T> opts{};
        if (onReplayChange_) {
            opts.onRecord = [this](Record<T> const& rec) { handleRecord(rec); };
        }
        if (onReplayChange_ || onReset_) {
            opts.onReset = [this]() { handleReset(); };
        }
        return opts;
    }

    void handleRecord(Record<T> const& rec) {
        if (!onReplayChange_) {
            return;
        }
        std::optional<T> prev;
        if (auto const it = lastReplayValues_.find(rec.actorRuntimeId); it != lastReplayValues_.end()) {
            prev.emplace(std::move(it->second));
            it->second = rec.value;
        } else {
            lastReplayValues_.emplace(rec.actorRuntimeId, rec.value);
        }
        if (!rec.isCatchUp && !rec.isBaseline && prev.has_value()) {
            bool changed = true;
            if constexpr (std::equality_comparable<T>) {
                changed = (*prev != rec.value);
            }
            if (changed) {
                onReplayChange_(rec.actorRuntimeId, *prev, rec.value);
            }
        }
    }

    void handleReset() {
        lastReplayValues_.clear();
        if (onReset_) {
            onReset_();
        }
    }

    // Declared before `channel_` so `channel_` is destroyed (and unregisters) first.
    std::function<void(int64_t, T const&, T const&)> onReplayChange_;
    std::function<void()> onReset_;
    bool interpolate_ = true;
    std::unordered_map<int64_t, T> lastReplayValues_{};
    StateChannel<T> channel_;
};

/// Declarative synced variable for world-global client state (`kGlobalActorId`).
/// Static-init safe, non-copyable, and non-movable.
template <class T>
class GlobalVar {
public:
    using Options = GlobalVarOptions<T>;

    explicit GlobalVar(std::string name, GlobalVarOptions<T> options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : GlobalVar(std::move(name), detail::schemaVersion<T>(), std::move(options)) {}

    GlobalVar(std::string name, uint32_t version, GlobalVarOptions<T> options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : onReplayChange_(std::move(options.onReplayChange))
        , onReset_(std::move(options.onReset))
        , interpolate_(options.interpolate)
        , channel_(std::move(name), version, makeChannelOptions()) {}

    ~GlobalVar() = default;

    GlobalVar(GlobalVar const&) = delete;
    GlobalVar& operator=(GlobalVar const&) = delete;
    GlobalVar(GlobalVar&&) = delete;
    GlobalVar& operator=(GlobalVar&&) = delete;

    /// Records the live global value during active recording (deduplicated when `T` is equality comparable).
    bool sync(T const& liveValue) {
        if constexpr (std::equality_comparable<T>) {
            return channel_.writeIfChanged(liveValue);
        } else {
            return channel_.write(liveValue);
        }
    }

    /// Samples the replayed global value during active replay.
    [[nodiscard]] std::optional<T> sample(float frameAlpha = 0.0f) const {
        auto const pb = state();
        if (!pb || !pb->isReplaying()) {
            return std::nullopt;
        }
        auto const s = channel_.sampleGlobal(pb->interpolatedTick(frameAlpha));
        if (!s) {
            return std::nullopt;
        }
        if (interpolate_ && s->previous) {
            return blend(s->previous->value, s->current.value, s->alpha);
        }
        return s->current.value;
    }

    /// Returns the replayed global value when available, otherwise `liveValue`.
    [[nodiscard]] T resolve(T const& liveValue, float frameAlpha = 0.0f) const {
        if (auto v = sample(frameAlpha)) {
            return std::move(*v);
        }
        return liveValue;
    }

    StateChannel<T>& channel() noexcept { return channel_; }
    StateChannel<T> const& channel() const noexcept { return channel_; }

    bool ensureRegistered() noexcept { return channel_.ensureRegistered(); }
    void unregister() noexcept {
        channel_.unregister();
        lastReplayValue_.reset();
    }
    [[nodiscard]] ChannelStatus status() const noexcept { return channel_.status(); }
    [[nodiscard]] bool isRegistered() const noexcept { return channel_.isRegistered(); }
    [[nodiscard]] std::string const& name() const noexcept { return channel_.name(); }
    [[nodiscard]] uint32_t version() const noexcept { return channel_.version(); }

private:
    StateChannelOptions<T> makeChannelOptions() {
        StateChannelOptions<T> opts{};
        if (onReplayChange_) {
            opts.onRecord = [this](Record<T> const& rec) { handleRecord(rec); };
        }
        if (onReplayChange_ || onReset_) {
            opts.onReset = [this]() { handleReset(); };
        }
        return opts;
    }

    void handleRecord(Record<T> const& rec) {
        if (!onReplayChange_ || rec.actorRuntimeId != kGlobalActorId) {
            return;
        }
        std::optional<T> prev = std::move(lastReplayValue_);
        lastReplayValue_ = rec.value;
        if (!rec.isCatchUp && !rec.isBaseline && prev.has_value()) {
            bool changed = true;
            if constexpr (std::equality_comparable<T>) {
                changed = (*prev != rec.value);
            }
            if (changed) {
                onReplayChange_(*prev, rec.value);
            }
        }
    }

    void handleReset() {
        lastReplayValue_.reset();
        if (onReset_) {
            onReset_();
        }
    }

    // Declared before `channel_` so `channel_` is destroyed (and unregisters) first.
    std::function<void(T const&, T const&)> onReplayChange_;
    std::function<void()> onReset_;
    bool interpolate_ = true;
    std::optional<T> lastReplayValue_{};
    StateChannel<T> channel_;
};

/// Declarative one-shot effect channel with typed payload `T`.
/// Executes the handler live (when `shouldPlayEffects()` is true), records the event during recording,
/// and replays it through the same handler during replay.
/// Static-init safe, non-copyable, and non-movable.
template <class T = void>
class Effect {
public:
    using Handler = std::function<void(int64_t actorId, T const& event)>;
    using Options = EffectOptions;

    Effect(std::string name, Handler handler, EffectOptions options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : Effect(std::move(name), detail::schemaVersion<T>(), std::move(handler), std::move(options)) {}

    Effect(std::string name, uint32_t version, Handler handler, EffectOptions options = {})
        requires detail::CodecWrite<T> && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
        : handler_(std::move(handler))
        , channel_(std::move(name), version, makeChannelOptions(std::move(options))) {}

    ~Effect() = default;

    Effect(Effect const&) = delete;
    Effect& operator=(Effect const&) = delete;
    Effect(Effect&&) = delete;
    Effect& operator=(Effect&&) = delete;

    /// Plays the effect locally (if `shouldPlayEffects()`) and records it for `actorId`.
    bool trigger(int64_t actorId, T const& event) {
        if (handler_ && shouldPlayEffects()) {
            handler_(actorId, event);
        }
        return channel_.write(actorId, event);
    }

    /// Plays the world-global effect locally (if `shouldPlayEffects()`) and records it under `kGlobalActorId`.
    bool triggerGlobal(T const& event) { return trigger(kGlobalActorId, event); }

    /// Records the effect for `actorId` without invoking the local handler.
    bool recordOnly(int64_t actorId, T const& event) { return channel_.write(actorId, event); }

    /// Records the world-global effect without invoking the local handler.
    bool recordOnlyGlobal(T const& event) { return channel_.write(event); }

    EventChannel<T>& channel() noexcept { return channel_; }
    EventChannel<T> const& channel() const noexcept { return channel_; }

    bool ensureRegistered() noexcept { return channel_.ensureRegistered(); }
    void unregister() noexcept { channel_.unregister(); }
    [[nodiscard]] ChannelStatus status() const noexcept { return channel_.status(); }
    [[nodiscard]] bool isRegistered() const noexcept { return channel_.isRegistered(); }
    [[nodiscard]] std::string const& name() const noexcept { return channel_.name(); }
    [[nodiscard]] uint32_t version() const noexcept { return channel_.version(); }

private:
    EventChannelOptions<T> makeChannelOptions(EffectOptions&& options) {
        EventChannelOptions<T> opts{};
        opts.onEvent = [this](Record<T> const& rec) {
            if (handler_) {
                handler_(rec.actorRuntimeId, rec.value);
            }
        };
        opts.onReset = std::move(options.onReset);
        opts.deliverCatchUp = options.deliverCatchUp;
        opts.retainHistory = options.retainHistory;
        return opts;
    }

    // Declared before `channel_` so `channel_` is destroyed (and unregisters) first.
    Handler handler_;
    EventChannel<T> channel_;
};

/// Payloadless one-shot effect channel specialization (`Effect<void>` / `Effect<>`).
/// Static-init safe, non-copyable, and non-movable.
template <>
class Effect<void> {
public:
    using Handler = std::function<void(int64_t actorId)>;
    using Options = EffectOptions;

    Effect(std::string name, Handler handler, EffectOptions options = {})
        : Effect(std::move(name), 1u, std::move(handler), std::move(options)) {}

    Effect(std::string name, uint32_t version, Handler handler, EffectOptions options = {})
        : handler_(std::move(handler))
        , channel_(std::move(name), version, makeChannelOptions(std::move(options))) {}

    ~Effect() = default;

    Effect(Effect const&) = delete;
    Effect& operator=(Effect const&) = delete;
    Effect(Effect&&) = delete;
    Effect& operator=(Effect&&) = delete;

    /// Plays the effect locally (if `shouldPlayEffects()`) and records it for `actorId`.
    bool trigger(int64_t actorId) {
        if (handler_ && shouldPlayEffects()) {
            handler_(actorId);
        }
        return channel_.write(actorId, detail::EmptyPayload{});
    }

    /// Plays the world-global effect locally (if `shouldPlayEffects()`) and records it under `kGlobalActorId`.
    bool triggerGlobal() { return trigger(kGlobalActorId); }

    /// Records the effect for `actorId` without invoking the local handler.
    bool recordOnly(int64_t actorId) { return channel_.write(actorId, detail::EmptyPayload{}); }

    /// Records the world-global effect without invoking the local handler.
    bool recordOnlyGlobal() { return channel_.write(detail::EmptyPayload{}); }

    EventChannel<detail::EmptyPayload>& channel() noexcept { return channel_; }
    EventChannel<detail::EmptyPayload> const& channel() const noexcept { return channel_; }

    bool ensureRegistered() noexcept { return channel_.ensureRegistered(); }
    void unregister() noexcept { channel_.unregister(); }
    [[nodiscard]] ChannelStatus status() const noexcept { return channel_.status(); }
    [[nodiscard]] bool isRegistered() const noexcept { return channel_.isRegistered(); }
    [[nodiscard]] std::string const& name() const noexcept { return channel_.name(); }
    [[nodiscard]] uint32_t version() const noexcept { return channel_.version(); }

private:
    EventChannelOptions<detail::EmptyPayload> makeChannelOptions(EffectOptions&& options) {
        EventChannelOptions<detail::EmptyPayload> opts{};
        opts.onEvent = [this](Record<detail::EmptyPayload> const& rec) {
            if (handler_) {
                handler_(rec.actorRuntimeId);
            }
        };
        opts.onReset = std::move(options.onReset);
        opts.deliverCatchUp = options.deliverCatchUp;
        opts.retainHistory = options.retainHistory;
        return opts;
    }

    // Declared before `channel_` so `channel_` is destroyed (and unregisters) first.
    Handler handler_;
    EventChannel<detail::EmptyPayload> channel_;
};

/// Thread-safe snapshot bridge from the client thread to render / background threads.
/// Uses a lock-free atomic-word seqlock when `T` is trivially copyable and default constructible,
/// falling back to a mutex-guarded slot otherwise.
template <class T>
class RenderMirror {
public:
    static constexpr bool kLockFree = std::is_trivially_copyable_v<T> && std::is_default_constructible_v<T>;

    RenderMirror() = default;

    explicit RenderMirror(T initial) { publish(initial); }

    ~RenderMirror() = default;

    RenderMirror(RenderMirror const&) = delete;
    RenderMirror& operator=(RenderMirror const&) = delete;
    RenderMirror(RenderMirror&&) = delete;
    RenderMirror& operator=(RenderMirror&&) = delete;

    /// Publishes a new snapshot visible to all reader threads and increments `version()`.
    void publish(T const& value) { storage_.publish(value); }

    /// Clears the published snapshot and increments `version()`.
    void clear() { storage_.clear(); }

    /// True if a snapshot is currently published.
    [[nodiscard]] bool hasValue() const noexcept { return storage_.hasValue(); }

    /// Loads the latest published snapshot, or `T{}` if none is published.
    [[nodiscard]] T load() const
        requires std::is_default_constructible_v<T>
    {
        if (auto v = storage_.tryLoad()) {
            return std::move(*v);
        }
        return T{};
    }

    /// Loads the latest published snapshot, or `std::nullopt` if none is published / cleared.
    [[nodiscard]] std::optional<T> tryLoad() const { return storage_.tryLoad(); }

    /// Monotonically incremented on each `publish()` or `clear()`.
    [[nodiscard]] uint64_t version() const noexcept { return storage_.version(); }

private:
    struct LockFreeStorage {
        static constexpr size_t kWordCount = (sizeof(T) + sizeof(uint64_t) - 1) / sizeof(uint64_t);

        void publish(T const& value) noexcept {
            uint64_t const s = seq_.load(std::memory_order_relaxed);
            seq_.store(s + 1, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);

            uint64_t local[kWordCount]{};
            std::memcpy(local, &value, sizeof(T));
            for (size_t i = 0; i < kWordCount; ++i) {
                words_[i].store(local[i], std::memory_order_relaxed);
            }
            hasValue_.store(1u, std::memory_order_relaxed);

            seq_.store(s + 2, std::memory_order_release);
        }

        void clear() noexcept {
            uint64_t const s = seq_.load(std::memory_order_relaxed);
            seq_.store(s + 1, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);

            hasValue_.store(0u, std::memory_order_relaxed);

            seq_.store(s + 2, std::memory_order_release);
        }

        bool hasValue() const noexcept {
            for (;;) {
                uint64_t const s1 = seq_.load(std::memory_order_acquire);
                if ((s1 & 1u) != 0) {
                    continue;
                }
                uint8_t const present = hasValue_.load(std::memory_order_relaxed);
                std::atomic_thread_fence(std::memory_order_acquire);
                uint64_t const s2 = seq_.load(std::memory_order_relaxed);
                if (s1 == s2) {
                    return present != 0;
                }
            }
        }

        std::optional<T> tryLoad() const noexcept {
            for (;;) {
                uint64_t const s1 = seq_.load(std::memory_order_acquire);
                if ((s1 & 1u) != 0) {
                    continue;
                }
                uint8_t const present = hasValue_.load(std::memory_order_relaxed);
                uint64_t local[kWordCount]{};
                if (present != 0) {
                    for (size_t i = 0; i < kWordCount; ++i) {
                        local[i] = words_[i].load(std::memory_order_relaxed);
                    }
                }
                std::atomic_thread_fence(std::memory_order_acquire);
                uint64_t const s2 = seq_.load(std::memory_order_relaxed);
                if (s1 == s2) {
                    if (present == 0) {
                        return std::nullopt;
                    }
                    T out{};
                    std::memcpy(&out, local, sizeof(T));
                    return out;
                }
            }
        }

        uint64_t version() const noexcept { return seq_.load(std::memory_order_acquire) / 2; }

        std::atomic<uint64_t> seq_{0};
        std::atomic<uint8_t> hasValue_{0};
        std::atomic<uint64_t> words_[kWordCount]{};
    };

    struct MutexStorage {
        void publish(T const& value) {
            std::scoped_lock lock(mutex_);
            value_.emplace(value);
            hasValue_.store(1u, std::memory_order_release);
            version_.fetch_add(1, std::memory_order_release);
        }

        void clear() {
            std::scoped_lock lock(mutex_);
            value_.reset();
            hasValue_.store(0u, std::memory_order_release);
            version_.fetch_add(1, std::memory_order_release);
        }

        bool hasValue() const noexcept { return hasValue_.load(std::memory_order_acquire) != 0; }

        std::optional<T> tryLoad() const {
            std::scoped_lock lock(mutex_);
            return value_;
        }

        uint64_t version() const noexcept { return version_.load(std::memory_order_acquire); }

        mutable std::mutex mutex_{};
        std::optional<T> value_{};
        std::atomic<uint8_t> hasValue_{0};
        std::atomic<uint64_t> version_{0};
    };

    std::conditional_t<kLockFree, LockFreeStorage, MutexStorage> storage_{};
};

} // namespace playback::sdk

#endif // PLAYBACK_SDK_SYNC_HPP
