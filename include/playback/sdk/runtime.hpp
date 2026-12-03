#pragma once
#ifndef PLAYBACK_SDK_RUNTIME_HPP
#define PLAYBACK_SDK_RUNTIME_HPP

#include "playback.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// Playback SDK L2 runtime helpers (C++20):
// - Policy queries (runMode, shouldRenderModHud, shouldPlayEffects, allowsPlayerInput,
//   allowsCameraControl, viewActorId) are pure read-only, lock-free, and thread-safe.
// - TimelineClock is per-consumer stateful with no shared globals, so any thread may own an instance.
// - SessionSubscription, observeSession(), and tick() run on the Minecraft client thread.
namespace playback::sdk {

/// High-level Playback runtime mode derived from `State`.
enum class RunMode : uint8_t {
    /// Normal gameplay with neither recording nor replay active (or Playback absent).
    Live,
    /// Actively recording gameplay.
    Recording,
    /// Recording session is active but paused.
    RecordingPaused,
    /// Replaying a recorded session in the editor.
    Replay,
    /// Replay session is loaded and paused.
    ReplayPaused,
    /// Replay editor camera/timeline preview is active.
    Preview,
    /// Exporting video or frames from a replay session.
    Exporting,
};

/// Maps a Playback `State` snapshot to its high-level `RunMode`.
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline RunMode runMode(State const& s) noexcept {
    if (s.isExporting()) {
        return RunMode::Exporting;
    }
    if (s.isReplaying()) {
        if (s.isCameraPreviewing()) {
            return RunMode::Preview;
        }
        if (s.isReplayPaused()) {
            return RunMode::ReplayPaused;
        }
        return RunMode::Replay;
    }
    if (s.isRecording()) {
        return s.isRecordingPaused() ? RunMode::RecordingPaused : RunMode::Recording;
    }
    return RunMode::Live;
}

/// Queries the current `RunMode`, returning `RunMode::Live` when Playback is absent.
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline RunMode runMode() noexcept {
    auto const s = state();
    return s ? runMode(*s) : RunMode::Live;
}

/// Returns true when third-party mod HUD overlays should be rendered for `s`.
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline bool shouldRenderModHud(State const& s) noexcept {
    return s.shouldShowModHud();
}

/// Returns true when third-party mod HUD overlays should be rendered (defaults to true when Playback is absent).
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline bool shouldRenderModHud() noexcept {
    auto const s = state();
    return s ? shouldRenderModHud(*s) : true;
}

/// Returns true when one-shot visual/audio effects (sounds, particles, flashes) should play for `s`.
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline bool shouldPlayEffects(State const& s) noexcept {
    return !s.isCatchingUp();
}

/// Returns true when one-shot effects should play (defaults to true when Playback is absent).
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline bool shouldPlayEffects() noexcept {
    auto const s = state();
    return s ? shouldPlayEffects(*s) : true;
}

/// Returns true when live player gameplay input is allowed for `s`.
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline bool allowsPlayerInput(State const& s) noexcept {
    return !s.isReplaying() && !s.isExporting();
}

/// Returns true when live player gameplay input is allowed (defaults to true when Playback is absent).
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline bool allowsPlayerInput() noexcept {
    auto const s = state();
    return s ? allowsPlayerInput(*s) : true;
}

/// Returns true when a mod may directly control the player camera for `s`.
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline bool allowsCameraControl(State const& s) noexcept {
    return !s.isReplaying() && !s.isExporting() && !s.isCameraPreviewing();
}

/// Returns true when a mod may directly control the player camera (defaults to true when Playback is absent).
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline bool allowsCameraControl() noexcept {
    auto const s = state();
    return s ? allowsCameraControl(*s) : true;
}

/// Returns the actor runtime ID currently viewed by the camera for `s`.
/// Outside replay, returns `liveLocalActorId`. During first- or third-person replay, returns
/// `s.followedActorRuntimeId`. During freecam or when no actor is followed, returns `0`.
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline int64_t viewActorId(State const& s, int64_t liveLocalActorId) noexcept {
    if (!s.isReplaying()) {
        return liveLocalActorId;
    }
    if (s.isFirstPerson() || s.isThirdPerson()) {
        return s.followedActorRuntimeId;
    }
    return 0;
}

/// Returns the actor runtime ID currently viewed by the camera, falling back to `liveLocalActorId`
/// when Playback is absent.
/// Pure read-only, lock-free, and thread-safe.
[[nodiscard]] inline int64_t viewActorId(int64_t liveLocalActorId) noexcept {
    auto const s = state();
    return s ? viewActorId(*s, liveLocalActorId) : liveLocalActorId;
}

/// Output of a single `TimelineClock::advance()` step.
struct ClockStep {
    /// Continuous clock position in seconds (live accumulated seconds outside replay, replay timeline seconds in replay).
    double timeSeconds = 0.0;
    /// Continuous 0-based replay timeline tick (`0.0` outside replay).
    double tick = 0.0;
    /// Non-negative elapsed delta seconds for this step (`0.0f` when paused or on timeline discontinuities).
    float dtSeconds = 0.0f;
    /// Effective timeline speed multiplier (`1.0f` outside replay, `0.0f` when paused in replay).
    float speed = 1.0f;
    /// True when this step was computed from an active replay timeline.
    bool inReplay = false;
    /// True when replay playback is paused.
    bool paused = false;
    /// True on timeline discontinuities (entering/exiting replay, seek, backward step, or catch-up).
    bool jumped = false;
};

/// Unified per-consumer clock that smoothly tracks real time in live gameplay and Playback timeline time during replay.
/// Holds no shared global state; each consumer or thread may own an independent instance.
class TimelineClock {
public:
    /// Minecraft simulation tick rate (20 ticks per second).
    static constexpr double kTicksPerSecond = 20.0;
    /// Duration of one simulation tick in seconds (0.05 s).
    static constexpr double kSecondsPerTick = 0.05;

    TimelineClock() noexcept = default;

    /// Advances the clock using an explicit `State` snapshot, sub-tick `frameAlpha`, and wall-clock `realDtSeconds`.
    [[nodiscard]] ClockStep advance(
        std::optional<State> const& pbState,
        float frameAlpha,
        float realDtSeconds
    ) noexcept {
        float const safeDt = (std::isfinite(realDtSeconds) && realDtSeconds > 0.0f) ? realDtSeconds : 0.0f;
        bool const inReplay = pbState.has_value() && pbState->isReplaying();

        if (!inReplay) {
            bool const jumped = initialized_ && lastInReplay_;
            float const dt = jumped ? 0.0f : safeDt;
            liveTimeSeconds_ += static_cast<double>(dt);
            initialized_ = true;
            lastInReplay_ = false;
            return ClockStep{liveTimeSeconds_, 0.0, dt, 1.0f, false, false, jumped};
        }

        double const replayTick = pbState->interpolatedTick(frameAlpha);
        double const replayTime = replayTick * kSecondsPerTick;
        bool const paused = pbState->isReplayPaused();
        float const rawSpeed = pbState->replaySpeed;
        float const speed = paused ? 0.0f : ((std::isfinite(rawSpeed) && rawSpeed >= 0.0f) ? rawSpeed : 1.0f);

        bool const enteringReplay = !initialized_ || !lastInReplay_;
        bool const seekChanged = !enteringReplay && pbState->seekGeneration != lastSeekGeneration_;
        bool const wentBackward = !enteringReplay && (replayTime < lastReplayTimeSeconds_ - 1e-4);
        bool const catchingUp = pbState->isCatchingUp();
        bool const jumped = enteringReplay || seekChanged || wentBackward || catchingUp;

        float dt = 0.0f;
        if (!jumped && !paused && replayTime > lastReplayTimeSeconds_) {
            dt = static_cast<float>(replayTime - lastReplayTimeSeconds_);
        }

        initialized_ = true;
        lastInReplay_ = true;
        lastReplayTimeSeconds_ = replayTime;
        lastSeekGeneration_ = pbState->seekGeneration;
        return ClockStep{replayTime, replayTick, dt, speed, true, paused, jumped};
    }

    /// Advances the clock by querying the current global Playback `state()`.
    [[nodiscard]] ClockStep advance(float frameAlpha, float realDtSeconds) noexcept {
        return advance(state(), frameAlpha, realDtSeconds);
    }

    /// Resets the clock to its initial uninitialized state.
    void reset() noexcept {
        initialized_ = false;
        lastInReplay_ = false;
        liveTimeSeconds_ = 0.0;
        lastReplayTimeSeconds_ = 0.0;
        lastSeekGeneration_ = 0;
    }

private:
    bool initialized_ = false;
    bool lastInReplay_ = false;
    double liveTimeSeconds_ = 0.0;
    double lastReplayTimeSeconds_ = 0.0;
    uint64_t lastSeekGeneration_ = 0;
};

/// Lifecycle callbacks dispatched by `SessionTracker` and `observeSession()`.
/// Unset (`nullptr`) callbacks are ignored.
struct SessionCallbacks {
    std::function<void()> onRecordingStart;
    std::function<void()> onRecordingStop;
    std::function<void()> onReplayEnter;
    std::function<void()> onReplayExit;
    std::function<void(int64_t tick, uint64_t generation)> onSeek;
    std::function<void()> onExportStart;
    std::function<void()> onExportEnd;
    std::function<void(CameraMode previous, CameraMode current)> onCameraModeChange;
    std::function<void(bool visible)> onModHudVisibilityChange;
    std::function<void(RunMode previous, RunMode current)> onRunModeChange;
};

/// Stateful edge-detector that compares successive Playback `State` snapshots and fires `SessionCallbacks`
/// on lifecycle transitions. Static-initialization safe: never queries `state()` in its constructor.
class SessionTracker {
public:
    SessionTracker() noexcept = default;

    /// Compares `current` against the previously observed state, updates internal state, and invokes
    /// any matching callbacks in deterministic order.
    void update(std::optional<State> const& current, SessionCallbacks const& callbacks) {
        bool const nowRec = current.has_value() && current->isRecording();
        bool const nowRep = current.has_value() && current->isReplaying();
        bool const nowExp = current.has_value() && current->isExporting();
        bool const nowHud = current.has_value() ? shouldRenderModHud(*current) : true;
        CameraMode const nowCam = current.has_value() ? current->cameraMode : CameraMode::None;
        RunMode const nowMode = current.has_value() ? runMode(*current) : RunMode::Live;
        uint64_t const nowSeekGen = nowRep ? current->seekGeneration : 0;
        int64_t const nowTick = nowRep ? current->currentTick : 0;

        bool const wasRec = recording_;
        bool const wasRep = replaying_;
        bool const wasExp = exporting_;
        bool const prevHud = modHudVisible_;
        CameraMode const prevCam = cameraMode_;
        RunMode const prevMode = lastRunMode_;
        bool const hadSeekBaseline = hasSeekBaseline_;
        uint64_t const prevSeekGen = lastSeekGen_;

        recording_ = nowRec;
        replaying_ = nowRep;
        exporting_ = nowExp;
        modHudVisible_ = nowHud;
        cameraMode_ = nowCam;
        lastRunMode_ = nowMode;
        hasSeekBaseline_ = nowRep;
        lastSeekGen_ = nowSeekGen;

        if (!wasRec && nowRec) {
            if (callbacks.onRecordingStart) {
                callbacks.onRecordingStart();
            }
        } else if (wasRec && !nowRec) {
            if (callbacks.onRecordingStop) {
                callbacks.onRecordingStop();
            }
        }

        if (!wasRep && nowRep) {
            if (callbacks.onReplayEnter) {
                callbacks.onReplayEnter();
            }
        }

        if (wasRep && nowRep && hadSeekBaseline && nowSeekGen != prevSeekGen) {
            if (callbacks.onSeek) {
                callbacks.onSeek(nowTick, nowSeekGen);
            }
        }

        if (!wasExp && nowExp) {
            if (callbacks.onExportStart) {
                callbacks.onExportStart();
            }
        } else if (wasExp && !nowExp) {
            if (callbacks.onExportEnd) {
                callbacks.onExportEnd();
            }
        }

        if (wasRep && !nowRep) {
            if (callbacks.onReplayExit) {
                callbacks.onReplayExit();
            }
        }

        if (prevCam != nowCam) {
            if (callbacks.onCameraModeChange) {
                callbacks.onCameraModeChange(prevCam, nowCam);
            }
        }

        if (prevHud != nowHud) {
            if (callbacks.onModHudVisibilityChange) {
                callbacks.onModHudVisibilityChange(nowHud);
            }
        }

        if (prevMode != nowMode) {
            if (callbacks.onRunModeChange) {
                callbacks.onRunModeChange(prevMode, nowMode);
            }
        }
    }

    /// Queries the current Playback `state()` and dispatches transitions to `callbacks`.
    void update(SessionCallbacks const& callbacks) {
        update(state(), callbacks);
    }

    /// Resets the tracker back to its initial idle `RunMode::Live` baseline.
    void reset() noexcept {
        recording_ = false;
        replaying_ = false;
        exporting_ = false;
        modHudVisible_ = true;
        cameraMode_ = CameraMode::None;
        lastRunMode_ = RunMode::Live;
        hasSeekBaseline_ = false;
        lastSeekGen_ = 0;
    }

    /// Returns the most recently observed `RunMode`.
    [[nodiscard]] RunMode lastRunMode() const noexcept {
        return lastRunMode_;
    }

private:
    bool recording_ = false;
    bool replaying_ = false;
    bool exporting_ = false;
    bool modHudVisible_ = true;
    CameraMode cameraMode_ = CameraMode::None;
    RunMode lastRunMode_ = RunMode::Live;
    bool hasSeekBaseline_ = false;
    uint64_t lastSeekGen_ = 0;
};

namespace detail {

struct SessionNode : std::enable_shared_from_this<SessionNode> {
    bool active = false;
    SessionCallbacks callbacks;
    SessionTracker tracker;
    SessionNode* prev = nullptr;
    SessionNode* next = nullptr;

    ~SessionNode() {
        unlink();
    }

    static SessionNode*& head() noexcept {
        static SessionNode* first = nullptr;
        return first;
    }

    static SessionNode*& tail() noexcept {
        static SessionNode* last = nullptr;
        return last;
    }

    void link() noexcept {
        if (active) {
            return;
        }
        active = true;
        prev = tail();
        next = nullptr;
        if (prev) {
            prev->next = this;
        } else {
            head() = this;
        }
        tail() = this;
    }

    void unlink() noexcept {
        if (!active) {
            return;
        }
        active = false;
        if (prev) {
            prev->next = next;
        } else {
            head() = next;
        }
        if (next) {
            next->prev = prev;
        } else {
            tail() = prev;
        }
        prev = nullptr;
        next = nullptr;
    }
};

} // namespace detail

class SessionSubscription;

/// Registers a session lifecycle observer driven by `tick()`.
/// Client thread only. Keep the returned `SessionSubscription` alive for as long as callbacks are desired.
[[nodiscard]] inline SessionSubscription observeSession(SessionCallbacks callbacks);

/// RAII handle for a session lifecycle subscription created by `observeSession()`.
/// Move-only; automatically unsubscribes on destruction. Client thread only.
class SessionSubscription {
public:
    SessionSubscription() noexcept = default;

    SessionSubscription(SessionSubscription const&) = delete;
    SessionSubscription& operator=(SessionSubscription const&) = delete;

    SessionSubscription(SessionSubscription&& other) noexcept = default;

    SessionSubscription& operator=(SessionSubscription&& other) noexcept {
        if (this != &other) {
            unsubscribe();
            node_ = std::move(other.node_);
        }
        return *this;
    }

    ~SessionSubscription() {
        unsubscribe();
    }

    /// Returns true if this handle currently holds an active subscription.
    [[nodiscard]] bool active() const noexcept {
        return node_ != nullptr && node_->active;
    }

    /// Unregisters this subscription immediately; safe to call multiple times or from inside a callback.
    void unsubscribe() noexcept {
        if (node_) {
            node_->unlink();
            node_.reset();
        }
    }

private:
    friend SessionSubscription observeSession(SessionCallbacks callbacks);

    explicit SessionSubscription(std::shared_ptr<detail::SessionNode> node) noexcept
        : node_(std::move(node)) {}

    std::shared_ptr<detail::SessionNode> node_;
};

[[nodiscard]] inline SessionSubscription observeSession(SessionCallbacks callbacks) {
    auto node = std::make_shared<detail::SessionNode>();
    node->callbacks = std::move(callbacks);
    node->link();
    return SessionSubscription(std::move(node));
}

/// Client-tick entry point: lazily registers pending SDK channels and dispatches Playback session
/// lifecycle callbacks to all active `observeSession()` subscribers.
/// Client thread only; never call from background or render threads.
inline void tick() {
    registerPendingChannels();
    auto const current = state();

    std::vector<std::shared_ptr<detail::SessionNode>> snapshot;
    for (detail::SessionNode* node = detail::SessionNode::head(); node != nullptr; node = node->next) {
        if (auto locked = node->weak_from_this().lock()) {
            snapshot.push_back(std::move(locked));
        }
    }

    for (auto const& node : snapshot) {
        if (node->active) {
            node->tracker.update(current, node->callbacks);
        }
    }
}

} // namespace playback::sdk

#endif // PLAYBACK_SDK_RUNTIME_HPP
