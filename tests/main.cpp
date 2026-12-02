// abi.h first: playback.hpp must then skip its embedded copy through the shared include guard.
#include "playback/sdk/abi.h"
#include "playback/sdk/playback.hpp"
#include "playback/sdk/testing.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string_view>
#include <utility>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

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

struct CustomOnlyPayload {
    int64_t id = 0;
    std::string tag;
    bool operator==(CustomOnlyPayload const&) const = default;
};

} // namespace

template <>
struct playback::sdk::Codec<SamplePayload> {
    static void write(Writer& w, SamplePayload const& v) {
        w.putBool(v.flag);
        w.putI32(v.count);
        w.putF32(v.ratio);
        w.putString(v.label);
        w.putBytes(v.extra);
    }

    static bool read(Reader& r, SamplePayload& out) {
        out.flag = r.getBool();
        out.count = r.getI32();
        out.ratio = r.getF32();
        out.label = r.getString();
        out.extra = r.getBytes();
        return r.ok();
    }
};

namespace {

// v1 layout: i16 count. v2 layout: i32 count, f32 scale.
struct MigratedPayload {
    int32_t count = 0;
    float scale = 1.0f;
};

struct BothReadsPayload {
    int32_t via = 0;
};

} // namespace

template <>
struct playback::sdk::Codec<MigratedPayload> {
    static void write(Writer& w, MigratedPayload const& v) {
        w.putI32(v.count);
        w.putF32(v.scale);
    }

    static bool read(Reader& r, MigratedPayload& out, uint32_t recordedVersion) {
        if (recordedVersion == 1) {
            out.count = r.getI16();
            out.scale = 1.0f;
            return r.ok();
        }
        if (recordedVersion == 2) {
            out.count = r.getI32();
            out.scale = r.getF32();
            return r.ok();
        }
        return false;
    }
};

template <>
struct playback::sdk::Codec<BothReadsPayload> {
    static void write(Writer& w, BothReadsPayload const&) { w.putU8(0); }

    static bool read(Reader& r, BothReadsPayload& out) {
        r.getU8();
        out.via = 2;
        return r.ok();
    }

    static bool read(Reader& r, BothReadsPayload& out, uint32_t) {
        r.getU8();
        out.via = 3;
        return r.ok();
    }
};

namespace {

using namespace playback::sdk;
using playback::sdk::testing::FakePlayback;

void testStateAndReplayTick() {
    FakePlayback fake;
    fake.setLoaded(false);
    CHECK(!available());
    CHECK(!state().has_value());

    fake.setLoaded(true);
    CHECK(available());

    State st{};
    st.apiVersion = 1;
    st.isRecording = true;
    st.isRecordingPaused = false;
    st.isReplayActive = true;
    st.isReplayPaused = true;
    st.isExporting = true;
    st.isPreviewing = false;
    st.isFirstPersonFollow = true;
    st.isThirdPersonFollow = false;
    st.isFreecam = false;
    st.shouldShowModHud = true;
    st.isHideHudActive = false;
    st.hasReplayPartial = true;
    st.currentTick = 40;
    st.totalTicks = 200;
    st.replaySpeed = 1.5f;
    st.replayPartial = 0.5f;
    st.replayTimeSeconds = 2.025;
    st.followedActorRuntimeId = 123456789LL;
    st.recordedPlayerRuntimeId = 987654321LL;
    st.seekGeneration = 7u;
    st.replayClockTick = 41;
    fake.setState(st);

    auto const queried = state();
    CHECK(queried.has_value());
    if (queried) {
        CHECK(queried->apiVersion == 1u);
        CHECK(queried->isRecording);
        CHECK(!queried->isRecordingPaused);
        CHECK(queried->isReplayActive);
        CHECK(queried->isReplayPaused);
        CHECK(queried->isExporting);
        CHECK(queried->isFirstPersonFollow);
        CHECK(queried->shouldShowModHud);
        CHECK(queried->hasReplayPartial);
        CHECK(queried->currentTick == 40);
        CHECK(queried->totalTicks == 200);
        CHECK(queried->replaySpeed == 1.5f);
        CHECK(queried->replayPartial == 0.5f);
        CHECK(queried->followedActorRuntimeId == 123456789LL);
        CHECK(queried->recordedPlayerRuntimeId == 987654321LL);
        CHECK(queried->seekGeneration == 7u);
        CHECK(queried->replayClockTick == 41);

        // replayClockTick 41 + partial 0.5 sits at recorded tick 40.5.
        CHECK(std::fabs(replayTick(*queried) - 40.5) < 1e-9);
        CHECK(std::fabs(replaySeconds(*queried) - 2.025) < 1e-9);
        CHECK(std::fabs(replayTick(*queried, 0.25f) - 40.5) < 1e-9);

        State inactive = *queried;
        inactive.isReplayActive = false;
        CHECK(replayTick(inactive, 0.5f) == 0.0);
        CHECK(replaySeconds(inactive) == 0.0);

        State noPartial = *queried;
        noPartial.hasReplayPartial = false;
        CHECK(std::fabs(replayTick(noPartial) - 40.0) < 1e-9);
        CHECK(std::fabs(replayTick(noPartial, 0.25f) - 40.25) < 1e-9);
        CHECK(std::fabs(replaySeconds(noPartial, 0.25f) - 2.0125) < 1e-9);
        CHECK(std::fabs(replayTick(noPartial, -1.0f) - 40.0) < 1e-9);
        CHECK(std::fabs(replayTick(noPartial, 5.0f) - 41.0) < 1e-9);
        CHECK(std::fabs(replayTick(noPartial, std::numeric_limits<float>::quiet_NaN()) - 40.0) < 1e-9);

        State clampedLow = *queried;
        clampedLow.replayPartial = -2.0f;
        CHECK(std::fabs(replayTick(clampedLow) - 40.0) < 1e-9);

        State clampedHigh = *queried;
        clampedHigh.replayPartial = 3.0f;
        CHECK(std::fabs(replayTick(clampedHigh) - 41.0) < 1e-9);
        CHECK(std::fabs(replaySeconds(clampedHigh) - 2.05) < 1e-9);

        State nanPartial = *queried;
        nanPartial.replayPartial = std::numeric_limits<float>::quiet_NaN();
        CHECK(std::fabs(replayTick(nanPartial, 0.75f) - 40.0) < 1e-9);

        State atStart = *queried;
        atStart.replayClockTick = 0;
        atStart.replayPartial = 0.5f;
        CHECK(replayTick(atStart) == 0.0);
        atStart.replayClockTick = 1;
        CHECK(std::fabs(replayTick(atStart) - 0.5) < 1e-9);
    }

    fake.setCurrentTick(12);
    fake.setReplayPartial(0.25f);
    if (auto const s = state()) {
        CHECK(s->currentTick == 12);
        CHECK(s->replayClockTick == 12);
        CHECK(s->hasReplayPartial);
        CHECK(std::fabs(replayTick(*s) - 11.25) < 1e-9);
    } else {
        CHECK(false);
    }
    fake.setReplayPartial(std::nullopt);
    if (auto const s = state()) {
        CHECK(!s->hasReplayPartial);
        CHECK(s->replayPartial == 0.0f);
        CHECK(std::fabs(replayTick(*s, 0.5f) - 11.5) < 1e-9);
    } else {
        CHECK(false);
    }
}

struct ActorPayload {
    int32_t value = 0;
};

void testLocalPlayerMapping() {
    FakePlayback fake;
    Channel<ActorPayload> channel(
        "test:local_player",
        1,
        [](Writer& w, ActorPayload const& v) { w.putI32(v.value); },
        [](Reader& r, ActorPayload& out) {
            out.value = r.getI32();
            return r.ok();
        }
    );
    fake.setRecording(true);
    fake.setCurrentTick(3);

    CHECK(channel.write(42, ActorPayload{1}));
    CHECK(fake.writes().size() == 1 && fake.writes()[0].actor == 42);

    fake.setLocalPlayer(42, 9001);
    auto const s = state();
    CHECK(s && s->recordedPlayerRuntimeId == 9001);
    CHECK(channel.write(42, ActorPayload{2}));
    CHECK(channel.write(7, ActorPayload{3}));
    CHECK(fake.writes().size() == 3);
    if (fake.writes().size() == 3) {
        CHECK(fake.writes()[1].actor == 9001);
        CHECK(fake.writes()[2].actor == 7);
    }

    fake.clearWrites();
    CHECK(channel.write(42, ActorPayload{4}));
    fake.replayAll();
    CHECK(!channel.hasRecords(42));
    auto const mapped = channel.latest(9001, 3);
    CHECK(mapped && mapped->value.value == 4 && mapped->actor == 9001);
}

void testWriterReaderRoundTripAndErrors() {
    Writer w;
    w.putBool(true);
    w.putBool(false);
    w.putU8(0xABu);
    w.putI8(-42);
    w.putU16(0x1234u);
    w.putI16(-12345);
    w.putU32(0x01020304u);
    w.putI32(-1000000);
    w.putU64(0x1122334455667788ULL);
    w.putI64(-9000000000000LL);
    w.putF32(3.25f);
    w.putF64(-123.456789);
    w.putString("hello-utf8-\xE4\xB8\xAD");
    w.putString("");
    std::vector<uint8_t> const blob{0xDE, 0xAD, 0xBE, 0xEF};
    w.putBytes(blob);
    w.putBytes(std::span<uint8_t const>{});
    CHECK(w.ok());

    // Verify little-endian encoding of u32 0x01020304 at offset 8 (1+1+1+1+2+2).
    auto const& bytes = w.data();
    CHECK(bytes[8] == 0x04u);
    CHECK(bytes[9] == 0x03u);
    CHECK(bytes[10] == 0x02u);
    CHECK(bytes[11] == 0x01u);

    Reader r(bytes);
    CHECK(r.ok());
    CHECK(!r.done());
    CHECK(r.getBool() == true);
    CHECK(r.getBool() == false);
    CHECK(r.getU8() == 0xABu);
    CHECK(r.getI8() == -42);
    CHECK(r.getU16() == 0x1234u);
    CHECK(r.getI16() == -12345);
    CHECK(r.getU32() == 0x01020304u);
    CHECK(r.getI32() == -1000000);
    CHECK(r.getU64() == 0x1122334455667788ULL);
    CHECK(r.getI64() == -9000000000000LL);
    CHECK(r.getF32() == 3.25f);
    CHECK(r.getF64() == -123.456789);
    CHECK(r.getString() == "hello-utf8-\xE4\xB8\xAD");
    CHECK(r.getString().empty());
    CHECK(r.getBytes() == blob);
    CHECK(r.getBytes().empty());
    CHECK(r.ok());
    CHECK(r.done());

    // Strict failures: truncated integer, sticky ok()
    {
        uint8_t const shortBuf[2] = {1, 2};
        Reader tr(shortBuf, sizeof(shortBuf));
        CHECK(tr.getU32() == 0u);
        CHECK(!tr.ok());
        CHECK(!tr.done());
        CHECK(tr.getU8() == 0u);
        CHECK(!tr.ok());
    }

    // Strict failure: trailing bytes -> ok() true, done() false
    {
        uint8_t const extraBuf[2] = {0x01, 0x02};
        Reader tr(extraBuf, sizeof(extraBuf));
        CHECK(tr.getU8() == 0x01u);
        CHECK(tr.ok());
        CHECK(!tr.done());
        CHECK(tr.remaining() == 1u);
    }

    // Strict failure: invalid bool value
    {
        uint8_t const badBool[1] = {0x02};
        Reader tr(badBool, sizeof(badBool));
        CHECK(tr.getBool() == false);
        CHECK(!tr.ok());
    }

    // Strict failure: truncated string & bytes lengths
    {
        uint8_t const badStr[3] = {0x05, 0x00, 'a'};
        Reader tr(badStr, sizeof(badStr));
        CHECK(tr.getString().empty());
        CHECK(!tr.ok());
    }
    {
        uint8_t const badBytes[5] = {0x10, 0x00, 0x00, 0x00, 0xFF};
        Reader tr(badBytes, sizeof(badBytes));
        CHECK(tr.getBytes().empty());
        CHECK(!tr.ok());
    }

    // Null pointer handling
    {
        Reader nullNonEmpty(nullptr, 4);
        CHECK(!nullNonEmpty.ok());
        Reader nullEmpty(nullptr, 0);
        CHECK(nullEmpty.ok());
        CHECK(nullEmpty.done());
    }

    // Oversized string fails Writer
    {
        Writer ow;
        std::string huge(70000, 'x');
        ow.putString(huge);
        CHECK(!ow.ok());
    }
}

void testRegistrationLifecycleAndThrottle() {
    TestClock::Guard clockGuard;
    FakePlayback fake;
    fake.setLoaded(false);

    Channel<SamplePayload> ch("test:throttle", 1);
    // Constructor must not register.
    CHECK(ch.status() == ChannelStatus::NotLoaded);
    CHECK(fake.registeredChannelCount() == 0u);

    // First attempt runs immediately while not loaded -> NotLoaded.
    CHECK(!ch.ensureRegistered());
    CHECK(ch.status() == ChannelStatus::NotLoaded);

    // Playback loads, but we are within the 1-second throttle window.
    fake.setLoaded(true);
    TestClock::advance(std::chrono::milliseconds(999));
    CHECK(!ch.ensureRegistered());
    CHECK(ch.status() == ChannelStatus::NotLoaded);
    CHECK(fake.registeredChannelCount() == 0u);

    // At >= 1s, retry runs and succeeds.
    TestClock::advance(std::chrono::milliseconds(1));
    CHECK(ch.ensureRegistered());
    CHECK(ch.status() == ChannelStatus::Registered);
    CHECK(ch.isRegistered());
    CHECK(fake.registeredChannelCount() == 1u);
}

void testStatusesUnsupportedAndRejected() {
    TestClock::Guard clockGuard;
    FakePlayback fake;

    // Unsupported: Playback is loaded but lacks mod data exports.
    fake.setSupported(false);
    CHECK(available());
    Channel<SamplePayload> ch("test:unsupported", 1);
    CHECK(!ch.ensureRegistered());
    CHECK(ch.status() == ChannelStatus::Unsupported);

    // Permanently stops retrying even when supported becomes true and time passes.
    fake.setSupported(true);
    TestClock::advance(std::chrono::seconds(10));
    CHECK(!ch.ensureRegistered());
    CHECK(ch.status() == ChannelStatus::Unsupported);

    // reset() allows retrying again.
    ch.reset();
    CHECK(ch.status() == ChannelStatus::NotLoaded);
    CHECK(ch.ensureRegistered());
    CHECK(ch.status() == ChannelStatus::Registered);

    // Rejected: duplicate channel name returns 0; retried at most once per second.
    Channel<SamplePayload> dup("test:unsupported", 1);
    CHECK(!dup.ensureRegistered());
    CHECK(dup.status() == ChannelStatus::Rejected);

    ch.reset();
    TestClock::advance(std::chrono::milliseconds(999));
    CHECK(!dup.hasRecords(1));
    CHECK(dup.status() == ChannelStatus::Rejected);

    TestClock::advance(std::chrono::milliseconds(1));
    CHECK(!dup.hasRecords(1));
    CHECK(dup.status() == ChannelStatus::Registered);
}

void testAutomaticRegistration() {
    TestClock::Guard clockGuard;
    {
        FakePlayback fake;
        Channel<SamplePayload> viaLatest("test:auto_latest", 1);
        Channel<SamplePayload> viaState("test:auto_state", 1);
        Channel<SamplePayload> viaWrite("test:auto_write", 1);
        CHECK(fake.registeredChannelCount() == 0u);

        CHECK(!viaLatest.latest(1, 0).has_value());
        CHECK(viaLatest.isRegistered());
        CHECK(!viaState.isRegistered());

        CHECK(state().has_value());
        CHECK(viaState.isRegistered());
        CHECK(viaWrite.isRegistered());
        CHECK(fake.registeredChannelCount() == 3u);
    }

    // Playback missing: attempts are rate-limited; a new Playback instance is picked up immediately.
    Channel<SamplePayload> late("test:auto_late", 1);
    CHECK(!state().has_value());
    CHECK(!late.hasRecords(1));
    CHECK(late.status() == ChannelStatus::NotLoaded);
    {
        FakePlayback fake;
        CHECK(state().has_value());
        CHECK(late.isRegistered());
        CHECK(fake.isChannelRegistered("test:auto_late"));

        fake.setRecording(true);
        Channel<SamplePayload> writer("test:auto_write_only", 1);
        CHECK(writer.write(1, SamplePayload{}));
        CHECK(fake.writes().size() == 1);
    }
}

void testDestructionSafety() {
    FakePlayback fake;
    {
        Channel<SamplePayload> ch("test:dtor_normal", 1);
        CHECK(ch.ensureRegistered());
        CHECK(fake.isChannelRegistered("test:dtor_normal"));
    }
    CHECK(!fake.isChannelRegistered("test:dtor_normal"));

    fake.setShutdownInProgress(true);
    {
        Channel<SamplePayload> ch("test:dtor_shutdown", 1);
        CHECK(ch.ensureRegistered());
    }
    CHECK(fake.isChannelRegistered("test:dtor_shutdown"));
    fake.setShutdownInProgress(false);

    fake.setPlaybackModuleLoaded(false);
    {
        Channel<SamplePayload> ch("test:dtor_unloaded", 1);
        CHECK(ch.ensureRegistered());
        ch.reset();
        CHECK(fake.isChannelRegistered("test:dtor_unloaded"));
        CHECK(ch.status() == ChannelStatus::NotLoaded);
    }
    CHECK(fake.isChannelRegistered("test:dtor_unloaded"));
    fake.setPlaybackModuleLoaded(true);
    CHECK(detail::canCallPlayback());
}

std::vector<uint8_t> encodeSample(SamplePayload const& p) {
    Writer w;
    Codec<SamplePayload>::write(w, p);
    return w.take();
}

void testCallbacksAtDefinition() {
    FakePlayback fake;
    int resets = 0;
    std::vector<int64_t> ticks;
    Channel<SamplePayload> ch("test:callbacks", 1, {
        .onRecord = [&](Record<SamplePayload> const& rec) { ticks.push_back(rec.tick); },
        .onReset = [&] { ++resets; },
    });
    CHECK(ch.ensureRegistered());
    CHECK(fake.deliver("test:callbacks", 3, 10, encodeSample({}), false));
    CHECK(ticks == std::vector<int64_t>{3});
    fake.reset();
    CHECK(resets == 1);

    // The setters still replace callbacks given at definition.
    ch.onRecord(nullptr);
    CHECK(fake.deliver("test:callbacks", 4, 10, encodeSample({}), false));
    CHECK(ticks.size() == 1u);
    CHECK(ch.latest(10, 4).has_value());

    // A static with only one callback; its constructor runs before Playback is reachable.
    static int staticRecords = 0;
    static Channel<SamplePayload> staticCh{"test:callbacks_static", 1, {.onRecord = [](Record<SamplePayload> const&) {
                                                                            ++staticRecords;
                                                                        }}};
    CHECK(staticCh.ensureRegistered());
    CHECK(fake.deliver("test:callbacks_static", 1, 10, encodeSample({}), false));
    CHECK(staticRecords == 1);
    staticCh.reset();

    Channel<CustomOnlyPayload> custom(
        "test:callbacks_custom",
        1,
        [](Writer& w, CustomOnlyPayload const& v) { w.putI64(v.id); },
        [](Reader& r, CustomOnlyPayload& v) {
            v.id = r.getI64();
            return r.ok();
        },
        {.onReset = [&] { ++resets; }}
    );
    CHECK(custom.ensureRegistered());
    fake.reset();
    CHECK(resets == 3);
}

void testSample() {
    FakePlayback fake;
    Channel<SamplePayload> ch("test:sample", 1);
    CHECK(ch.ensureRegistered());
    CHECK(!ch.sample(10, 5.0).has_value());

    for (auto const [tick, count] : {std::pair{4, 40}, {5, 50}, {5, 51}, {8, 80}}) {
        CHECK(fake.deliver("test:sample", tick, 10, encodeSample({false, count, 0.0f, "", {}}), false));
    }
    CHECK(!ch.sample(10, 3.99).has_value());
    CHECK(!ch.sample(10, -0.5).has_value());
    CHECK(!ch.sample(10, std::nan("")).has_value());
    CHECK(!ch.sample(20, 5.0).has_value());

    auto const first = ch.sample(10, 4.25);
    CHECK(first && first->current.tick == 4 && !first->previous && first->alpha == 0.25f);

    // Duplicates at one tick: current is the last of them, previous skips back to the tick before.
    auto const onTick = ch.sample(10, 5.0);
    CHECK(onTick && onTick->current.value.count == 51 && onTick->alpha == 0.0f);
    CHECK(onTick && onTick->previous && onTick->previous->value.count == 40);
    CHECK(onTick && &onTick->current == &ch.sample(10, 5.5)->current);

    // Gap: nothing was recorded at floor(t), so the state did not change during that tick; hold.
    auto const gap = ch.sample(10, 6.5);
    CHECK(gap && gap->current.value.count == 51 && !gap->previous && gap->alpha == 0.5f);
    auto const afterGap = ch.sample(10, 8.5);
    CHECK(afterGap && afterGap->current.tick == 8 && afterGap->previous && afterGap->previous->value.count == 51);

    auto const distant = ch.sample(10, 1e30);
    CHECK(distant && distant->current.tick == 8 && !distant->previous && distant->alpha < 1.0f);
    fake.reset();
    CHECK(!ch.sample(10, 5.0).has_value());
}

void testSampleRealDeliveryOrder() {
    TestClock::Guard clockGuard;
    FakePlayback fake;
    Channel<SamplePayload> ch("test:sample_order", 1);
    fake.setRecording(true);
    // ratio = tick at ticks 0..3, unchanged (not written) at 4 and 5, then 6 at tick 6.
    for (int64_t const tick : {0, 1, 2, 3, 6}) {
        fake.setCurrentTick(tick);
        CHECK(ch.write(10, SamplePayload{false, 0, static_cast<float>(tick), "", {}}));
    }
    fake.setRecording(false);
    float const stateAt[] = {0.0f, 1.0f, 2.0f, 3.0f, 3.0f, 3.0f, 6.0f, 6.0f};

    auto const smooth = [&](double t) -> std::optional<float> {
        auto const s = ch.sample(10, t);
        if (!s) {
            return std::nullopt;
        }
        float const from = s->previous ? s->previous->value.ratio : s->current.value.ratio;
        return std::lerp(from, s->current.value.ratio, s->alpha);
    };

    fake.setReplay(true);
    fake.setCurrentTick(0);
    for (int64_t tick = 0; tick < 8; ++tick) {
        fake.advanceTick();
        // Export publishes the partial too; the frame alpha passed in must then be ignored.
        fake.state().isExporting = (tick % 2) == 1;
        for (float const partial : {0.0f, 0.5f}) {
            fake.setReplayPartial(partial);
            auto const st = state();
            double const t = st ? replayTick(*st, 0.9f) : -1.0;
            CHECK(t == static_cast<double>(tick) + partial);
            auto const s = ch.sample(10, t);
            auto const latest = ch.latest(10, tick);
            CHECK(s && latest && s->current.tick == latest->tick && s->current.value == latest->value);
            // Vanilla entity timeline: lerp(state[N - 1], state[N], partial) after tick N ran.
            float const want = std::lerp(stateAt[tick == 0 ? 0 : tick - 1], stateAt[tick], partial);
            auto const got = smooth(t);
            CHECK(got && std::fabs(*got - want) < 1e-6f);
        }
        if (tick == 6) {
            // Paused: the clock and partial stay put, so every frame shows the same value.
            fake.setReplay(true, true);
            fake.setReplayPartial(0.25f);
            auto const st = state();
            auto const a = st ? smooth(replayTick(*st)) : std::nullopt;
            auto const b = st ? smooth(replayTick(*st, 0.75f)) : std::nullopt;
            CHECK(a && b && *a == *b && std::fabs(*a - 3.75f) < 1e-6f);
            fake.setReplay(true, false);
        }
    }
}
std::string readSourceFile(char const* relativePath) {
    std::ifstream in(std::string(PLAYBACK_SDK_SOURCE_DIR) + "/" + relativePath, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void testEmbeddedAbiMatchesAbiHeader() {
    auto const abi = readSourceFile("include/playback/sdk/abi.h");
    auto const hpp = readSourceFile("include/playback/sdk/playback.hpp");
    constexpr std::string_view open = "// <abi.h>\n";
    constexpr std::string_view close = "// </abi.h>\n";
    auto const begin = hpp.find(open);
    auto const end = hpp.find(close);
    CHECK(!abi.empty());
    CHECK(begin != std::string::npos && end != std::string::npos && begin < end);
    if (begin != std::string::npos && end != std::string::npos && begin < end) {
        auto const start = begin + open.size();
        CHECK(std::string_view(hpp).substr(start, end - start) == abi);
    }
}

void testWriteValidationAndCallableCodec() {
    TestClock::Guard clockGuard;
    FakePlayback fake;
    fake.setRecording(false);

    Channel<SamplePayload> ch("test:write", 2);
    SamplePayload p{true, 7, 0.25f, "gun", {1, 2, 3}};

    // Not recording -> false, nothing captured.
    CHECK(!ch.write(100, p));
    CHECK(ch.isRegistered());
    CHECK(fake.writes().empty());

    // Recording paused -> false, nothing captured.
    fake.setRecording(true, true);
    CHECK(!ch.write(100, p));
    CHECK(fake.writes().empty());

    // Recording active -> succeeds and captures tick, actor, version, bytes.
    fake.setRecording(true, false);
    fake.setCurrentTick(55);
    CHECK(ch.write(100, p));
    CHECK(fake.writes().size() == 1u);
    CHECK(fake.writes()[0].tick == 55);
    CHECK(fake.writes()[0].actor == 100);
    CHECK(fake.writes()[0].channelVersion == 2u);

    // Oversize write (> PLAYBACK_MOD_DATA_MAX_RECORD_SIZE) returns false.
    SamplePayload tooBig = p;
    tooBig.extra.assign(PLAYBACK_MOD_DATA_MAX_RECORD_SIZE + 1, 0x5Au);
    CHECK(!ch.write(100, tooBig));
    CHECK(fake.writes().size() == 1u);

    // Custom encode/decode callables without Codec<T> specialization.
    Channel<CustomOnlyPayload> custom(
        "test:custom",
        3,
        [](Writer& w, CustomOnlyPayload const& v) {
            w.putI64(v.id);
            w.putString(v.tag);
        },
        [](Reader& r, CustomOnlyPayload& out) {
            out.id = r.getI64();
            out.tag = r.getString();
            return r.ok();
        }
    );
    fake.setCurrentTick(60);
    CHECK(custom.write(200, CustomOnlyPayload{99, "alpha"}));
    fake.replayAll(false);
    auto const got = custom.latest(200, 60);
    CHECK(got.has_value());
    if (got) {
        CHECK(got->tick == 60);
        CHECK(got->actor == 200);
        CHECK(!got->catchUp);
        CHECK(got->value == (CustomOnlyPayload{99, "alpha"}));
    }
}

void testStoreOrderingQueriesCatchUpResetAndDisabledStore() {
    FakePlayback fake;
    Channel<SamplePayload> ch("test:store", 1);
    CHECK(ch.ensureRegistered());

    auto encodePayload = [](SamplePayload const& p) {
        Writer w;
        Codec<SamplePayload>::write(w, p);
        return w.take();
    };

    std::vector<int32_t> callbackOrder;
    bool callbackSawStoredRecord = true;
    ch.onRecord([&](Record<SamplePayload> const& rec) {
        callbackOrder.push_back(rec.value.count);
        auto const found = ch.latest(rec.actor, rec.tick);
        if (!found || found->tick != rec.tick) {
            callbackSawStoredRecord = false;
        }
    });

    uint64_t onResetCalls = 0;
    bool resetSawClearedStore = false;
    uint64_t resetCountInsideCallback = 0;
    ch.onReset([&]() {
        ++onResetCalls;
        resetSawClearedStore = !ch.hasRecords(10);
        resetCountInsideCallback = ch.resetCount();
    });

    // Deliver out-of-order and equal ticks.
    CHECK(fake.deliver("test:store", 20, 10, encodePayload({false, 200, 0.0f, "t20", {}}), false));
    CHECK(fake.deliver("test:store", 5, 10, encodePayload({false, 50, 0.0f, "t5", {}}), true));
    CHECK(fake.deliver("test:store", 10, 10, encodePayload({false, 101, 0.0f, "t10a", {}}), false));
    CHECK(fake.deliver("test:store", 10, 10, encodePayload({false, 102, 0.0f, "t10b", {}}), true));
    CHECK(fake.deliver("test:store", 10, 10, encodePayload({false, 103, 0.0f, "t10c", {}}), false));
    CHECK(fake.deliver("test:store", 15, 10, encodePayload({false, 150, 0.0f, "t15", {}}), false));
    CHECK(fake.deliver("test:store", 10, 20, encodePayload({true, 999, 1.0f, "other", {}}), false));

    CHECK(callbackSawStoredRecord);
    CHECK(callbackOrder.size() == 7u);
    CHECK(ch.hasRecords(10));
    CHECK(ch.hasRecords(20));
    CHECK(!ch.hasRecords(30));

    // latest() bounds and stability for equal ticks
    CHECK(!ch.latest(10, 4).has_value());
    auto const at5 = ch.latest(10, 5);
    CHECK(at5.has_value() && at5->value.count == 50 && at5->catchUp);
    auto const at10 = ch.latest(10, 10);
    CHECK(at10.has_value() && at10->value.count == 103 && !at10->catchUp);
    auto const at12 = ch.latest(10, 12);
    CHECK(at12.has_value() && at12->value.count == 103);
    auto const at99 = ch.latest(10, 99);
    CHECK(at99.has_value() && at99->value.count == 200);

    // range() inclusive and stable order
    auto const r = ch.range(10, 10, 15);
    CHECK(r.size() == 4u);
    if (r.size() == 4u) {
        CHECK(r[0].tick == 10 && r[0].value.count == 101 && !r[0].catchUp);
        CHECK(r[1].tick == 10 && r[1].value.count == 102 && r[1].catchUp);
        CHECK(r[2].tick == 10 && r[2].value.count == 103 && !r[2].catchUp);
        CHECK(r[3].tick == 15 && r[3].value.count == 150 && !r[3].catchUp);
    }
    CHECK(ch.range(10, 15, 10).empty());
    CHECK(ch.range(999, 0, 100).empty());

    // reset() clears store, bumps resetCount, invokes onReset
    fake.reset();
    CHECK(!ch.hasRecords(10));
    CHECK(!ch.hasRecords(20));
    CHECK(ch.resetCount() == 1u);
    CHECK(onResetCalls == 1u);
    CHECK(resetSawClearedStore);
    CHECK(resetCountInsideCallback == 1u);

    // Disabled built-in store still delivers to callback
    ch.setStoreRecords(false);
    int32_t lastDelivered = 0;
    ch.onRecord([&](Record<SamplePayload> const& rec) { lastDelivered = rec.value.count; });
    CHECK(fake.deliver("test:store", 30, 10, encodePayload({false, 321, 0.0f, "nostore", {}}), true));
    CHECK(!ch.hasRecords(10));
    CHECK(lastDelivered == 321);

    // replayAll with catchUp flag
    fake.setRecording(true);
    fake.setCurrentTick(77);
    CHECK(ch.write(42, {true, 777, 0.5f, "replayed", {9}}));
    bool sawCatchUp = false;
    ch.setStoreRecords(true);
    ch.onRecord([&](Record<SamplePayload> const& rec) { sawCatchUp = rec.catchUp; });
    fake.replayAll(true);
    CHECK(sawCatchUp);
    auto const rep = ch.latest(42, 77);
    CHECK(rep.has_value() && rep->catchUp && rep->value.count == 777);
}

void testErrorsDestructorAndExceptionSafety() {
    FakePlayback fake;

    {
        Channel<SamplePayload> ch("test:errors", 2);
        CHECK(ch.ensureRegistered());
        CHECK(fake.isChannelRegistered("test:errors"));

        Writer valid;
        Codec<SamplePayload>::write(valid, SamplePayload{true, 1, 0.5f, "ok", {7}});
        auto const validBytes = valid.data();

        // Wrong channelVersion
        CHECK(fake.deliver("test:errors", 1, 1, 1u, validBytes, false));
        CHECK(ch.decodeErrors() == 1u);
        CHECK(!ch.hasRecords(1));

        // Truncated bytes
        std::vector<uint8_t> truncated(validBytes.begin(), validBytes.begin() + 3);
        CHECK(fake.deliver("test:errors", 2, 1, 2u, truncated, false));
        CHECK(ch.decodeErrors() == 2u);

        // Trailing bytes
        std::vector<uint8_t> trailing = validBytes;
        trailing.push_back(0xFFu);
        CHECK(fake.deliver("test:errors", 3, 1, 2u, trailing, false));
        CHECK(ch.decodeErrors() == 3u);

        // Malformed raw struct (too small structSize)
        PlaybackModDataRecord badRaw{};
        badRaw.structSize = 4;
        badRaw.channelVersion = 2;
        CHECK(fake.deliverRaw("test:errors", badRaw));
        CHECK(ch.decodeErrors() == 4u);

        // Malformed raw struct (non-zero size with null data)
        PlaybackModDataRecord nullDataRaw{};
        nullDataRaw.structSize = static_cast<uint32_t>(sizeof(PlaybackModDataRecord));
        nullDataRaw.channelVersion = 2;
        nullDataRaw.size = 4;
        nullDataRaw.data = nullptr;
        CHECK(fake.deliverRaw("test:errors", nullDataRaw));
        CHECK(ch.decodeErrors() == 5u);

        // Callback exceptions must not escape C boundary
        ch.onRecord([](Record<SamplePayload> const&) { throw std::runtime_error("boom record"); });
        ch.onReset([]() { throw std::runtime_error("boom reset"); });

        CHECK(fake.deliver("test:errors", 4, 1, 2u, validBytes, false));
        CHECK(ch.decodeErrors() == 6u);
        CHECK(ch.hasRecords(1)); // stored before onRecord threw

        fake.reset();
        CHECK(ch.decodeErrors() == 7u);
        CHECK(ch.resetCount() == 1u);
        CHECK(!ch.hasRecords(1));
    }

    // Destructor unregistered the channel
    CHECK(!fake.isChannelRegistered("test:errors"));
    CHECK(fake.registeredChannelCount() == 0u);

    // Decoder exception must not escape C boundary
    Channel<CustomOnlyPayload> throwingDecoder(
        "test:throw_decode",
        1,
        [](Writer& w, CustomOnlyPayload const& v) { w.putI64(v.id); },
        [](Reader&, CustomOnlyPayload&) -> bool { throw std::runtime_error("boom decode"); }
    );
    CHECK(throwingDecoder.ensureRegistered());
    uint8_t const dummy[8]{};
    CHECK(fake.deliver("test:throw_decode", 1, 1, std::span<uint8_t const>(dummy, sizeof(dummy)), false));
    CHECK(throwingDecoder.decodeErrors() == 1u);
    CHECK(!throwingDecoder.hasRecords(1));
}

std::vector<uint8_t> migratedV1Bytes(int16_t count) {
    Writer w;
    w.putI16(count);
    return w.take();
}

std::vector<uint8_t> migratedV2Bytes(int32_t count, float scale) {
    Writer w;
    w.putI32(count);
    w.putF32(scale);
    return w.take();
}

void testVersionedDecode() {
    static_assert(detail::CodecVersionedRead<MigratedPayload> && !detail::CodecRead<MigratedPayload>);
    static_assert(detail::CodecRead<SamplePayload> && !detail::CodecVersionedRead<SamplePayload>);
    static_assert(detail::CodecRead<BothReadsPayload> && detail::CodecVersionedRead<BothReadsPayload>);

    FakePlayback fake;

    {
        Channel<MigratedPayload> ch("test:migrate", 2);
        CHECK(ch.ensureRegistered());
        CHECK(fake.deliver("test:migrate", 1, 5, 1u, migratedV1Bytes(11)));
        CHECK(fake.deliver("test:migrate", 2, 5, 2u, migratedV2Bytes(22, 0.5f)));
        CHECK(fake.deliver("test:migrate", 3, 5, 3u, migratedV2Bytes(33, 0.25f)));
        CHECK(ch.decodeErrors() == 1u);

        auto const r1 = ch.latest(5, 1);
        CHECK(r1 && r1->value.count == 11 && r1->value.scale == 1.0f && r1->version == 1u);
        auto const r2 = ch.latest(5, 2);
        CHECK(r2 && r2->value.count == 22 && r2->value.scale == 0.5f && r2->version == 2u);
        auto const r3 = ch.latest(5, 3);
        CHECK(r3 && r3->tick == 2);

        fake.setRecording(true);
        fake.setCurrentTick(4);
        CHECK(ch.write(5, MigratedPayload{7, 2.0f}));
        CHECK(fake.writes().size() == 1 && fake.writes()[0].channelVersion == 2u);
        fake.setRecording(false);
        fake.clearWrites();
    }

    {
        Channel<SamplePayload> strict("test:strict", 2);
        CHECK(strict.ensureRegistered());
        Writer w;
        Codec<SamplePayload>::write(w, SamplePayload{true, 9, 0.5f, "v", {}});
        CHECK(fake.deliver("test:strict", 1, 5, 1u, w.data()));
        CHECK(strict.decodeErrors() == 1u);
        CHECK(!strict.hasRecords(5));
        CHECK(fake.deliver("test:strict", 2, 5, 2u, w.data()));
        auto const rec = strict.latest(5, 2);
        CHECK(rec && rec->value.count == 9 && rec->version == 2u);
    }

    {
        Channel<BothReadsPayload> both("test:both", 1);
        CHECK(both.ensureRegistered());
        uint8_t const zero[1]{};
        CHECK(fake.deliver("test:both", 1, 5, 4u, std::span<uint8_t const>(zero, 1)));
        auto const rec = both.latest(5, 1);
        CHECK(rec && rec->value.via == 3 && rec->version == 4u);
    }

    {
        auto encode = [](Writer& w, MigratedPayload const& v) { Codec<MigratedPayload>::write(w, v); };
        auto plainDecode = [](Reader& r, MigratedPayload& out) {
            out.count = r.getI32();
            out.scale = r.getF32();
            return r.ok();
        };
        auto versionedDecode = [](Reader& r, MigratedPayload& out, uint32_t recordedVersion) {
            return Codec<MigratedPayload>::read(r, out, recordedVersion);
        };
        using Ch = Channel<MigratedPayload>;
        static_assert(std::is_constructible_v<Ch, std::string, uint32_t, Ch::EncodeFn, decltype(plainDecode)>);
        static_assert(std::is_constructible_v<Ch, std::string, uint32_t, Ch::EncodeFn, decltype(versionedDecode)>);

        Ch plain("test:plain_callable", 2, encode, plainDecode);
        Ch versioned("test:versioned_callable", 2, encode, versionedDecode);
        CHECK(plain.ensureRegistered());
        CHECK(versioned.ensureRegistered());

        CHECK(fake.deliver("test:plain_callable", 1, 5, 1u, migratedV1Bytes(11)));
        CHECK(plain.decodeErrors() == 1u);
        CHECK(!plain.hasRecords(5));
        CHECK(fake.deliver("test:plain_callable", 2, 5, 2u, migratedV2Bytes(22, 0.5f)));
        auto const plainRec = plain.latest(5, 2);
        CHECK(plainRec && plainRec->value.count == 22 && plainRec->version == 2u);

        CHECK(fake.deliver("test:versioned_callable", 1, 5, 1u, migratedV1Bytes(11)));
        CHECK(fake.deliver("test:versioned_callable", 2, 5, 3u, migratedV2Bytes(33, 0.25f)));
        CHECK(versioned.decodeErrors() == 1u);
        auto const migrated = versioned.latest(5, 2);
        CHECK(migrated && migrated->tick == 1 && migrated->value.count == 11 && migrated->version == 1u);
    }
}

static_assert(offsetof(PlaybackCompatState, replayClockTick) + sizeof(int64_t) == 80);
static_assert(offsetof(PlaybackCompatState, isCatchingUp) == 80);
static_assert(sizeof(PlaybackCompatState) == 88);

void testCatchingUp() {
    {
        FakePlayback fake;
        fake.setLoaded(false);
        CHECK(!isCatchingUp());
    }

    FakePlayback fake;
    CHECK(!isCatchingUp());
    auto const s0 = state();
    CHECK(s0 && !s0->isCatchingUp);

    fake.state().isCatchingUp = true;
    auto const s1 = state();
    CHECK(s1 && s1->isCatchingUp);
    CHECK(isCatchingUp());

    fake.setReportedStateSize(80u);
    auto const old = state();
    CHECK(old && !old->isCatchingUp && old->isReplayActive == fake.state().isReplayActive);
    CHECK(!isCatchingUp());
    fake.setReportedStateSize(81u);
    CHECK(isCatchingUp());
    fake.setReportedStateSize(std::nullopt);
    fake.state().isCatchingUp = false;
    CHECK(!isCatchingUp());

    Channel<MigratedPayload> ch("test:catching_up", 2);
    CHECK(ch.ensureRegistered());
    int calls = 0;
    int agreed = 0;
    ch.onRecord([&](Record<MigratedPayload> const& rec) {
        ++calls;
        auto const s = state();
        if (s && s->isCatchingUp == rec.catchUp && isCatchingUp() == rec.catchUp) {
            ++agreed;
        }
    });
    CHECK(fake.deliver("test:catching_up", 1, 5, migratedV2Bytes(1, 1.0f), true));
    CHECK(!isCatchingUp());
    CHECK(fake.deliver("test:catching_up", 2, 5, migratedV2Bytes(2, 1.0f), false));

    fake.setRecording(true);
    fake.setCurrentTick(3);
    CHECK(ch.write(5, MigratedPayload{3, 1.0f}));
    fake.setRecording(false);
    fake.replayAll(true);
    CHECK(!isCatchingUp());
    fake.replayAll(false);
    CHECK(calls == 4);
    CHECK(agreed == 4);
    CHECK(!isCatchingUp());
}

} // namespace

int main() {
    testStateAndReplayTick();
    testWriterReaderRoundTripAndErrors();
    testRegistrationLifecycleAndThrottle();
    testStatusesUnsupportedAndRejected();
    testWriteValidationAndCallableCodec();
    testStoreOrderingQueriesCatchUpResetAndDisabledStore();
    testErrorsDestructorAndExceptionSafety();
    testLocalPlayerMapping();
    testVersionedDecode();
    testCatchingUp();
    testAutomaticRegistration();
    testDestructionSafety();
    testCallbacksAtDefinition();
    testSample();
    testSampleRealDeliveryOrder();
    testEmbeddedAbiMatchesAbiHeader();

    std::printf("playback-sdk tests: %d passed, %d failed\n", gPassed, gFailed);
    return gFailed == 0 ? 0 : 1;
}
