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
