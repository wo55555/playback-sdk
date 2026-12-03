// Include abi.h first to verify playback.hpp cleanly shares the include guard.
#include "playback/sdk/abi.h"
#include "playback/sdk/playback.hpp"
#include "playback/sdk/testing.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

// Exact V1 C ABI layout & constant assertions (zero padding in PlaybackState).
static_assert(PLAYBACK_API_VERSION == 1u);
static_assert(PLAYBACK_MOD_DATA_MAX_NAME_LENGTH == 64u);
static_assert(PLAYBACK_MOD_DATA_MAX_RECORD_SIZE == 16384u);
static_assert(offsetof(PlaybackState, structSize) == 0);
static_assert(offsetof(PlaybackState, apiVersion) == 4);
static_assert(offsetof(PlaybackState, flags) == 8);
static_assert(offsetof(PlaybackState, cameraMode) == 12);
static_assert(offsetof(PlaybackState, playheadTick) == 16);
static_assert(offsetof(PlaybackState, totalTicks) == 20);
static_assert(offsetof(PlaybackState, replaySpeed) == 24);
static_assert(offsetof(PlaybackState, tickAlpha) == 28);
static_assert(offsetof(PlaybackState, replayTimeSeconds) == 32);
static_assert(offsetof(PlaybackState, currentTick) == 40);
static_assert(offsetof(PlaybackState, followedActorRuntimeId) == 48);
static_assert(offsetof(PlaybackState, recordedPlayerRuntimeId) == 56);
static_assert(offsetof(PlaybackState, seekGeneration) == 64);
static_assert(sizeof(PlaybackState) == 72);

static_assert(PLAYBACK_CHANNEL_STATE == 0u);
static_assert(PLAYBACK_CHANNEL_EVENT == 1u);
static_assert(PLAYBACK_RECORD_NONE == 0u);
static_assert(PLAYBACK_RECORD_CATCH_UP == 1u);
static_assert(PLAYBACK_RECORD_BASELINE == 2u);
static_assert(playback::sdk::kGlobalActorId == 0);
static_assert(std::is_same_v<playback::sdk::StateChannel<int>::Options, playback::sdk::StateChannelOptions<int>>);
static_assert(std::is_same_v<playback::sdk::EventChannel<int>::Options, playback::sdk::EventChannelOptions<int>>);

namespace {

int gPassed = 0;
int gFailed = 0;

#define CHECK(expr)                                                                                  \
    do {                                                                                             \
        if (expr) {                                                                                  \
            ++gPassed;                                                                               \
        } else {                                                                                     \
            ++gFailed;                                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                     \
        }                                                                                            \
    } while (false)

struct TestClock {
    static inline playback::sdk::detail::Clock::time_point current =
        playback::sdk::detail::Clock::time_point{std::chrono::seconds(100)};

    static playback::sdk::detail::Clock::time_point now() noexcept { return current; }

    struct Guard {
        explicit Guard(std::chrono::milliseconds start = std::chrono::seconds(100)) noexcept {
            current = playback::sdk::detail::Clock::time_point{start};
            playback::sdk::detail::setClockOverride(&TestClock::now);
        }
        ~Guard() noexcept { playback::sdk::detail::setClockOverride(nullptr); }
    };

    static void advance(std::chrono::milliseconds delta) noexcept { current += delta; }
};

struct SamplePayload {
    bool flag = false;
    int32_t count = 0;
    float ratio = 0.0f;
    std::string label;
    std::vector<uint8_t> extra;

    bool operator==(SamplePayload const&) const = default;
};

struct NonComparablePayload {
    int32_t value = 0;
};

struct MigratedPayload {
    int32_t count = 0;
    float scale = 1.0f;

    bool operator==(MigratedPayload const&) const = default;
};

struct BothReadsPayload {
    int32_t via = 0;
};

struct SoundEvent {
    std::string sound;
    float volume = 1.0f;

    bool operator==(SoundEvent const&) const = default;
};

struct ThrowingCodecPayload {
    int32_t value = 0;
};

} // namespace

template <>
struct playback::sdk::Codec<SamplePayload> {
    static void write(Writer& w, SamplePayload const& v) {
        w.boolean(v.flag);
        w.i32(v.count);
        w.f32(v.ratio);
        w.string(v.label);
        w.bytes(v.extra);
    }

    static bool read(Reader& r, SamplePayload& out) {
        out.flag = r.boolean();
        out.count = r.i32();
        out.ratio = r.f32();
        out.label = r.string();
        out.extra = r.bytes();
        return r.ok();
    }
};

template <>
struct playback::sdk::Codec<NonComparablePayload> {
    static void write(Writer& w, NonComparablePayload const& v) { w.i32(v.value); }
    static bool read(Reader& r, NonComparablePayload& out) {
        out.value = r.i32();
        return r.ok();
    }
};

template <>
struct playback::sdk::Codec<MigratedPayload> {
    static void write(Writer& w, MigratedPayload const& v) {
        w.i32(v.count);
        w.f32(v.scale);
    }

    static bool read(Reader& r, MigratedPayload& out, uint32_t recordedVersion) {
        if (recordedVersion == 1) {
            out.count = r.i16();
            out.scale = 1.0f;
            return r.ok();
        }
        if (recordedVersion == 2) {
            out.count = r.i32();
            out.scale = r.f32();
            return r.ok();
        }
        return false;
    }
};

template <>
struct playback::sdk::Codec<BothReadsPayload> {
    static void write(Writer& w, BothReadsPayload const&) { w.u8(0); }

    static bool read(Reader& r, BothReadsPayload& out) {
        (void)r.u8();
        out.via = 2;
        return r.ok();
    }

    static bool read(Reader& r, BothReadsPayload& out, uint32_t) {
        (void)r.u8();
        out.via = 3;
        return r.ok();
    }
};

template <>
struct playback::sdk::Codec<SoundEvent> {
    static void write(Writer& w, SoundEvent const& v) {
        w.string(v.sound);
        w.f32(v.volume);
    }

    static bool read(Reader& r, SoundEvent& out) {
        out.sound = r.string();
        out.volume = r.f32();
        return r.ok();
    }
};

template <>
struct playback::sdk::Codec<ThrowingCodecPayload> {
    static void write(Writer& w, ThrowingCodecPayload const& v) { w.i32(v.value); }
    static bool read(Reader& r, ThrowingCodecPayload& out) {
        (void)r;
        (void)out;
        throw std::runtime_error("boom Codec::read");
    }
};

namespace {

using namespace playback::sdk;
using playback::sdk::testing::FakePlayback;

std::vector<uint8_t> encodeSample(SamplePayload const& p) {
    Writer w;
    Codec<SamplePayload>::write(w, p);
    return {w.data(), w.data() + w.size()};
}

std::vector<uint8_t> encodeMigratedV1(int16_t count) {
    Writer w;
    w.i16(count);
    return {w.data(), w.data() + w.size()};
}

std::vector<uint8_t> encodeMigratedV2(int32_t count, float scale) {
    Writer w;
    w.i32(count);
    w.f32(scale);
    return {w.data(), w.data() + w.size()};
}

std::vector<uint8_t> encodeEvent(SoundEvent const& e) {
    Writer w;
    Codec<SoundEvent>::write(w, e);
    return {w.data(), w.data() + w.size()};
}

void testStateFlagsCameraModeAndInterpolatedTick() {
    {
        FakePlayback fake;
        fake.setLoaded(false);
        CHECK(!available());
        CHECK(!state().has_value());
        CHECK(!isRecording());
        CHECK(!isReplaying());
        CHECK(!isCatchingUp());
    }

    FakePlayback fake;
    CHECK(available());

    fake.setRecording(true, false);
    fake.setReplay(true, true);
    fake.setExporting(true);
    fake.setPreviewing(true);
    fake.setFlag(PLAYBACK_STATE_SHOW_MOD_HUD, true);
    fake.setFlag(PLAYBACK_STATE_HIDE_HUD_ACTIVE, true);
    fake.setCatchingUp(true);
    fake.setCameraMode(CameraMode::FirstPerson);
    fake.setCurrentTick(120);
    fake.state().totalTicks = 400;
    fake.state().replaySpeed = 0.5f;
    fake.setTickAlpha(0.25f);
    fake.state().replayTimeSeconds = 6.0;
    fake.state().followedActorRuntimeId = 77;
    fake.state().recordedPlayerRuntimeId = 9001;
    fake.state().seekGeneration = 3;

    auto const s = state();
    CHECK(s.has_value());
    CHECK(s->apiVersion == PLAYBACK_API_VERSION);
    CHECK(s->isRecording());
    CHECK(!s->isRecordingPaused());
    CHECK(s->isReplaying());
    CHECK(s->isReplayPaused());
    CHECK(s->isExporting());
    CHECK(s->isCameraPreviewing());
    CHECK(s->shouldShowModHud());
    CHECK(s->isHudHidden());
    CHECK(s->hasTickAlpha());
    CHECK(s->isCatchingUp());
    CHECK(s->cameraMode == CameraMode::FirstPerson);
    CHECK(s->isFirstPerson());
    CHECK(!s->isThirdPerson());
    CHECK(!s->isFreecam());
    CHECK(s->playheadTick == 120);
    CHECK(s->totalTicks == 400);
    CHECK(s->replaySpeed == 0.5f);
    CHECK(s->tickAlpha == 0.25f);
    CHECK(s->replayTimeSeconds == 6.0);
    CHECK(s->currentTick == 120);
    CHECK(s->followedActorRuntimeId == 77);
    CHECK(s->recordedPlayerRuntimeId == 9001);
    CHECK(s->seekGeneration == 3);
    CHECK(std::fabs(s->interpolatedTick() - 120.25) < 1e-9);

    CHECK(isRecording());
    CHECK(isReplaying());
    CHECK(isCatchingUp());

    fake.setCameraMode(CameraMode::Freecam);
    CHECK(state()->isFreecam());
    fake.setCameraMode(CameraMode::ThirdPerson);
    CHECK(state()->isThirdPerson());
    fake.setCameraMode(CameraMode::None);
    CHECK(!state()->isFreecam() && !state()->isFirstPerson() && !state()->isThirdPerson());

    // Without HAS_TICK_ALPHA, interpolatedTick() returns double(currentTick).
    fake.setTickAlpha(std::nullopt);
    CHECK(!state()->hasTickAlpha());
    CHECK(state()->interpolatedTick() == 120.0);
    CHECK(std::fabs(state()->interpolatedTick(0.75f) - 120.75) < 1e-9);

    // Raw getState accepts structSize == 0 (treated as sizeof(PlaybackState)) and rejects NULL / undersized headers.
    auto const* rawApi = playback::sdk::detail::apiOverride();
    CHECK(rawApi != nullptr && rawApi->getState != nullptr);
    PlaybackState rawZero{};
    rawZero.structSize = 0;
    CHECK(rawApi->getState(&rawZero));
    CHECK(rawZero.structSize == sizeof(PlaybackState));
    CHECK(rawZero.apiVersion == PLAYBACK_API_VERSION);
    CHECK(rawZero.currentTick == 120);
    CHECK(rawZero.seekGeneration == 3);

    PlaybackState rawTooSmall{};
    rawTooSmall.structSize = 4;
    CHECK(!rawApi->getState(&rawTooSmall));
    CHECK(!rawApi->getState(nullptr));

    // Partial PlaybackState structSize reporting zeroes fields past reported size.
    fake.setReportedStateSize(static_cast<uint32_t>(offsetof(PlaybackState, currentTick)));
    auto const partial = state();
    CHECK(partial.has_value());
    CHECK(partial->apiVersion == PLAYBACK_API_VERSION);
    CHECK(partial->playheadTick == 120);
    CHECK(partial->currentTick == 0);
    CHECK(partial->recordedPlayerRuntimeId == 0);
    CHECK(partial->seekGeneration == 0);
    fake.setReportedStateSize(std::nullopt);
}

void testWriterSboOverflowAndReaderRoundTrip() {
    // 1. All types round-trip inside the 256-byte inline SBO buffer.
    Writer w;
    w.boolean(true);
    w.boolean(false);
    w.u8(0xABu);
    w.i8(-120);
    w.u16(0x1234u);
    w.i16(-12345);
    w.u32(0xDEADBEEFu);
    w.i32(-987654321);
    w.u64(0x0123456789ABCDEFull);
    w.i64((std::numeric_limits<int64_t>::min)());
    w.f32(3.25f);
    w.f64(-123456.789);
    w.varuint(0u);
    w.varuint(127u);
    w.varuint(128u);
    w.varuint(300u);
    w.varuint((std::numeric_limits<uint64_t>::max)());
    w.varint(0);
    w.varint(-1);
    w.varint(1);
    w.varint(-2);
    w.varint((std::numeric_limits<int64_t>::max)());
    w.varint((std::numeric_limits<int64_t>::min)());
    w.string("");
    w.string("hello playback v1");
    std::vector<uint8_t> const rawBytes = {0, 1, 2, 254, 255};
    w.bytes(rawBytes);
    w.bytes(std::span<uint8_t const>{});

    CHECK(w.ok());
    CHECK(!w.overflowed());
    CHECK(!w.usingHeap());
    CHECK(w.size() <= Writer::kInlineCapacity);

    Reader r(w.view());
    CHECK(r.ok() && !r.eof());
    CHECK(r.boolean() == true);
    CHECK(r.boolean() == false);
    CHECK(r.u8() == 0xABu);
    CHECK(r.i8() == -120);
    CHECK(r.u16() == 0x1234u);
    CHECK(r.i16() == -12345);
    CHECK(r.u32() == 0xDEADBEEFu);
    CHECK(r.i32() == -987654321);
    CHECK(r.u64() == 0x0123456789ABCDEFull);
    CHECK(r.i64() == (std::numeric_limits<int64_t>::min)());
    CHECK(r.f32() == 3.25f);
    CHECK(r.f64() == -123456.789);
    CHECK(r.varuint() == 0u);
    CHECK(r.varuint() == 127u);
    CHECK(r.varuint() == 128u);
    CHECK(r.varuint() == 300u);
    CHECK(r.varuint() == (std::numeric_limits<uint64_t>::max)());
    CHECK(r.varint() == 0);
    CHECK(r.varint() == -1);
    CHECK(r.varint() == 1);
    CHECK(r.varint() == -2);
    CHECK(r.varint() == (std::numeric_limits<int64_t>::max)());
    CHECK(r.varint() == (std::numeric_limits<int64_t>::min)());
    CHECK(r.string().empty());
    CHECK(r.string() == "hello playback v1");
    CHECK(r.bytes() == rawBytes);
    CHECK(r.bytes().empty());
    CHECK(r.ok() && r.eof() && r.done() && r.remaining() == 0);

    // 2. Exact 256-byte inline boundary vs 257-byte heap spill.
    w.clear();
    CHECK(!w.usingHeap() && w.size() == 0 && w.ok() && !w.overflowed());
    for (size_t i = 0; i < 256; ++i) {
        w.u8(static_cast<uint8_t>(i & 0xFFu));
    }
    CHECK(w.ok() && !w.overflowed() && !w.usingHeap() && w.size() == 256);

    // 257th byte spills to heap while preserving all 256 prior bytes.
    w.u8(0x5Au);
    CHECK(w.ok() && !w.overflowed() && w.usingHeap() && w.size() == 257);
    Reader spillReader(w.view());
    bool spillMatch = true;
    for (size_t i = 0; i < 256; ++i) {
        if (spillReader.u8() != static_cast<uint8_t>(i & 0xFFu)) {
            spillMatch = false;
            break;
        }
    }
    CHECK(spillMatch && spillReader.u8() == 0x5Au && spillReader.done());

    // 3. Max record size 16384 succeeds; 16385 sets overflowed() and !ok().
    w.clear();
    CHECK(!w.usingHeap());
    for (size_t i = 0; i < PLAYBACK_MOD_DATA_MAX_RECORD_SIZE; ++i) {
        w.u8(static_cast<uint8_t>(i & 0xFFu));
    }
    CHECK(w.ok() && !w.overflowed() && w.usingHeap() && w.size() == PLAYBACK_MOD_DATA_MAX_RECORD_SIZE);
    w.u8(1u);
    CHECK(!w.ok() && w.overflowed() && w.size() == PLAYBACK_MOD_DATA_MAX_RECORD_SIZE);

    // 4. Reader error handling: skip, invalid bool, truncated varuint, overflowing 10-byte varuint.
    {
        uint8_t const buf[4] = {1, 2, 3, 4};
        Reader rr(buf, sizeof(buf));
        CHECK(rr.skip(2) && rr.remaining() == 2 && rr.u8() == 3);
        CHECK(!rr.skip(5) && !rr.ok());
    }
    {
        uint8_t const badBool[1] = {2};
        Reader rr(badBool, 1);
        (void)rr.boolean();
        CHECK(!rr.ok());
    }
    {
        uint8_t const badVaruint[10] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02};
        Reader rr(badVaruint, sizeof(badVaruint));
        (void)rr.varuint();
        CHECK(!rr.ok());
    }
    {
        uint8_t const truncVaruint[2] = {0x80, 0x80};
        Reader rr(truncVaruint, sizeof(truncVaruint));
        (void)rr.varuint();
        CHECK(!rr.ok());
    }
}

void testStateChannelWriteIfChangedLatestSampleAndMigration() {
    FakePlayback fake;
    fake.setLocalPlayer(42, 9001);

    StateChannel<SamplePayload> ch{"test:state", 1};
    StateChannel<NonComparablePayload> nonComp{"test:non_comp", 1};

    // writeIfChanged is constrained to std::equality_comparable<T>.
    CHECK(nonComp.ensureRegistered());

    // Not recording -> write & writeIfChanged return false.
    CHECK(!ch.write(42, SamplePayload{true, 1, 1.0f, "a", {}}));
    CHECK(!ch.writeIfChanged(42, SamplePayload{true, 1, 1.0f, "a", {}}));
    CHECK(fake.writes().empty());

    // Recording + writeIfChanged dedup.
    fake.setRecording(true);
    fake.setCurrentTick(10);
    SamplePayload const p1{true, 1, 0.5f, "one", {1, 2}};
    SamplePayload const p2{true, 2, 1.5f, "two", {3}};

    CHECK(ch.writeIfChanged(42, p1));  // first write succeeds
    CHECK(!ch.writeIfChanged(42, p1)); // duplicate suppressed
    CHECK(ch.writeIfChanged(7, p1));   // different actor writes independently
    CHECK(ch.write(SamplePayload{false, 0, 0.0f, "global", {}})); // actor=0 overload
    CHECK(fake.writes().size() == 3);
    CHECK(fake.writes()[0].actor == 9001);
    CHECK(fake.writes()[1].actor == 7);
    CHECK(fake.writes()[2].actor == 0);

    fake.setCurrentTick(11);
    CHECK(ch.writeIfChanged(42, p2));
    CHECK(!ch.writeIfChanged(42, p2));

    // Manual resetWriteCache() allows rewriting unchanged value.
    ch.resetWriteCache();
    fake.setCurrentTick(12);
    CHECK(ch.writeIfChanged(42, p2));

    // Recording paused -> rejected.
    fake.setRecording(true, true);
    CHECK(!ch.write(42, p1));
    CHECK(!ch.writeIfChanged(42, p1));

    // Recording stopped -> clears dedup cache so next recording writes immediately.
    fake.setRecording(false);
    CHECK(!ch.writeIfChanged(42, p2));
    fake.setRecording(true);
    fake.setCurrentTick(20);
    CHECK(ch.writeIfChanged(42, p2));

    // Replay & queries: hasAnyRecords(), hasRecords(actor), latest(actor), latestAt(actor, tick), sample(), clearRecords().
    fake.setRecording(false);
    fake.setReplay(true);
    fake.replayAll();

    CHECK(ch.hasAnyRecords());
    CHECK(ch.hasRecords(9001));
    CHECK(ch.hasRecords(kGlobalActorId));
    CHECK(!ch.hasRecords(999));

    auto const latestAny = ch.latest(9001);
    CHECK(latestAny.has_value() && latestAny->tick == 20 && latestAny->value == p2);
    auto const latestAt10 = ch.latestAt(9001, 10);
    CHECK(latestAt10.has_value() && latestAt10->tick == 10 && latestAt10->value == p1);
    CHECK(!ch.latestAt(9001, 9).has_value());
    auto const range10to12 = ch.range(9001, 10, 12);
    CHECK(range10to12.size() == 3 && range10to12[0].tick == 10 && range10to12[1].tick == 11 && range10to12[2].tick == 12);

    // Sample interpolation at tick 11.25 (current=11, previous=10, alpha=0.25).
    auto const s11 = ch.sample(9001, 11.25);
    CHECK(s11.has_value());
    CHECK(s11->current.tick == 11 && s11->current.value == p2);
    CHECK(s11->previous != nullptr && s11->previous->tick == 10 && s11->previous->value == p1);
    CHECK(std::fabs(s11->alpha - 0.25f) < 1e-6f);

    // Sample at tick 15.5 (no record at tick 15 -> hold tick 12, previous == nullptr).
    auto const s15 = ch.sample(9001, 15.5);
    CHECK(s15.has_value() && s15->current.tick == 12 && s15->previous == nullptr);

    // Negative / NaN tick returns nullopt.
    CHECK(!ch.sample(9001, -0.5).has_value());
    CHECK(!ch.sample(9001, std::numeric_limits<double>::quiet_NaN()).has_value());

    ch.clearRecords();
    CHECK(!ch.hasAnyRecords());

    // Versioned Codec<T> & version preference & callable codecs.
    StateChannel<MigratedPayload> migrated{"test:migrated", 2};
    CHECK(migrated.ensureRegistered());
    CHECK(fake.deliver("test:migrated", 1, 5, 1u, encodeMigratedV1(77)));
    CHECK(fake.deliver("test:migrated", 2, 5, 2u, encodeMigratedV2(88, 2.5f)));
    CHECK(fake.deliver("test:migrated", 3, 5, 3u, encodeMigratedV2(99, 3.5f))); // rejected by codec -> decodeError
    CHECK(migrated.decodeErrors() == 1u);

    auto const m1 = migrated.latestAt(5, 1);
    CHECK(m1 && m1->channelVersion == 1u && m1->value.count == 77 && m1->value.scale == 1.0f);
    auto const m2 = migrated.latestAt(5, 2);
    CHECK(m2 && m2->channelVersion == 2u && m2->value.count == 88 && m2->value.scale == 2.5f);

    StateChannel<BothReadsPayload> both{"test:both_reads", 1};
    CHECK(both.ensureRegistered());
    uint8_t const zero[1] = {0};
    CHECK(fake.deliver("test:both_reads", 1, 1, 1u, zero));
    CHECK(both.latest(1) && both.latest(1)->value.via == 3);

    // Lambda plain vs versioned decode constructors.
    auto enc = [](Writer& w, MigratedPayload const& v) { Codec<MigratedPayload>::write(w, v); };
    auto plainDec = [](Reader& r, MigratedPayload& out) {
        out.count = r.i32();
        out.scale = r.f32();
        return r.ok();
    };
    auto verDec = [](Reader& r, MigratedPayload& out, uint32_t ver) {
        return Codec<MigratedPayload>::read(r, out, ver);
    };
    StateChannel<MigratedPayload> plainCh{"test:lambda_plain", 2, enc, plainDec};
    StateChannel<MigratedPayload> verCh{"test:lambda_ver", 2, enc, verDec};
    CHECK(plainCh.ensureRegistered() && verCh.ensureRegistered());
    CHECK(fake.deliver("test:lambda_plain", 1, 5, 1u, encodeMigratedV1(11))); // rejected: version mismatch
    CHECK(plainCh.decodeErrors() == 1u && !plainCh.hasRecords(5));
    CHECK(fake.deliver("test:lambda_ver", 1, 5, 1u, encodeMigratedV1(11)));
    CHECK(verCh.latest(5) && verCh.latest(5)->value.count == 11 && verCh.latest(5)->channelVersion == 1u);
}

void testChunkBaselineSeekAndLateJoinCatchUp() {
    FakePlayback fake;
    fake.setLocalPlayer(42, 9001);

    int stateCallbacks = 0;
    int baselineCallbacks = 0;
    int resetCallbacks = 0;

    StateChannel<SamplePayload> stateCh{
        "test:chunk_state",
        1,
        {
            .onRecord = [&](Record<SamplePayload> const& rec) {
                ++stateCallbacks;
                if (rec.isBaseline) {
                    ++baselineCallbacks;
                    CHECK(rec.isCatchUp);
                    CHECK(isCatchingUp());
                }
            },
            .onReset = [&]() { ++resetCallbacks; },
        }
    };

    int eventCallbacks = 0;
    EventChannel<SoundEvent> eventCh{
        "test:chunk_event",
        1,
        {
            .onEvent = [&](Record<SoundEvent> const&) { ++eventCallbacks; },
        }
    };

    fake.setRecording(true);
    fake.setCurrentTick(0);
    size_t const chunk0 = fake.captureChunkBaseline();
    CHECK(chunk0 == 0);
    CHECK(stateCh.write(42, SamplePayload{true, 10, 1.0f, "t0", {}}));
    CHECK(eventCh.write(42, SoundEvent{"click0", 1.0f}));

    fake.setCurrentTick(50);
    CHECK(stateCh.write(42, SamplePayload{true, 50, 0.5f, "t50", {}}));
    CHECK(stateCh.write(7, SamplePayload{false, 70, 0.25f, "other50", {}}));
    CHECK(eventCh.write(42, SoundEvent{"click50", 0.8f}));

    // Capture chunk 1 at tick 100: snapshots StateChannel (actors 9001 and 7), NEVER EventChannel!
    fake.setCurrentTick(100);
    size_t const chunk1 = fake.captureChunkBaseline();
    CHECK(chunk1 == 1);
    CHECK(fake.chunks()[chunk1].baselines.size() == 2);
    for (auto const& b : fake.chunks()[chunk1].baselines) {
        CHECK(b.channel == "test:chunk_state");
    }

    fake.setCurrentTick(105);
    CHECK(stateCh.write(42, SamplePayload{false, 105, 0.0f, "t105", {}}));
    CHECK(eventCh.write(42, SoundEvent{"click105", 0.5f}));

    fake.setRecording(false);
    fake.setReplay(true);

    // Seek directly to chunk 1 up to tick 105.
    CHECK(fake.seekToChunk(chunk1, 105));
    CHECK(resetCallbacks == 1);
    CHECK(stateCh.resetCount() == 1);
    CHECK(baselineCallbacks == 2); // actors 9001 and 7 baselines delivered
    CHECK(stateCallbacks == 3);    // 2 baselines + 1 delta at tick 105
    CHECK(eventCallbacks == 1);    // tick 105 == targetTick -> delivered normally; tick 0/50 skipped!

    auto const sAt100 = stateCh.latestAt(9001, 100);
    CHECK(sAt100 && sAt100->isBaseline && sAt100->isCatchUp && sAt100->value.count == 50);
    auto const sAt105 = stateCh.latestAt(9001, 105);
    CHECK(sAt105 && !sAt105->isBaseline && !sAt105->isCatchUp && sAt105->value.count == 105);
    auto const otherAt100 = stateCh.latestAt(7, 100);
    CHECK(otherAt100 && otherAt100->isBaseline && otherAt100->value.count == 70);

    // Seek to chunk 1 without targetTick -> all chunk deltas delivered as CATCH_UP -> EventChannel stays silent!
    eventCallbacks = 0;
    CHECK(fake.seekToChunk(chunk1));
    CHECK(eventCallbacks == 0);
    CHECK(stateCh.latest(9001) && stateCh.latest(9001)->value.count == 105);

    // Late-join catch-up: deliver state records for an unregistered StateChannel, then register it later.
    CHECK(!fake.isChannelRegistered("test:late_state"));
    (void)fake.deliver("test:late_state", 200, 9001, 1u, encodeSample(SamplePayload{true, 200, 1.0f, "late", {}}));
    (void)fake.deliver("test:late_state", 210, 7, 1u, encodeSample(SamplePayload{false, 210, 0.5f, "late7", {}}));

    int lateReceived = 0;
    bool lateAllBaselineAndCatchUp = true;
    StateChannel<SamplePayload> lateCh{
        "test:late_state",
        1,
        {
            .onRecord = [&](Record<SamplePayload> const& rec) {
                ++lateReceived;
                if (!rec.isBaseline || !rec.isCatchUp || !isCatchingUp()) {
                    lateAllBaselineAndCatchUp = false;
                }
                // Verify querying the channel inside the synchronous late-join callback does not re-enter register.
                auto const cur = lateCh.latest(rec.actorRuntimeId);
                CHECK(cur.has_value() && cur->tick == rec.tick);
            },
        }
    };
    CHECK(lateCh.ensureRegistered());
    CHECK(lateReceived == 2);
    CHECK(lateAllBaselineAndCatchUp);
    CHECK(lateCh.latest(9001) && lateCh.latest(9001)->value.count == 200 && lateCh.latest(9001)->isBaseline);
    CHECK(lateCh.latest(7) && lateCh.latest(7)->value.count == 210 && lateCh.latest(7)->isBaseline);
    CHECK(!isCatchingUp());
}

void testEventChannelCatchUpSuppressionAndHistory() {
    FakePlayback fake;

    std::vector<Record<SoundEvent>> defaultEvents;
    EventChannel<SoundEvent> defaultCh{
        "test:ev_default",
        1,
        {
            .onEvent = [&](Record<SoundEvent> const& rec) { defaultEvents.push_back(rec); },
        }
    };

    std::vector<Record<SoundEvent>> optInEvents;
    EventChannel<SoundEvent> optInCh{
        "test:ev_optin",
        1,
        {
            .onEvent = [&](Record<SoundEvent> const& rec) { optInEvents.push_back(rec); },
            .deliverCatchUp = true,
            .retainHistory = true,
        }
    };

    CHECK(defaultCh.ensureRegistered());
    CHECK(optInCh.ensureRegistered());
    CHECK(!defaultCh.deliverCatchUp() && !defaultCh.retainHistory());
    CHECK(optInCh.deliverCatchUp() && optInCh.retainHistory());

    // Write actor=0 and actor=5.
    fake.setRecording(true);
    fake.setCurrentTick(5);
    CHECK(defaultCh.write(SoundEvent{"global", 1.0f}));
    CHECK(defaultCh.write(5, SoundEvent{"actor5", 0.5f}));
    CHECK(optInCh.write(5, SoundEvent{"actor5", 0.5f}));
    fake.setRecording(false);
    fake.setReplay(true);

    // Replay as catch-up: defaultCh silently drops; optInCh delivers and retains history.
    fake.replayAll(true);
    CHECK(defaultEvents.empty());
    CHECK(!defaultCh.hasAnyHistory());
    CHECK(optInEvents.size() == 1 && optInEvents[0].isCatchUp && optInEvents[0].value.sound == "actor5");
    CHECK(optInCh.hasHistory(5) && optInCh.history(5).size() == 1);

    // Normal replay: both deliver; defaultCh still retains zero history.
    fake.replayAll(false);
    CHECK(defaultEvents.size() == 2);
    CHECK(defaultEvents[0].actorRuntimeId == kGlobalActorId && !defaultEvents[0].isCatchUp);
    CHECK(defaultEvents[1].actorRuntimeId == 5 && !defaultEvents[1].isCatchUp);
    CHECK(!defaultCh.hasAnyHistory());
    CHECK(optInEvents.size() == 2 && !optInEvents[1].isCatchUp);
    CHECK(optInCh.history(5).size() == 2);

    // Reset clears history on optInCh.
    fake.reset();
    CHECK(optInCh.resetCount() == 1 && !optInCh.hasAnyHistory());

    // EventChannel does NOT receive late-join catch-up when registered after replay writes.
    int lateEventCount = 0;
    (void)fake.deliver("test:ev_late", 10, 5, 1u, encodeEvent(SoundEvent{"missed", 1.0f}));
    // Make sure fake tracks nothing for event channels when registered via chunk/replay.
    EventChannel<SoundEvent> lateEv{
        "test:ev_late",
        1,
        {
            .onEvent = [&](Record<SoundEvent> const&) { ++lateEventCount; },
            .deliverCatchUp = true,
        }
    };
    CHECK(lateEv.ensureRegistered());
    CHECK(lateEventCount == 0);
}

void testRegistrationErrorsThrottleShutdownAndExceptions() {
    TestClock::Guard clockGuard;

    // Unsupported API version stops retrying until override/generation changes.
    {
        FakePlayback fake;
        fake.setSupported(false);
        CHECK(!available());
        StateChannel<SamplePayload> ch{"test:unsup", 1};
        CHECK(!ch.ensureRegistered());
        CHECK(ch.status() == ChannelStatus::Unsupported);
        TestClock::advance(std::chrono::seconds(5));
        CHECK(!ch.ensureRegistered());
        CHECK(ch.status() == ChannelStatus::Unsupported);

        fake.setSupported(true);
        CHECK(available());
        CHECK(ch.ensureRegistered());
        CHECK(ch.status() == ChannelStatus::Registered);
    }

    // Duplicate channel name rejected, then succeeds once first unregisters and throttle expires.
    {
        FakePlayback fake;
        StateChannel<SamplePayload> ch1{"test:dup", 1};
        StateChannel<SamplePayload> ch2{"test:dup", 1};
        CHECK(ch1.ensureRegistered());
        CHECK(!ch2.ensureRegistered());
        CHECK(ch2.status() == ChannelStatus::Rejected);

        ch1.unregister();
        // Still throttled within 1s.
        CHECK(!ch2.ensureRegistered());
        TestClock::advance(std::chrono::seconds(1));
        CHECK(ch2.ensureRegistered());
        CHECK(ch2.status() == ChannelStatus::Registered);
    }

    // Empty name & >64-byte name rejected.
    {
        FakePlayback fake;
        StateChannel<SamplePayload> emptyCh{"", 1};
        StateChannel<SamplePayload> longCh{std::string(PLAYBACK_MOD_DATA_MAX_NAME_LENGTH + 1, 'a'), 1};
        CHECK(!emptyCh.ensureRegistered() && emptyCh.status() == ChannelStatus::Rejected);
        CHECK(!longCh.ensureRegistered() && longCh.status() == ChannelStatus::Rejected);
    }

    // Shutdown safety: destructor skips unregisterChannel when shutdownInProgress or module unloaded.
    {
        FakePlayback fake;
        {
            StateChannel<SamplePayload> ch{"test:shutdown", 1};
            CHECK(ch.ensureRegistered());
            CHECK(fake.isChannelRegistered("test:shutdown"));
            fake.setShutdownInProgress(true);
        }
        // Still listed in fake because destructor safely skipped calling into Playback.
        CHECK(fake.isChannelRegistered("test:shutdown"));
        fake.setShutdownInProgress(false);

        {
            EventChannel<SoundEvent> ev{"test:unloaded", 1};
            CHECK(ev.ensureRegistered());
            CHECK(fake.isChannelRegistered("test:unloaded"));
            fake.setPlaybackModuleLoaded(false);
        }
        CHECK(fake.isChannelRegistered("test:unloaded"));
        fake.setPlaybackModuleLoaded(true);

        // Normal destruction unregisters cleanly.
        {
            StateChannel<SamplePayload> normal{"test:normal_dtor", 1};
            CHECK(normal.ensureRegistered());
            CHECK(fake.isChannelRegistered("test:normal_dtor"));
        }
        CHECK(!fake.isChannelRegistered("test:normal_dtor"));
    }

    // Exception safety across C callbacks + malformed raw records.
    {
        FakePlayback fake;
        StateChannel<SamplePayload> ch{
            "test:throws",
            1,
            {
                .onRecord = [](Record<SamplePayload> const&) { throw std::runtime_error("boom record"); },
                .onReset = []() { throw std::runtime_error("boom reset"); },
            }
        };
        CHECK(ch.ensureRegistered());
        CHECK(fake.deliver("test:throws", 1, 1, 1u, encodeSample(SamplePayload{})));
        CHECK(ch.callbackErrors() == 1u && ch.decodeErrors() == 0u);
        fake.reset();
        CHECK(ch.callbackErrors() == 2u && ch.decodeErrors() == 0u);

        // Trailing bytes rejected.
        auto bytes = encodeSample(SamplePayload{});
        bytes.push_back(0x99u);
        CHECK(fake.deliver("test:throws", 2, 1, 1u, bytes));
        CHECK(ch.decodeErrors() == 1u && ch.callbackErrors() == 2u);

        // Undersized PlaybackRecord rejected.
        PlaybackRecord badRaw{};
        badRaw.structSize = 8;
        CHECK(fake.deliverRaw("test:throws", badRaw));
        CHECK(ch.decodeErrors() == 2u && ch.callbackErrors() == 2u);
    }
}

void testLazyRegistrationAndConcurrentStateQueries() {
    TestClock::Guard clockGuard;
    FakePlayback fake;
    fake.setRecording(true, false);
    fake.setReplay(true, false);
    fake.setCatchingUp(true);
    fake.setCurrentTick(42);
    fake.setTickAlpha(0.5f);
    fake.state().totalTicks = 100;
    fake.state().seekGeneration = 7;

    StateChannel<SamplePayload> pendingState{"test:lazy_state", 1};
    EventChannel<SoundEvent> pendingEvent{"test:lazy_event", 1};

    CHECK(!pendingState.isRegistered() && pendingState.status() == ChannelStatus::NotLoaded);
    CHECK(!pendingEvent.isRegistered() && pendingEvent.status() == ChannelStatus::NotLoaded);
    CHECK(fake.registeredChannelCount() == 0u);

    // Pure read-only queries must NOT trigger lazy channel registration.
    CHECK(available());
    auto const snap = state();
    CHECK(snap.has_value() && snap->currentTick == 42);
    CHECK(isRecording());
    CHECK(isReplaying());
    CHECK(isCatchingUp());
    CHECK(!pendingState.isRegistered() && pendingState.status() == ChannelStatus::NotLoaded);
    CHECK(!pendingEvent.isRegistered() && pendingEvent.status() == ChannelStatus::NotLoaded);
    CHECK(fake.registeredChannelCount() == 0u);

    // Multi-threaded read-only queries are safe while FakePlayback is active and channels remain pending.
    std::atomic<int> threadFailures{0};
    std::vector<std::thread> workers;
    workers.reserve(4);
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&]() {
            for (int i = 0; i < 1000; ++i) {
                if (!available() || !isRecording() || !isReplaying() || !isCatchingUp()) {
                    threadFailures.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
                auto const s = state();
                if (!s || s->currentTick != 42 || s->totalTicks != 100 || s->seekGeneration != 7
                    || std::fabs(s->interpolatedTick() - 42.5) > 1e-6) {
                    threadFailures.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
            }
        });
    }
    for (auto& w : workers) {
        w.join();
    }
    CHECK(threadFailures.load() == 0);
    CHECK(!pendingState.isRegistered() && !pendingEvent.isRegistered());
    CHECK(fake.registeredChannelCount() == 0u);

    // registerPendingChannels() registers both pending StateChannel and EventChannel on the client thread.
    registerPendingChannels();
    CHECK(pendingState.isRegistered() && pendingState.status() == ChannelStatus::Registered);
    CHECK(pendingEvent.isRegistered() && pendingEvent.status() == ChannelStatus::Registered);
    CHECK(fake.isChannelRegistered("test:lazy_state"));
    CHECK(fake.isChannelRegistered("test:lazy_event"));
    CHECK(fake.registeredChannelCount() == 2u);

    // Calling registerPendingChannels() again is an idempotent no-op for already-registered channels.
    registerPendingChannels();
    CHECK(fake.registeredChannelCount() == 2u);
}

void testDecodeVsCallbackErrors() {
    FakePlayback fake;

    // 1. StateChannel: callbackErrors vs decodeErrors separation.
    {
        int goodRecords = 0;
        int goodResets = 0;
        StateChannel<SamplePayload> stateCh{
            "test:sep_state",
            2,
            [](Writer& w, SamplePayload const& v) { Codec<SamplePayload>::write(w, v); },
            [](Reader& r, SamplePayload& out) {
                bool const ok = Codec<SamplePayload>::read(r, out);
                if (ok && out.count == -999) {
                    throw std::runtime_error("boom decode");
                }
                return ok;
            },
            {
                .onRecord = [](Record<SamplePayload> const&) { throw std::runtime_error("boom onRecord"); },
                .onReset = []() { throw std::runtime_error("boom onReset"); },
            }
        };
        CHECK(stateCh.ensureRegistered());

        // Throwing onRecord increments callbackErrors ONLY; valid record is still stored.
        CHECK(fake.deliver("test:sep_state", 1, 10, 2u, encodeSample(SamplePayload{true, 1, 1.0f, "ok", {}})));
        CHECK(stateCh.callbackErrors() == 1u && stateCh.decodeErrors() == 0u);
        CHECK(stateCh.hasRecords(10) && stateCh.latest(10)->value.count == 1);

        // Throwing onReset increments callbackErrors ONLY and clears stored records.
        fake.reset();
        CHECK(stateCh.callbackErrors() == 2u && stateCh.decodeErrors() == 0u);
        CHECK(stateCh.resetCount() == 1u && !stateCh.hasAnyRecords());

        // Replace callbacks via setOnRecord / setOnReset.
        stateCh.setOnRecord([&](Record<SamplePayload> const&) { ++goodRecords; });
        stateCh.setOnReset([&]() { ++goodResets; });

        // Throwing decoder increments decodeErrors ONLY.
        CHECK(fake.deliver("test:sep_state", 2, 10, 2u, encodeSample(SamplePayload{false, -999, 0.0f, "throw", {}})));
        CHECK(stateCh.decodeErrors() == 1u && stateCh.callbackErrors() == 2u);

        // Version mismatch (expected 2, got 1) increments decodeErrors ONLY.
        CHECK(fake.deliver("test:sep_state", 3, 10, 1u, encodeSample(SamplePayload{false, 3, 0.0f, "v1", {}})));
        CHECK(stateCh.decodeErrors() == 2u && stateCh.callbackErrors() == 2u);

        // Trailing bytes increment decodeErrors ONLY.
        auto trailing = encodeSample(SamplePayload{false, 4, 0.0f, "trail", {}});
        trailing.push_back(0xAAu);
        CHECK(fake.deliver("test:sep_state", 4, 10, 2u, trailing));
        CHECK(stateCh.decodeErrors() == 3u && stateCh.callbackErrors() == 2u);

        // Undersized PlaybackRecord & null data with size > 0 increment decodeErrors ONLY.
        PlaybackRecord undersized{};
        undersized.structSize = 4;
        CHECK(fake.deliverRaw("test:sep_state", undersized));
        CHECK(stateCh.decodeErrors() == 4u && stateCh.callbackErrors() == 2u);

        PlaybackRecord nullData{};
        nullData.structSize = static_cast<uint32_t>(sizeof(PlaybackRecord));
        nullData.channelVersion = 2u;
        nullData.size = 4;
        nullData.data = nullptr;
        CHECK(fake.deliverRaw("test:sep_state", nullData));
        CHECK(stateCh.decodeErrors() == 5u && stateCh.callbackErrors() == 2u);

        // Good delivery and reset work with replaced callbacks without incrementing errors.
        CHECK(fake.deliver("test:sep_state", 5, 10, 2u, encodeSample(SamplePayload{true, 5, 2.0f, "good", {}})));
        fake.reset();
        CHECK(goodRecords == 1 && goodResets == 1);
        CHECK(stateCh.decodeErrors() == 5u && stateCh.callbackErrors() == 2u);

        // Throwing Codec<T>::read increments decodeErrors ONLY.
        StateChannel<ThrowingCodecPayload> codecThrowCh{"test:codec_throw", 1};
        CHECK(codecThrowCh.ensureRegistered());
        Writer tw;
        Codec<ThrowingCodecPayload>::write(tw, ThrowingCodecPayload{123});
        CHECK(fake.deliver("test:codec_throw", 1, 10, 1u, tw.view()));
        CHECK(codecThrowCh.decodeErrors() == 1u && codecThrowCh.callbackErrors() == 0u);
        CHECK(!codecThrowCh.hasAnyRecords());
    }

    // 2. EventChannel: callbackErrors vs decodeErrors separation.
    {
        int goodEvents = 0;
        int goodResets = 0;
        EventChannel<SoundEvent> evCh{
            "test:sep_event",
            2,
            [](Writer& w, SoundEvent const& v) { Codec<SoundEvent>::write(w, v); },
            [](Reader& r, SoundEvent& out) {
                bool const ok = Codec<SoundEvent>::read(r, out);
                if (ok && out.sound == "throw_decode") {
                    throw std::runtime_error("boom event decode");
                }
                return ok;
            },
            {
                .onEvent = [](Record<SoundEvent> const&) { throw std::runtime_error("boom onEvent"); },
                .onReset = []() { throw std::runtime_error("boom ev onReset"); },
                .retainHistory = true,
            }
        };
        CHECK(evCh.ensureRegistered());

        // Throwing onEvent increments callbackErrors ONLY; event still retained in history.
        CHECK(evCh.deliverCatchUp() == false && evCh.retainHistory() == true);
        CHECK(fake.deliver("test:sep_event", 1, 20, 2u, encodeEvent(SoundEvent{"click", 1.0f})));
        CHECK(evCh.callbackErrors() == 1u && evCh.decodeErrors() == 0u);
        CHECK(evCh.hasHistory(20) && evCh.history(20).size() == 1u);

        // Throwing onReset increments callbackErrors ONLY and clears history.
        fake.reset();
        CHECK(evCh.callbackErrors() == 2u && evCh.decodeErrors() == 0u);
        CHECK(evCh.resetCount() == 1u && !evCh.hasAnyHistory());

        evCh.setOnEvent([&](Record<SoundEvent> const&) { ++goodEvents; });
        evCh.setOnReset([&]() { ++goodResets; });

        // Throwing decoder, version mismatch, trailing bytes, and malformed PlaybackRecord increment decodeErrors ONLY.
        CHECK(fake.deliver("test:sep_event", 2, 20, 2u, encodeEvent(SoundEvent{"throw_decode", 1.0f})));
        CHECK(fake.deliver("test:sep_event", 3, 20, 1u, encodeEvent(SoundEvent{"old_ver", 1.0f})));
        auto evTrailing = encodeEvent(SoundEvent{"trail", 1.0f});
        evTrailing.push_back(0x01u);
        CHECK(fake.deliver("test:sep_event", 4, 20, 2u, evTrailing));
        PlaybackRecord evBad{};
        evBad.structSize = 8;
        CHECK(fake.deliverRaw("test:sep_event", evBad));
        CHECK(evCh.decodeErrors() == 4u && evCh.callbackErrors() == 2u);

        CHECK(fake.deliver("test:sep_event", 5, 20, 2u, encodeEvent(SoundEvent{"ok", 0.5f})));
        fake.reset();
        CHECK(goodEvents == 1 && goodResets == 1);
        CHECK(evCh.decodeErrors() == 4u && evCh.callbackErrors() == 2u);
    }
}

void testGlobalActorQueriesAndHistory() {
    FakePlayback fake;

    StateChannel<SamplePayload> stateCh{"test:global_state", 1};
    EventChannel<SoundEvent> evCh{"test:global_event", 1, {.retainHistory = true}};
    CHECK(stateCh.ensureRegistered());
    CHECK(evCh.ensureRegistered());

    // Initially empty.
    CHECK(!stateCh.hasAnyRecords() && !stateCh.hasRecords(kGlobalActorId));
    CHECK(!stateCh.latestGlobal().has_value() && !stateCh.latestGlobalAt(100).has_value());
    CHECK(!stateCh.sampleGlobal(10.0).has_value());
    CHECK(!evCh.hasAnyHistory() && !evCh.hasHistory(kGlobalActorId) && evCh.globalHistory().empty());

    // Non-global actor only: hasAnyRecords()/hasAnyHistory() true, but global queries remain empty/false.
    fake.setRecording(true);
    fake.setCurrentTick(5);
    CHECK(stateCh.write(7, SamplePayload{true, 7, 1.0f, "actor7", {}}));
    CHECK(evCh.write(7, SoundEvent{"actor7_ev", 0.5f}));
    fake.setRecording(false);
    fake.setReplay(true);
    fake.replayAll();

    CHECK(stateCh.hasAnyRecords() && stateCh.hasRecords(7) && !stateCh.hasRecords(kGlobalActorId));
    CHECK(!stateCh.latestGlobal().has_value());
    CHECK(!stateCh.latestGlobalAt(5).has_value());
    CHECK(!stateCh.sampleGlobal(5.0).has_value());

    CHECK(evCh.hasAnyHistory() && evCh.hasHistory(7) && !evCh.hasHistory(kGlobalActorId));
    CHECK(evCh.globalHistory().empty());

    // Clear and record world-global + actor records.
    fake.reset();
    fake.clearWrites();
    fake.setReplay(false);
    fake.setRecording(true);
    fake.setCurrentTick(10);
    SamplePayload const g10{false, 10, 1.0f, "g10", {}};
    SamplePayload const g11{true, 11, 2.0f, "g11", {}};
    CHECK(stateCh.write(g10));
    CHECK(evCh.write(SoundEvent{"g_ev_10", 0.8f}));
    fake.setCurrentTick(11);
    CHECK(stateCh.writeIfChanged(g11));
    CHECK(!stateCh.writeIfChanged(g11));
    CHECK(evCh.write(SoundEvent{"g_ev_11", 0.9f}));
    fake.setRecording(false);
    fake.setReplay(true);
    fake.replayAll();

    CHECK(stateCh.hasAnyRecords() && stateCh.hasRecords(kGlobalActorId));
    auto const lg = stateCh.latestGlobal();
    CHECK(lg.has_value() && lg->actorRuntimeId == kGlobalActorId && lg->tick == 11 && lg->value == g11);
    auto const lga10 = stateCh.latestGlobalAt(10);
    CHECK(lga10.has_value() && lga10->actorRuntimeId == kGlobalActorId && lga10->tick == 10 && lga10->value == g10);
    CHECK(!stateCh.latestGlobalAt(9).has_value());

    auto const sg = stateCh.sampleGlobal(11.25);
    CHECK(sg.has_value());
    CHECK(sg->current.tick == 11 && sg->current.value == g11);
    CHECK(sg->previous != nullptr && sg->previous->tick == 10 && sg->previous->value == g10);
    CHECK(std::fabs(sg->alpha - 0.25f) < 1e-6f);

    auto const gRange = stateCh.range(kGlobalActorId, 10, 11);
    CHECK(gRange.size() == 2u && gRange[0].tick == 10 && gRange[1].tick == 11);

    CHECK(evCh.hasAnyHistory() && evCh.hasHistory(kGlobalActorId));
    auto const gh = evCh.globalHistory();
    CHECK(gh.size() == 2u);
    CHECK(gh[0].actorRuntimeId == kGlobalActorId && gh[0].tick == 10 && gh[0].value.sound == "g_ev_10");
    CHECK(gh[1].actorRuntimeId == kGlobalActorId && gh[1].tick == 11 && gh[1].value.sound == "g_ev_11");

    evCh.clearHistory();
    CHECK(!evCh.hasAnyHistory() && !evCh.hasHistory(kGlobalActorId) && evCh.globalHistory().empty());
}

std::string readFileNormalized(std::string const& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string normalized;
    normalized.reserve(raw.size());
    for (char c : raw) {
        if (c != '\r') {
            normalized.push_back(c);
        }
    }
    return normalized;
}

std::vector<std::string> splitLinesExact(std::string const& text) {
    std::vector<std::string> lines;
    size_t pos = 0;
    for (;;) {
        size_t const nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            lines.push_back(text.substr(pos));
            break;
        }
        lines.push_back(text.substr(pos, nl - pos));
        pos = nl + 1;
    }
    return lines;
}

bool isWs(char c) noexcept { return c == ' ' || c == '\t' || c == '\v' || c == '\f'; }

bool isTrailingCommentOrEnd(std::string_view sv, size_t pos) noexcept {
    while (pos < sv.size() && isWs(sv[pos])) {
        ++pos;
    }
    return pos == sv.size() || (pos + 1 < sv.size() && sv[pos] == '/' && sv[pos + 1] == '/');
}

bool isPragmaOnceLine(std::string_view line) noexcept {
    size_t i = 0;
    while (i < line.size() && isWs(line[i])) {
        ++i;
    }
    if (i >= line.size() || line[i] != '#') {
        return false;
    }
    ++i;
    while (i < line.size() && isWs(line[i])) {
        ++i;
    }
    if (line.substr(i, 6) != "pragma") {
        return false;
    }
    i += 6;
    if (i >= line.size() || !isWs(line[i])) {
        return false;
    }
    while (i < line.size() && isWs(line[i])) {
        ++i;
    }
    if (line.substr(i, 4) != "once") {
        return false;
    }
    i += 4;
    return isTrailingCommentOrEnd(line, i);
}

std::optional<std::string> parseLocalInclude(std::string_view line) {
    size_t i = 0;
    while (i < line.size() && isWs(line[i])) {
        ++i;
    }
    if (i >= line.size() || line[i] != '#') {
        return std::nullopt;
    }
    ++i;
    while (i < line.size() && isWs(line[i])) {
        ++i;
    }
    if (line.substr(i, 7) != "include") {
        return std::nullopt;
    }
    i += 7;
    if (i >= line.size() || !isWs(line[i])) {
        return std::nullopt;
    }
    while (i < line.size() && isWs(line[i])) {
        ++i;
    }
    if (i >= line.size() || line[i] != '"') {
        return std::nullopt;
    }
    ++i;
    size_t const endQuote = line.find('"', i);
    if (endQuote == std::string_view::npos || endQuote == i) {
        return std::nullopt;
    }
    std::string target(line.substr(i, endQuote - i));
    if (!isTrailingCommentOrEnd(line, endQuote + 1)) {
        return std::nullopt;
    }
    return target;
}

std::string expandSdkHeader(
    std::string const& sdkDir,
    std::string const& relName,
    std::set<std::string>& seen,
    std::set<std::string>& inProgress,
    std::vector<std::string>& sources
) {
    if (inProgress.count(relName) != 0) {
        return {};
    }
    std::string const raw = readFileNormalized(sdkDir + "/" + relName);
    if (raw.empty()) {
        return {};
    }
    inProgress.insert(relName);

    if (relName == "abi.h") {
        inProgress.erase(relName);
        seen.insert(relName);
        sources.push_back(relName);
        std::string trimmed = raw;
        while (!trimmed.empty() && trimmed.back() == '\n') {
            trimmed.pop_back();
        }
        return trimmed;
    }

    std::vector<std::string> outLines;
    bool justOmittedInclude = false;
    for (std::string const& line : splitLinesExact(raw)) {
        if (isPragmaOnceLine(line)) {
            justOmittedInclude = true;
            continue;
        }

        if (auto incTarget = parseLocalInclude(line)) {
            std::ifstream probe(sdkDir + "/" + *incTarget, std::ios::binary);
            if (probe.good()) {
                if (seen.count(*incTarget) == 0) {
                    std::string const inlined = expandSdkHeader(sdkDir, *incTarget, seen, inProgress, sources);
                    outLines.push_back("// <" + *incTarget + ">");
                    if (!inlined.empty()) {
                        outLines.push_back(inlined);
                    }
                    outLines.push_back("// </" + *incTarget + ">");
                    justOmittedInclude = false;
                } else {
                    justOmittedInclude = true;
                }
                continue;
            }
        }

        if (line.empty() && justOmittedInclude) {
            if (outLines.empty() || outLines.back().empty()) {
                continue;
            }
            justOmittedInclude = false;
        }
        if (!line.empty()) {
            justOmittedInclude = false;
        }
        outLines.push_back(line);
    }

    inProgress.erase(relName);
    seen.insert(relName);
    sources.push_back(relName);

    std::string joined;
    for (size_t idx = 0; idx < outLines.size(); ++idx) {
        if (idx > 0) {
            joined.push_back('\n');
        }
        joined += outLines[idx];
    }
    size_t start = 0;
    while (start < joined.size() && joined[start] == '\n') {
        ++start;
    }
    size_t end = joined.size();
    while (end > start && joined[end - 1] == '\n') {
        --end;
    }
    return joined.substr(start, end - start);
}

void testDistSingleHeaderUpToDate() {
    std::string const root = PLAYBACK_SDK_SOURCE_DIR;
    std::string const sdkDir = root + "/include/playback/sdk";
    std::string const dist = readFileNormalized(root + "/dist/playback_sdk.hpp");
    CHECK(!dist.empty());

    constexpr char const* kExpectedHeaders[] = {
        "abi.h",
        "playback.hpp",
        "schema.hpp",
        "runtime.hpp",
        "sync.hpp",
        "sdk.hpp",
    };
    for (char const* hdr : kExpectedHeaders) {
        CHECK(!readFileNormalized(sdkDir + "/" + hdr).empty());
    }

    std::set<std::string> seen;
    std::set<std::string> inProgress;
    std::vector<std::string> sources;
    std::string const body = expandSdkHeader(sdkDir, "sdk.hpp", seen, inProgress, sources);

    CHECK(inProgress.empty());
    for (char const* hdr : kExpectedHeaders) {
        CHECK(seen.count(hdr) == 1);
    }

    // Verify all 6 header include guards are present in the generated output.
    CHECK(dist.find("#ifndef PLAYBACK_ABI_H") != std::string::npos);
    CHECK(dist.find("#ifndef PLAYBACK_SDK_HPP") != std::string::npos);
    CHECK(dist.find("#ifndef PLAYBACK_SDK_SCHEMA_HPP") != std::string::npos);
    CHECK(dist.find("#ifndef PLAYBACK_SDK_RUNTIME_HPP") != std::string::npos);
    CHECK(dist.find("#ifndef PLAYBACK_SDK_SYNC_HPP") != std::string::npos);
    CHECK(dist.find("#ifndef PLAYBACK_SDK_SDK_HPP") != std::string::npos);

    std::string banner =
        "// GENERATED FILE — DO NOT EDIT\n"
        "// Generated by scripts/generate_single_header.py from:\n";
    for (std::string const& src : sources) {
        banner += "//   - include/playback/sdk/" + src + "\n";
    }
    banner += "\n#pragma once\n\n";

    std::string const expected = body.empty() ? banner : (banner + body + "\n");
    CHECK(dist == expected);
}

} // namespace

int main() {
    testStateFlagsCameraModeAndInterpolatedTick();
    testWriterSboOverflowAndReaderRoundTrip();
    testStateChannelWriteIfChangedLatestSampleAndMigration();
    testChunkBaselineSeekAndLateJoinCatchUp();
    testEventChannelCatchUpSuppressionAndHistory();
    testRegistrationErrorsThrottleShutdownAndExceptions();
    testLazyRegistrationAndConcurrentStateQueries();
    testDecodeVsCallbackErrors();
    testGlobalActorQueriesAndHistory();
    testDistSingleHeaderUpToDate();

    std::printf("playback-sdk tests: %d passed, %d failed\n", gPassed, gFailed);
    return gFailed == 0 ? 0 : 1;
}
