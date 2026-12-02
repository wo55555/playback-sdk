#pragma once

#include "playback.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace playback::sdk::testing {

struct CapturedWrite {
    std::string channel;
    int64_t tick = 0;
    int64_t actor = 0;
    uint32_t channelVersion = 0;
    std::vector<uint8_t> bytes;
};

// In-process fake implementing the 4 C ABI functions via detail::setApiOverride (RAII).
class FakePlayback {
public:
    FakePlayback() noexcept {
        state_.apiVersion = PLAYBACK_COMPAT_API_VERSION;
        prevInstance_ = activeInstance();
        prevOverride_ = detail::apiOverride();
        activeInstance() = this;
        refreshApi();
        detail::setApiOverride(&api_);
        prevHooks_ = detail::runtimeHooksOverride();
        hooks_ = {&cShutdownInProgress, &cPlaybackLoaded};
        detail::setRuntimeHooksOverride(&hooks_);
    }

    ~FakePlayback() noexcept {
        detail::setRuntimeHooksOverride(prevHooks_);
        detail::setApiOverride(prevOverride_);
        activeInstance() = prevInstance_;
    }

    FakePlayback(FakePlayback const&) = delete;
    FakePlayback& operator=(FakePlayback const&) = delete;
    FakePlayback(FakePlayback&&) = delete;
    FakePlayback& operator=(FakePlayback&&) = delete;

    State& state() noexcept { return state_; }
    State const& state() const noexcept { return state_; }

    void setState(State const& s) noexcept {
        state_ = s;
        if (state_.apiVersion == 0) {
            state_.apiVersion = PLAYBACK_COMPAT_API_VERSION;
        }
    }

    void setRecording(bool active, bool paused = false) noexcept {
        state_.isRecording = active;
        state_.isRecordingPaused = paused;
    }

    void setReplay(bool active, bool paused = false) noexcept {
        state_.isReplayActive = active;
        state_.isReplayPaused = paused;
    }

    // Sets both the playhead (currentTick) and the world tick (replayClockTick).
    void setCurrentTick(int64_t tick) noexcept {
        state_.replayClockTick = tick;
        state_.currentTick = static_cast<int32_t>(tick);
        if (static_cast<int64_t>(state_.currentTick) == tick) {
            writeTickOverride_.reset();
        } else {
            writeTickOverride_ = tick;
        }
    }

    // Simulates an older Playback that only knows the first `size` bytes of PlaybackCompatState
    // (80 = before isCatchingUp); nullopt restores the full struct.
    void setReportedStateSize(std::optional<uint32_t> size) noexcept {
        reportedStateSize_ = size;
    }

    // Simulate process exit or an unloaded playback.dll; Channel then skips unregistering.
    void setShutdownInProgress(bool shuttingDown) noexcept {
        shutdownInProgress_ = shuttingDown;
    }

    void setPlaybackModuleLoaded(bool loaded) noexcept {
        playbackModuleLoaded_ = loaded;
    }

    void setReplayPartial(std::optional<float> partial) noexcept {
        state_.hasReplayPartial = partial.has_value();
        state_.replayPartial = partial.value_or(0.0f);
    }

    // Like Playback, captures writes made with the live player's id under the replay's player id.
    void setLocalPlayer(int64_t liveRuntimeId, int64_t replayRuntimeId) noexcept {
        localPlayer_ = LocalPlayer{liveRuntimeId, replayRuntimeId};
        state_.recordedPlayerRuntimeId = replayRuntimeId;
    }

    void setLoaded(bool loaded) noexcept {
        loaded_ = loaded;
        refreshApi();
    }

    void setSupported(bool supported) noexcept {
        supported_ = supported;
        refreshApi();
    }

    void setRejectRegistrations(bool reject) noexcept {
        rejectRegistrations_ = reject;
    }

    bool deliver(
        std::string_view channelName,
        int64_t tick,
        int64_t actorRuntimeId,
        uint32_t channelVersion,
        std::span<uint8_t const> bytes,
        bool catchUp = false
    ) const {
        auto const* ch = findChannel(channelName);
        if (!ch || !ch->callbacks.onRecord) {
            return false;
        }
        PlaybackModDataRecord rec{};
        rec.structSize = static_cast<uint32_t>(sizeof(PlaybackModDataRecord));
        rec.flags = catchUp ? PLAYBACK_MOD_DATA_FLAG_CATCH_UP : 0u;
        rec.tick = tick;
        rec.actorRuntimeId = actorRuntimeId;
        rec.channelVersion = channelVersion;
        rec.size = static_cast<uint32_t>(bytes.size());
        rec.data = bytes.empty() ? nullptr : bytes.data();
        invokeOnRecord(*ch, rec);
        return true;
    }

    bool deliver(
        std::string_view channelName,
        int64_t tick,
        int64_t actorRuntimeId,
        std::span<uint8_t const> bytes,
        bool catchUp = false
    ) const {
        auto const* ch = findChannel(channelName);
        if (!ch) {
            return false;
        }
        return deliver(channelName, tick, actorRuntimeId, ch->version, bytes, catchUp);
    }

    bool deliverRaw(std::string_view channelName, PlaybackModDataRecord const& rec) const {
        auto const* ch = findChannel(channelName);
        if (!ch || !ch->callbacks.onRecord) {
            return false;
        }
        invokeOnRecord(*ch, rec);
        return true;
    }

    void reset() const {
        auto snapshot = channels_;
        for (auto const& ch : snapshot) {
            if (ch.callbacks.onReset) {
                ch.callbacks.onReset(ch.callbacks.userData);
            }
        }
    }

    void replayAll(bool catchUp = false) const {
        auto const count = writes_.size();
        for (size_t i = 0; i < count; ++i) {
            auto const& w = writes_[i];
            deliver(w.channel, w.tick, w.actor, w.channelVersion, w.bytes, catchUp);
        }
    }

    // Real replay order: delivers the records written at the current replay clock tick N, then moves the
    // clock to N + 1. Frames rendered afterwards (replayTick in [N, N + 1)) see records up to N.
    void advanceTick(bool catchUp = false) {
        auto const tick = state_.replayClockTick;
        for (auto const& w : writes_) {
            if (w.tick == tick) {
                deliver(w.channel, w.tick, w.actor, w.channelVersion, w.bytes, catchUp);
            }
        }
        setCurrentTick(tick + 1);
    }

    std::vector<CapturedWrite> const& writes() const noexcept { return writes_; }
    void clearWrites() noexcept { writes_.clear(); }
    size_t registeredChannelCount() const noexcept { return channels_.size(); }

    bool isChannelRegistered(std::string_view name) const noexcept {
        return findChannel(name) != nullptr;
    }

private:
    struct LocalPlayer {
        int64_t liveRuntimeId = 0;
        int64_t replayRuntimeId = 0;
    };

    struct RegisteredChannel {
        uint32_t handle = 0;
        std::string name;
        uint32_t version = 0;
        PlaybackModDataCallbacks callbacks{};
    };

    static FakePlayback*& activeInstance() noexcept {
        static FakePlayback* inst = nullptr;
        return inst;
    }

    void refreshApi() noexcept {
        if (!loaded_) {
            api_ = {};
        } else if (!supported_) {
            api_ = {&cGetState, nullptr, nullptr, nullptr};
        } else {
            api_ = {&cGetState, &cRegisterChannel, &cUnregisterChannel, &cWrite};
        }
    }

    RegisteredChannel const* findChannel(std::string_view name) const noexcept {
        for (auto const& ch : channels_) {
            if (ch.name == name) {
                return &ch;
            }
        }
        return nullptr;
    }

    RegisteredChannel const* findChannelByHandle(uint32_t handle) const noexcept {
        for (auto const& ch : channels_) {
            if (ch.handle == handle) {
                return &ch;
            }
        }
        return nullptr;
    }

    // Catch-up records are delivered with isCatchingUp set, as Playback does during a seek.
    void invokeOnRecord(RegisteredChannel const& ch, PlaybackModDataRecord const& rec) const {
        bool const catchUp = (rec.flags & PLAYBACK_MOD_DATA_FLAG_CATCH_UP) != 0;
        bool const prev = deliveringCatchUp_;
        deliveringCatchUp_ = prev || catchUp;
        ch.callbacks.onRecord(ch.callbacks.userData, &rec);
        deliveringCatchUp_ = prev;
    }

    int64_t currentWriteTick() const noexcept {
        return writeTickOverride_.value_or(static_cast<int64_t>(state_.currentTick));
    }

    static bool cShutdownInProgress() noexcept {
        auto* self = activeInstance();
        return self && self->shutdownInProgress_;
    }

    static bool cPlaybackLoaded() noexcept {
        auto* self = activeInstance();
        return self && self->playbackModuleLoaded_;
    }

    static bool cGetState(PlaybackCompatState* out) {
        auto* self = activeInstance();
        if (!self || !self->loaded_ || !out || out->structSize < sizeof(uint32_t) * 2) {
            return false;
        }
        uint32_t const callerSize = out->structSize;
        PlaybackCompatState full{};
        full.structSize = callerSize;
        full.apiVersion = self->state_.apiVersion;
        full.isRecording = self->state_.isRecording ? 1u : 0u;
        full.isRecordingPaused = self->state_.isRecordingPaused ? 1u : 0u;
        full.isReplayActive = self->state_.isReplayActive ? 1u : 0u;
        full.isReplayPaused = self->state_.isReplayPaused ? 1u : 0u;
        full.isExporting = self->state_.isExporting ? 1u : 0u;
        full.isPreviewing = self->state_.isPreviewing ? 1u : 0u;
        full.isFirstPersonFollow = self->state_.isFirstPersonFollow ? 1u : 0u;
        full.isThirdPersonFollow = self->state_.isThirdPersonFollow ? 1u : 0u;
        full.isFreecam = self->state_.isFreecam ? 1u : 0u;
        full.shouldShowModHud = self->state_.shouldShowModHud ? 1u : 0u;
        full.isHideHudActive = self->state_.isHideHudActive ? 1u : 0u;
        full.hasReplayPartial = self->state_.hasReplayPartial ? 1u : 0u;
        full.currentTick = self->state_.currentTick;
        full.totalTicks = self->state_.totalTicks;
        full.replaySpeed = self->state_.replaySpeed;
        full.replayPartial = self->state_.replayPartial;
        full.replayTimeSeconds = self->state_.replayTimeSeconds;
        full.followedActorRuntimeId = self->state_.followedActorRuntimeId;
        full.recordedPlayerRuntimeId = self->state_.recordedPlayerRuntimeId;
        full.seekGeneration = self->state_.seekGeneration;
        full.replayClockTick = self->state_.replayClockTick;
        full.isCatchingUp = (self->state_.isCatchingUp || self->deliveringCatchUp_) ? 1u : 0u;

        size_t const supported = self->reportedStateSize_.value_or(sizeof(PlaybackCompatState));
        size_t const copySize = (std::min)({static_cast<size_t>(callerSize), sizeof(PlaybackCompatState), supported});
        full.structSize = static_cast<uint32_t>(copySize);
        std::memcpy(out, &full, copySize);
        return true;
    }

    static uint32_t cRegisterChannel(
        char const* name,
        uint32_t version,
        PlaybackModDataCallbacks const* callbacks
    ) {
        auto* self = activeInstance();
        if (!self || !self->loaded_ || !self->supported_ || self->rejectRegistrations_) {
            return 0;
        }
        if (!name || name[0] == '\0') {
            return 0;
        }
        size_t const len = std::strlen(name);
        if (len > PLAYBACK_MOD_DATA_MAX_NAME_LENGTH) {
            return 0;
        }
        if (!callbacks || callbacks->structSize < sizeof(PlaybackModDataCallbacks)) {
            return 0;
        }
        if (self->findChannel(std::string_view(name, len)) != nullptr) {
            return 0;
        }
        uint32_t const handle = ++self->nextHandle_;
        self->channels_.push_back(RegisteredChannel{handle, std::string(name, len), version, *callbacks});
        return handle;
    }

    static void cUnregisterChannel(uint32_t handle) {
        auto* self = activeInstance();
        if (!self || handle == 0) {
            return;
        }
        std::erase_if(self->channels_, [handle](RegisteredChannel const& ch) { return ch.handle == handle; });
    }

    static bool cWrite(uint32_t handle, int64_t actorRuntimeId, void const* data, uint32_t size) {
        auto* self = activeInstance();
        if (!self || !self->loaded_ || !self->supported_) {
            return false;
        }
        if (!self->state_.isRecording || self->state_.isRecordingPaused) {
            return false;
        }
        if (size > PLAYBACK_MOD_DATA_MAX_RECORD_SIZE || (size > 0 && !data)) {
            return false;
        }
        auto const* ch = self->findChannelByHandle(handle);
        if (!ch) {
            return false;
        }
        std::vector<uint8_t> bytes;
        if (size > 0) {
            auto const* ptr = static_cast<uint8_t const*>(data);
            bytes.assign(ptr, ptr + size);
        }
        self->writes_.push_back(CapturedWrite{
            ch->name,
            self->currentWriteTick(),
            (self->localPlayer_ && actorRuntimeId == self->localPlayer_->liveRuntimeId)
                ? self->localPlayer_->replayRuntimeId
                : actorRuntimeId,
            ch->version,
            std::move(bytes),
        });
        return true;
    }

    FakePlayback* prevInstance_ = nullptr;
    detail::Api const* prevOverride_ = nullptr;
    detail::Api api_{};
    detail::RuntimeHooks const* prevHooks_ = nullptr;
    detail::RuntimeHooks hooks_{};
    bool shutdownInProgress_ = false;
    bool playbackModuleLoaded_ = true;

    State state_{};
    std::optional<int64_t> writeTickOverride_{};
    std::optional<LocalPlayer> localPlayer_{};
    std::optional<uint32_t> reportedStateSize_{};
    mutable bool deliveringCatchUp_ = false;
    bool loaded_ = true;
    bool supported_ = true;
    bool rejectRegistrations_ = false;
    uint32_t nextHandle_ = 0;
    std::vector<RegisteredChannel> channels_{};
    std::vector<CapturedWrite> writes_{};
};

} // namespace playback::sdk::testing
