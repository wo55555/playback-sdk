#include "playback/sdk/sdk.hpp"
#include "playback/sdk/testing.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

int gPassed = 0;
int gFailed = 0;

#define CHECK(...)                                                                                   \
    do {                                                                                             \
        if ((__VA_ARGS__)) {                                                                         \
            ++gPassed;                                                                               \
        } else {                                                                                     \
            ++gFailed;                                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__);              \
        }                                                                                            \
    } while (false)

bool nearF(float a, float b, float eps = 1e-4f) noexcept { return std::fabs(a - b) <= eps; }
bool nearD(double a, double b, double eps = 1e-6) noexcept { return std::fabs(a - b) <= eps; }

// --- Test types for Schema & Codec ---

enum class Color : uint8_t {
    Red = 1,
    Green = 2,
    Blue = 3,
};

enum class SignedMode : int16_t {
    Reverse = -2,
    Idle = 0,
    Forward = 5,
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    bool operator==(Vec3 const&) const = default;
};

struct PoseV1 {
    Vec3 pos{};
    float yaw = 0.0f;
    bool operator==(PoseV1 const&) const = default;
};

struct PoseV2 {
    Vec3 pos{};
    float yaw = 0.0f;
    Vec3 velocity{};
    std::string tag;
    bool operator==(PoseV2 const&) const = default;
};

struct MigratedConstexpr {
    bool enabled = false;
    int32_t level = 0;
    std::string label;
    double weight = 0.0;
    int32_t tier = 0;
    bool operator==(MigratedConstexpr const&) const = default;
};

struct MigratedFnForm {
    uint16_t id = 0;
    std::string name;
    float ratio = 0.0f;
    bool operator==(MigratedFnForm const&) const = default;
};

struct MinVersionGuarded {
    uint32_t a = 0;
    uint32_t b = 0;
    bool operator==(MinVersionGuarded const&) const = default;
};

struct VarintPacket {
    int16_t s16 = 0;
    int32_t s32 = 0;
    int64_t s64 = 0;
    uint8_t u8 = 0;
    uint16_t u16 = 0;
    uint64_t u64 = 0;
    bool operator==(VarintPacket const&) const = default;
};

struct BlendSample {
    bool active = false;
    int32_t mode = 0;
    float linearF = 0.0f;
    double linearD = 0.0;
    float yawDeg = 0.0f;
    double rollRad = 0.0;
    Vec3 position{};
    bool operator==(BlendSample const&) const = default;
};

struct ConditionalLight {
    bool on = false;
    float brightness = 0.0f;
    bool operator==(ConditionalLight const&) const = default;
};

struct LightV1 {
    bool on = false;
    float brightness = 0.0f;
    bool operator==(LightV1 const&) const = default;
};

struct LightV2 {
    bool on = false;
    float brightness = 0.0f;
    float range = 0.0f;
    std::string color;
    bool operator==(LightV2 const&) const = default;
};

struct ActorAura {
    bool glowing = false;
    float intensity = 0.0f;
    float yawDeg = 0.0f;
    bool operator==(ActorAura const&) const = default;
};

struct WorldWeather {
    uint8_t kind = 0;
    float rainStrength = 0.0f;
    bool operator==(WorldWeather const&) const = default;
};

struct ClickEvent {
    uint8_t button = 0;
    float pitch = 1.0f;
    std::string tag;
    bool operator==(ClickEvent const&) const = default;
};

struct PodMirrorData {
    uint64_t a = 0;
    uint64_t b = 0;
    uint64_t c = 0;
    bool operator==(PodMirrorData const&) const = default;
};

struct NonPodMirrorData {
    uint64_t a = 0;
    uint64_t b = 0;
    uint64_t c = 0;
    std::string label;
    bool operator==(NonPodMirrorData const&) const = default;
};

} // namespace

template <>
struct playback::sdk::Schema<Vec3> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&Vec3::x).lerp(),
        field(&Vec3::y).lerp(),
        field(&Vec3::z).lerp(),
    };
};

template <>
struct playback::sdk::Schema<PoseV1> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&PoseV1::pos).lerp(),
        field(&PoseV1::yaw).lerpAngleDeg(),
    };
};

template <>
struct playback::sdk::Schema<PoseV2> {
    static constexpr uint32_t version = 2;
    static constexpr auto fields = std::tuple{
        field(&PoseV2::pos).lerp(),
        field(&PoseV2::yaw).lerpAngleDeg(),
        field(&PoseV2::velocity).since(2).lerp(),
        field(&PoseV2::tag).since(2, "idle"),
    };
};

template <>
struct playback::sdk::Schema<MigratedConstexpr> {
    static constexpr uint32_t version = 3;
    static constexpr uint32_t minVersion = 1;
    static constexpr auto fields = std::tuple{
        field(&MigratedConstexpr::enabled),
        field(&MigratedConstexpr::level).varint(),
        field(&MigratedConstexpr::label).since(2, "fallback"),
        field(&MigratedConstexpr::weight).since(2, 1.5).lerp(),
        field(&MigratedConstexpr::tier).since(3, 42).varint(),
    };
};

template <>
struct playback::sdk::Schema<MigratedFnForm> {
    static constexpr uint32_t version = 2;
    static auto fields() {
        return std::tuple{
            field(&MigratedFnForm::id).varint(),
            field(&MigratedFnForm::name).since(2, std::string("fn-default")),
            field(&MigratedFnForm::ratio).since(2, 0.75f).lerp(),
        };
    }
};

template <>
struct playback::sdk::Schema<MinVersionGuarded> {
    static constexpr uint32_t version = 3;
    static constexpr uint32_t minVersion = 2;
    static constexpr auto fields = std::tuple{
        field(&MinVersionGuarded::a),
        field(&MinVersionGuarded::b).since(3, 99u),
    };
};

template <>
struct playback::sdk::Schema<VarintPacket> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&VarintPacket::s16).varint(),
        field(&VarintPacket::s32).varint(),
        field(&VarintPacket::s64).varint(),
        field(&VarintPacket::u8).varint(),
        field(&VarintPacket::u16).varint(),
        field(&VarintPacket::u64).varint(),
    };
};

template <>
struct playback::sdk::Schema<BlendSample> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&BlendSample::active).step(),
        field(&BlendSample::mode),
        field(&BlendSample::linearF).lerp(),
        field(&BlendSample::linearD).lerp(),
        field(&BlendSample::yawDeg).lerpAngleDeg(),
        field(&BlendSample::rollRad).lerpAngleRad(),
        field(&BlendSample::position).lerp(),
    };
};

template <>
struct playback::sdk::Schema<ConditionalLight> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&ConditionalLight::on),
        field(&ConditionalLight::brightness).lerp(),
    };
};

template <>
struct playback::sdk::Lerp<ConditionalLight> {
    static ConditionalLight blend(ConditionalLight const& prev, ConditionalLight const& curr, float alpha) noexcept {
        if (prev.on != curr.on) {
            return curr;
        }
        return ConditionalLight{curr.on, Lerp<float>::blend(prev.brightness, curr.brightness, alpha)};
    }
};

template <>
struct playback::sdk::Schema<LightV1> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&LightV1::on),
        field(&LightV1::brightness).lerp(),
    };
};

template <>
struct playback::sdk::Schema<LightV2> {
    static constexpr uint32_t version = 2;
    static constexpr auto fields = std::tuple{
        field(&LightV2::on),
        field(&LightV2::brightness).lerp(),
        field(&LightV2::range).since(2, 12.5f).lerp(),
        field(&LightV2::color).since(2, "warm"),
    };
};

template <>
struct playback::sdk::Schema<ActorAura> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&ActorAura::glowing),
        field(&ActorAura::intensity).lerp(),
        field(&ActorAura::yawDeg).lerpAngleDeg(),
    };
};

template <>
struct playback::sdk::Schema<WorldWeather> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&WorldWeather::kind),
        field(&WorldWeather::rainStrength).lerp(),
    };
};

template <>
struct playback::sdk::Schema<ClickEvent> {
    static constexpr uint32_t version = 1;
    static constexpr auto fields = std::tuple{
        field(&ClickEvent::button),
        field(&ClickEvent::pitch),
        field(&ClickEvent::tag),
    };
};

static_assert(playback::sdk::RenderMirror<PodMirrorData>::kLockFree);
static_assert(!playback::sdk::RenderMirror<NonPodMirrorData>::kLockFree);

namespace {

using namespace playback::sdk;
using playback::sdk::testing::FakePlayback;

template <class T>
bool roundTripValue(T const& in, T& out) {
    Writer w;
    Codec<T>::write(w, in);
    if (!w.ok()) {
        return false;
    }
    Reader r(w.view());
    return Codec<T>::read(r, out) && r.ok() && r.done();
}

void testSchemaAndBuiltinCodecs() {
    // 1. Primitive codecs.
    {
        bool bOut = false;
        CHECK(roundTripValue(true, bOut) && bOut == true);
        CHECK(roundTripValue(false, bOut) && bOut == false);

        uint8_t u8Out = 0;
        CHECK(roundTripValue(uint8_t{251}, u8Out) && u8Out == 251);
        uint16_t u16Out = 0;
        CHECK(roundTripValue(uint16_t{61234}, u16Out) && u16Out == 61234);
        uint32_t u32Out = 0;
        CHECK(roundTripValue(uint32_t{0xDEADBEEFu}, u32Out) && u32Out == 0xDEADBEEFu);
        uint64_t u64Out = 0;
        CHECK(roundTripValue(uint64_t{0x0123456789ABCDEFull}, u64Out) && u64Out == 0x0123456789ABCDEFull);

        int8_t i8Out = 0;
        CHECK(roundTripValue(int8_t{-123}, i8Out) && i8Out == -123);
        int16_t i16Out = 0;
        CHECK(roundTripValue(int16_t{-32001}, i16Out) && i16Out == -32001);
        int32_t i32Out = 0;
        CHECK(roundTripValue(int32_t{-123456789}, i32Out) && i32Out == -123456789);
        int64_t i64Out = 0;
        CHECK(roundTripValue(int64_t{-9000000000000000000LL}, i64Out) && i64Out == -9000000000000000000LL);

        float fOut = 0.0f;
        CHECK(roundTripValue(-3.25f, fOut) && nearF(fOut, -3.25f));
        double dOut = 0.0;
        CHECK(roundTripValue(123456.789012, dOut) && nearD(dOut, 123456.789012));

        std::string sOut;
        CHECK(roundTripValue(std::string("hello-playback-sdk"), sOut) && sOut == "hello-playback-sdk");
        CHECK(roundTripValue(std::string(), sOut) && sOut.empty());
    }

    // 2. Enum, array, vector<uint8_t>, vector<int32_t>, optional<string>.
    {
        Color cOut = Color::Red;
        CHECK(roundTripValue(Color::Blue, cOut) && cOut == Color::Blue);
        SignedMode smOut = SignedMode::Idle;
        CHECK(roundTripValue(SignedMode::Reverse, smOut) && smOut == SignedMode::Reverse);

        std::array<float, 3> arrIn{1.5f, -2.5f, 3.75f};
        std::array<float, 3> arrOut{};
        CHECK(roundTripValue(arrIn, arrOut) && arrOut == arrIn);

        std::vector<uint8_t> bytesIn{0x00, 0x7F, 0x80, 0xFF, 0x42};
        std::vector<uint8_t> bytesOut;
        CHECK(roundTripValue(bytesIn, bytesOut) && bytesOut == bytesIn);

        std::vector<int32_t> intsIn{-100, 0, 42, 999999};
        std::vector<int32_t> intsOut;
        CHECK(roundTripValue(intsIn, intsOut) && intsOut == intsIn);

        std::vector<int32_t> emptyIntsOut{1, 2, 3};
        CHECK(roundTripValue(std::vector<int32_t>{}, emptyIntsOut) && emptyIntsOut.empty());

        std::optional<std::string> optNone = std::nullopt;
        std::optional<std::string> optOut = std::string("stale");
        CHECK(roundTripValue(optNone, optOut) && !optOut.has_value());

        std::optional<std::string> optSome = std::string("present");
        CHECK(roundTripValue(optSome, optOut) && optOut.has_value() && *optOut == "present");
    }

    // 3. Schema<T> constexpr tuple form + v1 -> v2 -> v3 migration & version bounds.
    {
        // Encode v1 manually: enabled, level (varint).
        Writer w1;
        w1.boolean(true);
        w1.varint(-77);
        CHECK(w1.ok());

        MigratedConstexpr fromV1{};
        Reader r1(w1.view());
        CHECK(Codec<MigratedConstexpr>::read(r1, fromV1, 1u));
        CHECK(r1.done());
        CHECK(fromV1.enabled == true);
        CHECK(fromV1.level == -77);
        CHECK(fromV1.label == "fallback");
        CHECK(nearD(fromV1.weight, 1.5));
        CHECK(fromV1.tier == 42);

        // Encode v2 manually: enabled, level, label, weight.
        Writer w2;
        w2.boolean(false);
        w2.varint(1234);
        w2.string("v2-label");
        w2.f64(9.25);
        CHECK(w2.ok());

        MigratedConstexpr fromV2{};
        Reader r2(w2.view());
        CHECK(Codec<MigratedConstexpr>::read(r2, fromV2, 2u));
        CHECK(r2.done());
        CHECK(fromV2.enabled == false);
        CHECK(fromV2.level == 1234);
        CHECK(fromV2.label == "v2-label");
        CHECK(nearD(fromV2.weight, 9.25));
        CHECK(fromV2.tier == 42);

        // Encode v3 via Codec<MigratedConstexpr>::write.
        MigratedConstexpr fullIn{true, -999, "v3-label", 4.5, -17};
        Writer w3;
        Codec<MigratedConstexpr>::write(w3, fullIn);
        CHECK(w3.ok());

        MigratedConstexpr fromV3{};
        Reader r3(w3.view());
        CHECK(Codec<MigratedConstexpr>::read(r3, fromV3, 3u));
        CHECK(r3.done());
        CHECK(fromV3 == fullIn);

        // Version rejection: 0, < minVersion, > version.
        MigratedConstexpr bad{};
        {
            Reader rZero(w3.view());
            CHECK(!Codec<MigratedConstexpr>::read(rZero, bad, 0u));
        }
        {
            Reader rHigh(w3.view());
            CHECK(!Codec<MigratedConstexpr>::read(rHigh, bad, 4u));
        }
        {
            Writer wg;
            wg.u32(10u);
            MinVersionGuarded gOut{};
            Reader rg1(wg.view());
            CHECK(!Codec<MinVersionGuarded>::read(rg1, gOut, 1u));
            Reader rg2(wg.view());
            CHECK(Codec<MinVersionGuarded>::read(rg2, gOut, 2u));
            CHECK(gOut.a == 10u && gOut.b == 99u);
            Reader rg4(wg.view());
            CHECK(!Codec<MinVersionGuarded>::read(rg4, gOut, 4u));
        }
    }

    // 4. Schema<T> function form (static auto fields()).
    {
        Writer w1;
        w1.varuint(512u);
        MigratedFnForm fromV1{};
        Reader r1(w1.view());
        CHECK(Codec<MigratedFnForm>::read(r1, fromV1, 1u));
        CHECK(r1.done());
        CHECK(fromV1.id == 512u && fromV1.name == "fn-default" && nearF(fromV1.ratio, 0.75f));

        MigratedFnForm fullIn{77u, "custom", 0.25f};
        Writer w2;
        Codec<MigratedFnForm>::write(w2, fullIn);
        MigratedFnForm fromV2{};
        Reader r2(w2.view());
        CHECK(Codec<MigratedFnForm>::read(r2, fromV2, 2u));
        CHECK(r2.done() && fromV2 == fullIn);
    }

    // 5. .varint() signed & unsigned round-trip + overflow rejection.
    {
        VarintPacket pktIn{
            (std::numeric_limits<int16_t>::min)(),
            -987654321,
            (std::numeric_limits<int64_t>::max)(),
            uint8_t{255},
            uint16_t{65535},
            (std::numeric_limits<uint64_t>::max)(),
        };
        Writer w;
        Codec<VarintPacket>::write(w, pktIn);
        CHECK(w.ok());
        VarintPacket pktOut{};
        Reader r(w.view());
        CHECK(Codec<VarintPacket>::read(r, pktOut, 1u));
        CHECK(r.done() && pktOut == pktIn);

        // Overflow int16_t (above max and below min).
        {
            Writer wOver;
            wOver.varint(40000);
            wOver.varint(0);
            wOver.varint(0);
            wOver.varuint(0);
            wOver.varuint(0);
            wOver.varuint(0);
            Reader rOver(wOver.view());
            VarintPacket out{};
            CHECK(!Codec<VarintPacket>::read(rOver, out, 1u));
            CHECK(!rOver.ok());
        }
        {
            Writer wUnder;
            wUnder.varint(-40000);
            wUnder.varint(0);
            wUnder.varint(0);
            wUnder.varuint(0);
            wUnder.varuint(0);
            wUnder.varuint(0);
            Reader rUnder(wUnder.view());
            VarintPacket out{};
            CHECK(!Codec<VarintPacket>::read(rUnder, out, 1u));
            CHECK(!rUnder.ok());
        }
        // Overflow uint8_t (> 255).
        {
            Writer wU8Over;
            wU8Over.varint(1);
            wU8Over.varint(2);
            wU8Over.varint(3);
            wU8Over.varuint(300u);
            wU8Over.varuint(4);
            wU8Over.varuint(5);
            Reader rU8Over(wU8Over.view());
            VarintPacket out{};
            CHECK(!Codec<VarintPacket>::read(rU8Over, out, 1u));
            CHECK(!rU8Over.ok());
        }
    }

    // 6. Nested Schema<Vec3> (v1) inside Schema<PoseV2> (v2).
    {
        PoseV1 p1{Vec3{1.0f, 2.0f, 3.0f}, 90.0f};
        Writer w1;
        Codec<PoseV1>::write(w1, p1);
        CHECK(w1.ok());

        PoseV2 decodedFromV1{};
        Reader r1(w1.view());
        CHECK(Codec<PoseV2>::read(r1, decodedFromV1, 1u));
        CHECK(r1.done());
        CHECK(decodedFromV1.pos == p1.pos);
        CHECK(nearF(decodedFromV1.yaw, 90.0f));
        CHECK(decodedFromV1.velocity == Vec3{0.0f, 0.0f, 0.0f});
        CHECK(decodedFromV1.tag == "idle");

        PoseV2 p2{Vec3{4.0f, 5.0f, 6.0f}, 180.0f, Vec3{-1.0f, 0.5f, 2.0f}, "sprint"};
        Writer w2;
        Codec<PoseV2>::write(w2, p2);
        CHECK(w2.ok());

        PoseV2 decodedFromV2{};
        Reader r2(w2.view());
        CHECK(Codec<PoseV2>::read(r2, decodedFromV2, 2u));
        CHECK(r2.done() && decodedFromV2 == p2);
    }

    // 7. Corrupt / huge std::vector length prefix rejected safely without OOM.
    {
        {
            Writer w;
            w.varuint(static_cast<uint64_t>(Writer::kMaxSize) + 1u);
            Reader r(w.view());
            std::vector<int32_t> out;
            CHECK(!Codec<std::vector<int32_t>>::read(r, out));
            CHECK(!r.ok());
            CHECK(out.empty());
        }
        {
            Writer w;
            w.varuint(0xFFFFFFFFULL);
            Reader r(w.view());
            std::vector<int32_t> out;
            CHECK(!Codec<std::vector<int32_t>>::read(r, out));
            CHECK(!r.ok());
            CHECK(out.empty());
        }
        {
            // Length within kMaxSize but payload truncated: reserve capped by r.remaining().
            Writer w;
            w.varuint(1000u);
            w.i32(7);
            Reader r(w.view());
            std::vector<int32_t> out;
            CHECK(!Codec<std::vector<int32_t>>::read(r, out));
            CHECK(!r.ok());
        }
    }
}

void testLerpAndBlend() {
    float const fNan = std::numeric_limits<float>::quiet_NaN();
    float const fInf = std::numeric_limits<float>::infinity();
    double const dNan = std::numeric_limits<double>::quiet_NaN();
    double const dInf = std::numeric_limits<double>::infinity();

    // Lerp<float> & Lerp<double> + alpha clamping + NaN/Inf safety.
    CHECK(nearF(Lerp<float>::blend(10.0f, 20.0f, 0.25f), 12.5f));
    CHECK(nearF(Lerp<float>::blend(10.0f, 20.0f, -5.0f), 10.0f));
    CHECK(nearF(Lerp<float>::blend(10.0f, 20.0f, 5.0f), 20.0f));
    CHECK(nearF(Lerp<float>::blend(10.0f, 20.0f, fNan), 10.0f));
    CHECK(nearF(Lerp<float>::blend(fNan, 20.0f, 0.5f), 20.0f));
    CHECK(nearF(Lerp<float>::blend(fInf, 20.0f, 0.5f), 20.0f));
    CHECK(std::isnan(Lerp<float>::blend(10.0f, fNan, 0.5f)));

    CHECK(nearD(Lerp<double>::blend(100.0, 200.0, 0.5f), 150.0));
    CHECK(nearD(Lerp<double>::blend(100.0, 200.0, -1.0f), 100.0));
    CHECK(nearD(Lerp<double>::blend(100.0, 200.0, 2.0f), 200.0));
    CHECK(nearD(Lerp<double>::blend(100.0, 200.0, fNan), 100.0));
    CHECK(nearD(Lerp<double>::blend(dNan, 200.0, 0.5f), 200.0));
    CHECK(nearD(Lerp<double>::blend(dInf, 200.0, 0.5f), 200.0));

    // lerpAngleDeg shortest arc.
    {
        float const a = lerpAngleDeg(350.0f, 10.0f, 0.5f);
        CHECK(nearF(a, 360.0f) || nearF(a, 0.0f));

        float const b = lerpAngleDeg(10.0f, 350.0f, 0.5f);
        CHECK(nearF(b, 0.0f));

        float const c = lerpAngleDeg(-170.0f, 170.0f, 0.5f);
        CHECK(nearF(c, -180.0f) || nearF(c, 180.0f));

        float const d = lerpAngleDeg(170.0f, -170.0f, 0.5f);
        CHECK(nearF(d, 180.0f) || nearF(d, -180.0f));

        CHECK(nearF(lerpAngleDeg(350.0f, 10.0f, -2.0f), 350.0f));
        CHECK(nearF(lerpAngleDeg(350.0f, 10.0f, 2.0f), 370.0f));
        CHECK(nearF(lerpAngleDeg(fNan, 45.0f, 0.5f), 45.0f));
        CHECK(nearF(lerpAngleDeg(fInf, 45.0f, 0.5f), 45.0f));
    }

    // lerpAngleRad shortest arc.
    {
        constexpr double kPi = 3.14159265358979323846;
        double const a = lerpAngleRad(kPi - 0.2, -kPi + 0.2, 0.5f);
        CHECK(nearD(std::fabs(a), kPi, 1e-5));

        double const b = lerpAngleRad(-kPi + 0.2, kPi - 0.2, 0.5f);
        CHECK(nearD(std::fabs(b), kPi, 1e-5));

        double const c = lerpAngleRad(0.1, 2.0 * kPi - 0.1, 0.5f);
        CHECK(nearD(c, 0.0, 1e-5));

        CHECK(nearD(lerpAngleRad(dNan, 1.25, 0.5f), 1.25));
    }

    // Schema<T> per-field blend (Step vs Linear vs AngleDeg vs AngleRad + nested .lerp() struct).
    {
        constexpr double kPi = 3.14159265358979323846;
        BlendSample prev{false, 1, 0.0f, 10.0, 350.0f, kPi - 0.2, Vec3{0.0f, 10.0f, -4.0f}};
        BlendSample curr{true, 9, 10.0f, 20.0, 10.0f, -kPi + 0.2, Vec3{4.0f, 20.0f, 4.0f}};

        BlendSample mid = blend(prev, curr, 0.5f);
        CHECK(mid.active == true);
        CHECK(mid.mode == 9);
        CHECK(nearF(mid.linearF, 5.0f));
        CHECK(nearD(mid.linearD, 15.0));
        CHECK(nearF(mid.yawDeg, 360.0f) || nearF(mid.yawDeg, 0.0f));
        CHECK(nearD(std::fabs(mid.rollRad), kPi, 1e-5));
        CHECK(nearF(mid.position.x, 2.0f));
        CHECK(nearF(mid.position.y, 15.0f));
        CHECK(nearF(mid.position.z, 0.0f));
    }

    // Explicit Lerp<T> specialization overrides Schema<T> auto-blend.
    {
        // Same `on` -> blends brightness.
        ConditionalLight sameA{true, 0.2f};
        ConditionalLight sameB{true, 0.8f};
        ConditionalLight sameMid = blend(sameA, sameB, 0.5f);
        CHECK(sameMid.on == true && nearF(sameMid.brightness, 0.5f));

        // Different `on` -> snaps to `curr` (does not blend brightness to 0.5).
        ConditionalLight diffA{false, 0.0f};
        ConditionalLight diffB{true, 1.0f};
        ConditionalLight diffMid = blend(diffA, diffB, 0.5f);
        CHECK(diffMid.on == true && nearF(diffMid.brightness, 1.0f));

        // Schema<ConditionalLight> codec still works alongside custom Lerp<ConditionalLight>.
        Writer w;
        Codec<ConditionalLight>::write(w, sameMid);
        Reader r(w.data(), w.size());
        ConditionalLight decoded{};
        CHECK(Codec<ConditionalLight>::read(r, decoded, Schema<ConditionalLight>::version) && r.eof());
        CHECK(decoded.on == sameMid.on && nearF(decoded.brightness, sameMid.brightness));
    }
}

void testPolicyAndRunMode() {
    // Without Playback loaded.
    CHECK(!available());
    CHECK(runMode() == RunMode::Live);
    CHECK(shouldRenderModHud());
    CHECK(shouldPlayEffects());
    CHECK(allowsPlayerInput());
    CHECK(allowsCameraControl());
    CHECK(viewActorId(42) == 42);

    FakePlayback fb;

    // 1. Live
    CHECK(runMode() == RunMode::Live);
    CHECK(allowsPlayerInput());
    CHECK(allowsCameraControl());
    CHECK(shouldPlayEffects());
    CHECK(viewActorId(42) == 42);

    // 2. Recording
    fb.setRecording(true, false);
    CHECK(runMode() == RunMode::Recording);
    CHECK(allowsPlayerInput());
    CHECK(allowsCameraControl());
    CHECK(viewActorId(42) == 42);

    // 3. RecordingPaused
    fb.setRecording(true, true);
    CHECK(runMode() == RunMode::RecordingPaused);
    CHECK(allowsPlayerInput());
    CHECK(allowsCameraControl());

    // 4. Replay (overrides RecordingPaused)
    fb.setReplay(true, false);
    CHECK(runMode() == RunMode::Replay);
    CHECK(!allowsPlayerInput());
    CHECK(!allowsCameraControl());

    // 5. ReplayPaused (overrides Replay)
    fb.setReplay(true, true);
    CHECK(runMode() == RunMode::ReplayPaused);
    CHECK(!allowsPlayerInput());
    CHECK(!allowsCameraControl());

    // 6. Preview (overrides ReplayPaused)
    fb.setPreviewing(true);
    CHECK(runMode() == RunMode::Preview);
    CHECK(!allowsPlayerInput());
    CHECK(!allowsCameraControl());

    // 7. Exporting (highest precedence: overrides Preview, ReplayPaused, RecordingPaused)
    fb.setExporting(true);
    CHECK(runMode() == RunMode::Exporting);
    CHECK(!allowsPlayerInput());
    CHECK(!allowsCameraControl());

    // Verify exporting alone (without replay) still returns Exporting and blocks input/camera.
    fb.setReplay(false, false);
    fb.setPreviewing(false);
    fb.setRecording(false, false);
    CHECK(runMode() == RunMode::Exporting);
    CHECK(!allowsPlayerInput());
    CHECK(!allowsCameraControl());
    fb.setExporting(false);

    // Preview flag outside replay still blocks camera control.
    fb.setPreviewing(true);
    CHECK(runMode() == RunMode::Live);
    CHECK(allowsPlayerInput());
    CHECK(!allowsCameraControl());
    fb.setPreviewing(false);

    // shouldRenderModHud
    fb.setShowModHud(true);
    CHECK(shouldRenderModHud());
    fb.setReplay(true, false);
    fb.setShowModHud(false);
    CHECK(!shouldRenderModHud());
    fb.setCameraMode(CameraMode::FirstPerson);
    fb.setShowModHud(true);
    CHECK(shouldRenderModHud());

    // shouldPlayEffects
    fb.setCatchingUp(false);
    CHECK(shouldPlayEffects());
    fb.setCatchingUp(true);
    CHECK(!shouldPlayEffects());
    fb.setCatchingUp(false);

    // viewActorId across all CameraMode values during replay.
    fb.setFollowedActor(777);
    fb.setCameraMode(CameraMode::None);
    CHECK(viewActorId(42) == 0);
    fb.setCameraMode(CameraMode::Freecam);
    CHECK(viewActorId(42) == 0);
    fb.setCameraMode(CameraMode::FirstPerson);
    CHECK(viewActorId(42) == 777);
    fb.setCameraMode(CameraMode::ThirdPerson);
    CHECK(viewActorId(42) == 777);

    // Outside replay, viewActorId always returns liveLocalActorId.
    fb.setReplay(false, false);
    CHECK(viewActorId(42) == 42);
}

void testTimelineClock() {
    TimelineClock clock;
    float const fNan = std::numeric_limits<float>::quiet_NaN();
    float const fInf = std::numeric_limits<float>::infinity();

    // Live progression without Playback.
    ClockStep s1 = clock.advance(0.0f, 0.016f);
    CHECK(!s1.inReplay && !s1.paused && !s1.jumped);
    CHECK(nearF(s1.dtSeconds, 0.016f));
    CHECK(nearD(s1.timeSeconds, 0.016));
    CHECK(nearD(s1.tick, 0.0));
    CHECK(nearF(s1.speed, 1.0f));

    // Negative, NaN, and Inf dt clamped to 0.
    ClockStep sNeg = clock.advance(0.0f, -0.5f);
    CHECK(!sNeg.jumped && nearF(sNeg.dtSeconds, 0.0f) && nearD(sNeg.timeSeconds, 0.016));
    ClockStep sNan = clock.advance(0.0f, fNan);
    CHECK(!sNan.jumped && nearF(sNan.dtSeconds, 0.0f) && nearD(sNan.timeSeconds, 0.016));
    ClockStep sInf = clock.advance(0.0f, fInf);
    CHECK(!sInf.jumped && nearF(sInf.dtSeconds, 0.0f) && nearD(sInf.timeSeconds, 0.016));

    FakePlayback fb;
    fb.setReplay(true, false);
    fb.setCurrentTick(20);
    fb.setReplaySpeed(2.0f);

    // Entering replay -> jumped = true, dtSeconds = 0.0f.
    ClockStep rEnter = clock.advance(0.0f, 0.016f);
    CHECK(rEnter.inReplay && !rEnter.paused && rEnter.jumped);
    CHECK(nearF(rEnter.dtSeconds, 0.0f));
    CHECK(nearD(rEnter.tick, 20.0));
    CHECK(nearD(rEnter.timeSeconds, 1.0));
    CHECK(nearF(rEnter.speed, 2.0f));

    // Forward sub-tick progression: tick 20.5 -> dt = 0.5 * 0.05 = 0.025s.
    ClockStep rSub1 = clock.advance(0.5f, 0.016f);
    CHECK(rSub1.inReplay && !rSub1.paused && !rSub1.jumped);
    CHECK(nearD(rSub1.tick, 20.5));
    CHECK(nearD(rSub1.timeSeconds, 1.025));
    CHECK(nearF(rSub1.dtSeconds, 0.025f));
    CHECK(nearF(rSub1.speed, 2.0f));

    // Next tick 21.0 -> dt = 0.025s.
    fb.setCurrentTick(21);
    ClockStep rSub2 = clock.advance(0.0f, 0.016f);
    CHECK(rSub2.inReplay && !rSub2.paused && !rSub2.jumped);
    CHECK(nearD(rSub2.tick, 21.0));
    CHECK(nearD(rSub2.timeSeconds, 1.05));
    CHECK(nearF(rSub2.dtSeconds, 0.025f));

    // Pause freezes dtSeconds = 0, paused = true, speed = 0.
    fb.setReplay(true, true);
    ClockStep rPaused = clock.advance(0.5f, 0.016f);
    CHECK(rPaused.inReplay && rPaused.paused && !rPaused.jumped);
    CHECK(nearF(rPaused.dtSeconds, 0.0f));
    CHECK(nearF(rPaused.speed, 0.0f));
    fb.setReplay(true, false);

    // bumpSeekGeneration() -> jumped = true, dtSeconds = 0.
    fb.bumpSeekGeneration();
    fb.setCurrentTick(30);
    ClockStep rSeek = clock.advance(0.0f, 0.016f);
    CHECK(rSeek.inReplay && rSeek.jumped && nearF(rSeek.dtSeconds, 0.0f));
    CHECK(nearD(rSeek.tick, 30.0) && nearD(rSeek.timeSeconds, 1.5));

    // Backward time jump without seek generation change -> jumped = true, dtSeconds = 0.
    fb.setCurrentTick(25);
    ClockStep rBack = clock.advance(0.0f, 0.016f);
    CHECK(rBack.inReplay && rBack.jumped && nearF(rBack.dtSeconds, 0.0f));
    CHECK(nearD(rBack.tick, 25.0));

    // Catching up -> jumped = true, dtSeconds = 0.
    fb.setCatchingUp(true);
    fb.setCurrentTick(28);
    ClockStep rCatch = clock.advance(0.0f, 0.016f);
    CHECK(rCatch.inReplay && rCatch.jumped && nearF(rCatch.dtSeconds, 0.0f));
    fb.setCatchingUp(false);

    // Exiting replay back to live -> jumped = true, dtSeconds = 0.
    fb.setReplay(false, false);
    ClockStep lExit = clock.advance(0.0f, 0.033f);
    CHECK(!lExit.inReplay && !lExit.paused && lExit.jumped);
    CHECK(nearF(lExit.dtSeconds, 0.0f));
    CHECK(nearD(lExit.timeSeconds, 0.016));

    // Subsequent live frame advances normally.
    ClockStep lNext = clock.advance(0.0f, 0.033f);
    CHECK(!lNext.inReplay && !lNext.jumped);
    CHECK(nearF(lNext.dtSeconds, 0.033f));
    CHECK(nearD(lNext.timeSeconds, 0.049));

    // reset() clears internal state.
    clock.reset();
    ClockStep lFresh = clock.advance(0.0f, 0.010f);
    CHECK(!lFresh.inReplay && !lFresh.jumped);
    CHECK(nearF(lFresh.dtSeconds, 0.010f));
    CHECK(nearD(lFresh.timeSeconds, 0.010));
}

void testSessionTrackerObserveAndTick() {
    // 1. Verify tick() triggers registerPendingChannels() for callback-only vars/effects.
    LocalVar<LightV1> pendingVar("l2test:pending_var");
    Effect<void> pendingEffect("l2test:pending_fx", [](int64_t) {});
    CHECK(!pendingVar.isRegistered() && !pendingEffect.isRegistered());

    FakePlayback fb;
    fb.setShowModHud(true);

    std::vector<std::string> log;
    SessionCallbacks cbs{};
    cbs.onRecordingStart = [&] { log.push_back("rec_start"); };
    cbs.onRecordingStop = [&] { log.push_back("rec_stop"); };
    cbs.onReplayEnter = [&] { log.push_back("rep_enter"); };
    cbs.onReplayExit = [&] { log.push_back("rep_exit"); };
    cbs.onSeek = [&](int64_t t, uint64_t gen) {
        log.push_back("seek:" + std::to_string(t) + ":" + std::to_string(gen));
    };
    cbs.onExportStart = [&] { log.push_back("exp_start"); };
    cbs.onExportEnd = [&] { log.push_back("exp_end"); };
    cbs.onCameraModeChange = [&](CameraMode prev, CameraMode curr) {
        auto camName = [](CameraMode m) -> std::string {
            switch (m) {
                case CameraMode::None: return "none";
                case CameraMode::Freecam: return "freecam";
                case CameraMode::FirstPerson: return "fp";
                case CameraMode::ThirdPerson: return "tp";
            }
            return "?";
        };
        log.push_back("cam:" + camName(prev) + "->" + camName(curr));
    };
    cbs.onModHudVisibilityChange = [&](bool vis) { log.push_back(vis ? "hud:1" : "hud:0"); };
    cbs.onRunModeChange = [&](RunMode prev, RunMode curr) {
        log.push_back(
            "mode:" + std::to_string(static_cast<int>(prev)) + "->" + std::to_string(static_cast<int>(curr))
        );
    };

    auto sub = observeSession(cbs);
    CHECK(sub.active());

    // Initial tick: Live, registers pending channels, fires no transitions.
    tick();
    CHECK(pendingVar.isRegistered());
    CHECK(pendingEffect.isRegistered());
    CHECK(log.empty());

    // Live -> Recording.
    fb.setRecording(true, false);
    tick();
    CHECK(log.size() == 2 && log[0] == "rec_start" && log[1] == "mode:0->1");
    log.clear();

    // Recording -> Live.
    fb.setRecording(false, false);
    tick();
    CHECK(log.size() == 2 && log[0] == "rec_stop" && log[1] == "mode:1->0");
    log.clear();

    // Live -> Replay (FirstPerson, mod HUD false, seekGeneration = 5). onSeek must NOT fire on initial enter.
    fb.setReplay(true, false);
    fb.setCameraMode(CameraMode::FirstPerson);
    fb.setShowModHud(false);
    fb.state().seekGeneration = 5;
    fb.setCurrentTick(100);
    tick();
    CHECK(log.size() == 4);
    CHECK(log[0] == "rep_enter");
    CHECK(log[1] == "cam:none->fp");
    CHECK(log[2] == "hud:0");
    CHECK(log[3] == "mode:0->3");
    log.clear();

    // Seek inside replay.
    fb.bumpSeekGeneration();
    fb.setCurrentTick(250);
    tick();
    CHECK(log.size() == 1 && log[0] == "seek:250:6");
    log.clear();

    // Export start & end.
    fb.setExporting(true);
    tick();
    CHECK(log.size() == 2 && log[0] == "exp_start" && log[1] == "mode:3->6");
    log.clear();

    fb.setExporting(false);
    tick();
    CHECK(log.size() == 2 && log[0] == "exp_end" && log[1] == "mode:6->3");
    log.clear();

    // CameraMode FirstPerson -> Freecam.
    fb.setCameraMode(CameraMode::Freecam);
    tick();
    CHECK(log.size() == 1 && log[0] == "cam:fp->freecam");
    log.clear();

    // Replay exit.
    fb.setReplay(false, false);
    fb.setCameraMode(CameraMode::None);
    fb.setShowModHud(true);
    tick();
    CHECK(log.size() == 4);
    CHECK(log[0] == "rep_exit");
    CHECK(log[1] == "cam:freecam->none");
    CHECK(log[2] == "hud:1");
    CHECK(log[3] == "mode:3->0");
    log.clear();

    // Unload Playback while replaying + exporting -> all exit callbacks fire.
    fb.setReplay(true, false);
    fb.setExporting(true);
    fb.setCameraMode(CameraMode::ThirdPerson);
    fb.setShowModHud(false);
    tick();
    log.clear();

    fb.setLoaded(false);
    tick();
    CHECK(log.size() == 5);
    CHECK(log[0] == "exp_end");
    CHECK(log[1] == "rep_exit");
    CHECK(log[2] == "cam:tp->none");
    CHECK(log[3] == "hud:1");
    CHECK(log[4] == "mode:6->0");
    log.clear();

    // Restore FakePlayback to Live for re-entrancy & move tests.
    fb.setReplay(false, false);
    fb.setExporting(false);
    fb.setCameraMode(CameraMode::None);
    fb.setShowModHud(true);
    fb.setLoaded(true);
    sub.unsubscribe();
    CHECK(!sub.active());

    // 2. Re-entrancy: unsubscribe self AND create new observeSession() inside a callback.
    int selfCalls = 0;
    int spawnedCalls = 0;
    SessionSubscription selfSub;
    SessionSubscription spawnedSub;

    SessionCallbacks reentrantCbs{};
    reentrantCbs.onRecordingStart = [&] {
        ++selfCalls;
        selfSub.unsubscribe();
        SessionCallbacks childCbs{};
        childCbs.onRecordingStop = [&] { ++spawnedCalls; };
        childCbs.onRecordingStart = [&] { ++spawnedCalls; };
        spawnedSub = observeSession(childCbs);
    };
    reentrantCbs.onRecordingStop = [&] { ++selfCalls; };
    selfSub = observeSession(reentrantCbs);

    fb.setRecording(true, false);
    tick();
    CHECK(selfCalls == 1);
    CHECK(!selfSub.active());
    CHECK(spawnedSub.active());
    CHECK(spawnedCalls == 0);

    // Next tick: spawnedSub observes Recording (its initial baseline was Live, so onRecordingStart fires!).
    tick();
    CHECK(selfCalls == 1);
    CHECK(spawnedCalls == 1);

    fb.setRecording(false, false);
    tick();
    CHECK(selfCalls == 1);
    CHECK(spawnedCalls == 2);
    spawnedSub.unsubscribe();

    // 3. Move constructor & move assignment of SessionSubscription.
    int aCount = 0;
    int bCount = 0;
    SessionCallbacks aCbs{};
    aCbs.onRecordingStart = [&] { ++aCount; };
    SessionCallbacks bCbs{};
    bCbs.onRecordingStart = [&] { ++bCount; };

    auto subA = observeSession(aCbs);
    SessionSubscription subAMoved(std::move(subA));
    CHECK(!subA.active());
    CHECK(subAMoved.active());

    auto subB = observeSession(bCbs);
    // Move-assigning subAMoved into subB unsubscribes subB's original callback and transfers subAMoved.
    subB = std::move(subAMoved);
    CHECK(!subAMoved.active());
    CHECK(subB.active());

    fb.setRecording(true, false);
    tick();
    CHECK(aCount == 1);
    CHECK(bCount == 0);

    subB.unsubscribe();
    fb.setRecording(false, false);
    tick();

    // 4. Direct SessionTracker::reset() sanity check.
    SessionTracker tracker;
    int enterCount = 0;
    SessionCallbacks tCbs{};
    tCbs.onReplayEnter = [&] { ++enterCount; };
    State st{};
    st.flags = PLAYBACK_STATE_REPLAY_ACTIVE;
    tracker.update(st, tCbs);
    CHECK(tracker.lastRunMode() == RunMode::Replay && enterCount == 1);
    tracker.reset();
    CHECK(tracker.lastRunMode() == RunMode::Live);
    tracker.update(st, tCbs);
    CHECK(enterCount == 2);
}

void testLocalActorAndGlobalVars() {
    // 1. LocalVar<LightV2> without Playback.
    {
        LocalVar<LightV2> var("l2test:light_absent");
        LightV2 live{true, 0.9f, 15.0f, "cool"};
        CHECK(!var.sync(10, live));
        CHECK(!var.sample(10).has_value());
        CHECK(!var.sampleLocal().has_value());
        CHECK(var.resolve(10, live) == live);
        CHECK(var.resolveLocal(live) == live);
    }

    // 2. LocalVar<LightV2> recording, deduplication, replay interpolation, remote actor fallback,
    //    onReplayChange, onReset, interpolate=false, and v1->v2 migration.
    {
        FakePlayback fb;
        fb.setLocalPlayer(100, 900);

        struct ChangeRecord {
            int64_t actor = 0;
            LightV2 prev{};
            LightV2 curr{};
        };
        std::vector<ChangeRecord> changes;
        int resetCount = 0;

        VarOptions<LightV2> opts{};
        opts.onReplayChange = [&](int64_t actor, LightV2 const& prev, LightV2 const& curr) {
            changes.push_back(ChangeRecord{actor, prev, curr});
        };
        opts.onReset = [&] { ++resetCount; };

        LocalVar<LightV2> light("l2test:light", opts);
        LocalVar<LightV2> stepLight("l2test:light_step", VarOptions<LightV2>{nullptr, nullptr, false});

        // Recording phase.
        fb.setRecording(true, false);
        fb.setCurrentTick(10);
        LightV2 t10{true, 0.0f, 10.0f, "warm"};
        CHECK(light.sync(100, t10));
        CHECK(!light.sync(100, t10)); // deduplicated
        CHECK(stepLight.sync(100, t10));

        fb.setCurrentTick(20);
        LightV2 t20{true, 1.0f, 20.0f, "bright"};
        CHECK(light.sync(100, t20));
        CHECK(stepLight.sync(100, t20));

        CHECK(fb.writes().size() == 4);
        CHECK(fb.writes()[0].actor == 900);
        CHECK(fb.writes()[0].channelVersion == 2u);

        // Replay phase.
        fb.setRecording(false, false);
        fb.setReplay(true, false);

        // Baseline / catch-up delivery at tick 10: must NOT fire onReplayChange.
        fb.deliver("l2test:light", 10, 900, 2u, fb.writes()[0].bytes, PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP);
        fb.deliver("l2test:light_step", 10, 900, 2u, fb.writes()[1].bytes, PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP);
        CHECK(changes.empty());

        // Normal delivery at tick 20: MUST fire onReplayChange with exact (actor, prev, curr).
        fb.deliver("l2test:light", 20, 900, 2u, fb.writes()[2].bytes, PLAYBACK_RECORD_NONE);
        fb.deliver("l2test:light_step", 20, 900, 2u, fb.writes()[3].bytes, PLAYBACK_RECORD_NONE);
        CHECK(changes.size() == 1);
        CHECK(changes[0].actor == 900 && changes[0].prev == t10 && changes[0].curr == t20);

        // Duplicate normal delivery at tick 25: must NOT fire onReplayChange.
        fb.deliver("l2test:light", 25, 900, 2u, fb.writes()[2].bytes, PLAYBACK_RECORD_NONE);
        CHECK(changes.size() == 1);

        // Sub-tick interpolation on transition tick 20 with frameAlpha = 0.5:
        // blends t10 (brightness 0, range 10) -> t20 (brightness 1, range 20) to 0.5 and 15.0; step field takes curr.
        fb.setCurrentTick(20);
        auto sampled = light.sample(900, 0.5f);
        CHECK(sampled.has_value());
        CHECK(sampled->on == true);
        CHECK(nearF(sampled->brightness, 0.5f));
        CHECK(nearF(sampled->range, 15.0f));
        CHECK(sampled->color == "bright");

        auto sampledLocal = light.sampleLocal(0.5f);
        CHECK(sampledLocal.has_value() && nearF(sampledLocal->brightness, 0.5f));

        // Remote actor falls back to live value.
        LightV2 remoteLive{false, 0.25f, 5.0f, "remote"};
        CHECK(!light.sample(555, 0.5f).has_value());
        CHECK(light.resolve(555, remoteLive, 0.5f) == remoteLive);
        CHECK(nearF(light.resolveLocal(remoteLive, 0.5f).brightness, 0.5f));

        // interpolate = false forces step (returns current t20 without blending even at frameAlpha = 0.5).
        auto stepped = stepLight.sampleLocal(0.5f);
        CHECK(stepped.has_value());
        CHECK(nearF(stepped->brightness, 1.0f));
        CHECK(nearF(stepped->range, 20.0f));

        // Between transition ticks (tick 15): holds t10 without interpolating ahead.
        fb.setCurrentTick(15);
        auto held = light.sampleLocal(0.5f);
        CHECK(held.has_value() && *held == t10);

        // Reset clears edge tracker and invokes onReset.
        fb.reset();
        CHECK(resetCount == 1);
        // First normal record after reset has no prev -> silent.
        fb.deliver("l2test:light", 10, 900, 2u, fb.writes()[0].bytes, PLAYBACK_RECORD_NONE);
        CHECK(changes.size() == 1);

        // v1 record decoded by v2 LocalVar<LightV2> fills defaults (range = 12.5f, color = "warm").
        fb.reset();
        Writer wV1;
        Codec<LightV1>::write(wV1, LightV1{true, 0.4f});
        fb.deliver("l2test:light", 30, 900, 1u, wV1.view(), PLAYBACK_RECORD_NONE);
        fb.setCurrentTick(30);
        auto migrated = light.sampleLocal(0.0f);
        CHECK(migrated.has_value());
        CHECK(migrated->on == true);
        CHECK(nearF(migrated->brightness, 0.4f));
        CHECK(nearF(migrated->range, 12.5f));
        CHECK(migrated->color == "warm");
    }

    // 3. ActorVar<ActorAura>: multi-actor, chunk baseline seek, and late-join catch-up.
    {
        FakePlayback fb;
        std::vector<int64_t> changedActors;
        VarOptions<ActorAura> opts{};
        opts.onReplayChange = [&](int64_t actor, ActorAura const&, ActorAura const&) {
            changedActors.push_back(actor);
        };

        auto aura = std::make_unique<ActorVar<ActorAura>>("l2test:aura", opts);

        fb.setRecording(true, false);
        fb.setCurrentTick(0);
        CHECK(aura->sync(101, ActorAura{true, 0.0f, 350.0f}));
        CHECK(aura->sync(202, ActorAura{false, 2.0f, 90.0f}));
        CHECK(!aura->sync(101, ActorAura{true, 0.0f, 350.0f})); // deduplicated

        size_t const chunk0 = fb.captureChunkBaseline();
        CHECK(chunk0 == 0);

        fb.setCurrentTick(10);
        CHECK(aura->sync(101, ActorAura{true, 1.0f, 10.0f}));
        fb.setCurrentTick(20);
        CHECK(aura->sync(202, ActorAura{true, 6.0f, 180.0f}));

        // Replay via chunk seek to tick 10: chunk baseline at 0 (catch-up), delta at 10 (normal).
        fb.setRecording(false, false);
        fb.setReplay(true, false);
        CHECK(fb.seekToChunk(chunk0, 10));
        // Only actor 101 had a normal delta at tick 10.
        CHECK(changedActors.size() == 1 && changedActors[0] == 101);

        // Sub-tick interpolation on actor 101's transition tick 10 at frameAlpha = 0.5.
        fb.setCurrentTick(10);
        auto a101Mid = aura->sample(101, 0.5f);
        CHECK(a101Mid.has_value());
        CHECK(nearF(a101Mid->intensity, 0.5f));
        CHECK(nearF(a101Mid->yawDeg, 360.0f) || nearF(a101Mid->yawDeg, 0.0f));

        auto a202 = aura->sample(202, 0.5f);
        CHECK(a202.has_value() && !a202->glowing && nearF(a202->intensity, 2.0f));

        // Unrecorded actor falls back to live.
        ActorAura fallback{false, 9.0f, 45.0f};
        CHECK(aura->resolve(303, fallback, 0.0f) == fallback);

        // Late-join catch-up: destroy original ActorVar (unregisters) and register a new one during active replay.
        aura.reset();
        int lateJoinChanges = 0;
        VarOptions<ActorAura> lateOpts{};
        lateOpts.onReplayChange = [&](int64_t, ActorAura const&, ActorAura const&) { ++lateJoinChanges; };
        ActorVar<ActorAura> lateAura("l2test:aura", lateOpts);
        CHECK(lateAura.ensureRegistered());
        CHECK(lateJoinChanges == 0); // late-join delivery is baseline+catch-up, must be silent!

        fb.setCurrentTick(10);
        auto late101 = lateAura.sample(101, 0.0f);
        auto late202 = lateAura.sample(202, 0.0f);
        CHECK(late101.has_value() && nearF(late101->intensity, 1.0f));
        CHECK(late202.has_value() && nearF(late202->intensity, 2.0f));
    }

    // 4. GlobalVar<WorldWeather>.
    {
        FakePlayback fb;
        int globalChanges = 0;
        WorldWeather lastPrev{};
        WorldWeather lastCurr{};
        int globalResets = 0;

        GlobalVarOptions<WorldWeather> opts{};
        opts.onReplayChange = [&](WorldWeather const& prev, WorldWeather const& curr) {
            ++globalChanges;
            lastPrev = prev;
            lastCurr = curr;
        };
        opts.onReset = [&] { ++globalResets; };

        GlobalVar<WorldWeather> weather("l2test:weather", opts);

        fb.setRecording(true, false);
        fb.setCurrentTick(0);
        CHECK(weather.sync(WorldWeather{1, 0.0f}));
        CHECK(!weather.sync(WorldWeather{1, 0.0f}));
        fb.setCurrentTick(10);
        CHECK(weather.sync(WorldWeather{2, 1.0f}));

        fb.setRecording(false, false);
        fb.setReplay(true, false);
        fb.deliver("l2test:weather", 0, kGlobalActorId, 1u, fb.writes()[0].bytes, PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP);
        CHECK(globalChanges == 0);
        fb.deliver("l2test:weather", 10, kGlobalActorId, 1u, fb.writes()[1].bytes, PLAYBACK_RECORD_NONE);
        CHECK(globalChanges == 1);
        CHECK(lastPrev == WorldWeather{1, 0.0f});
        CHECK(lastCurr == WorldWeather{2, 1.0f});

        fb.setCurrentTick(10);
        auto mid = weather.sample(0.5f);
        CHECK(mid.has_value() && mid->kind == 2 && nearF(mid->rainStrength, 0.5f));
        CHECK(nearF(weather.resolve(WorldWeather{0, 0.0f}, 0.5f).rainStrength, 0.5f));

        fb.reset();
        CHECK(globalResets == 1);
    }
}

void testEffects() {
    FakePlayback fb;
    fb.setLocalPlayer(10, 90);

    // 1. Payloaded Effect<ClickEvent>.
    {
        std::vector<std::pair<int64_t, ClickEvent>> fired;
        int resets = 0;
        EffectOptions opts{};
        opts.onReset = [&] { ++resets; };

        Effect<ClickEvent> clickFx(
            "l2test:click",
            [&](int64_t actor, ClickEvent const& ev) { fired.emplace_back(actor, ev); },
            opts
        );

        // Live (not recording): trigger runs handler live, write returns false.
        CHECK(!clickFx.trigger(10, ClickEvent{1, 1.2f, "live"}));
        CHECK(fired.size() == 1 && fired[0].first == 10 && fired[0].second.tag == "live");

        // Recording: trigger runs handler AND writes to channel (remapped 10 -> 90).
        fb.setRecording(true, false);
        fb.setCurrentTick(5);
        CHECK(clickFx.trigger(10, ClickEvent{2, 0.8f, "rec"}));
        CHECK(fired.size() == 2);
        CHECK(fb.writes().size() == 1 && fb.writes()[0].actor == 90);

        // Catching up suppresses live handler on trigger(), still writes if recording.
        fb.setCatchingUp(true);
        fb.setCurrentTick(6);
        CHECK(clickFx.trigger(10, ClickEvent{3, 1.5f, "suppressed"}));
        CHECK(fired.size() == 2); // handler did NOT run!
        CHECK(fb.writes().size() == 2);
        fb.setCatchingUp(false);

        // recordOnly / recordOnlyGlobal writes without invoking live handler.
        fb.setCurrentTick(7);
        CHECK(clickFx.recordOnly(10, ClickEvent{4, 1.0f, "rec_only"}));
        CHECK(clickFx.recordOnlyGlobal(ClickEvent{5, 2.0f, "rec_global"}));
        CHECK(fired.size() == 2);
        CHECK(fb.writes().size() == 4);
        CHECK(fb.writes()[3].actor == kGlobalActorId);

        // Replay: catch-up delivery is silent, normal delivery invokes handler once.
        fb.setRecording(false, false);
        fb.setReplay(true, false);
        fired.clear();

        fb.deliverTick(5, true); // catch-up
        CHECK(fired.empty());

        fb.deliverTick(5, false); // normal
        CHECK(fired.size() == 1 && fired[0].first == 90 && fired[0].second == ClickEvent{2, 0.8f, "rec"});

        fb.deliverTick(7, false); // both actor 90 and global
        CHECK(fired.size() == 3);
        CHECK(fired[1].first == 90 && fired[1].second.tag == "rec_only");
        CHECK(fired[2].first == kGlobalActorId && fired[2].second.tag == "rec_global");

        fb.reset();
        CHECK(resets == 1);
    }

    // 2. Zero-payload Effect<void>.
    {
        fb.clearWrites();
        fb.setReplay(false, false);
        fb.setRecording(false, false);

        std::vector<int64_t> actors;
        int resets = 0;
        EffectOptions opts{};
        opts.onReset = [&] { ++resets; };

        Effect<void> pingFx("l2test:ping", [&](int64_t actor) { actors.push_back(actor); }, opts);

        // Live trigger & triggerGlobal.
        CHECK(!pingFx.trigger(10));
        CHECK(!pingFx.triggerGlobal());
        CHECK(actors.size() == 2 && actors[0] == 10 && actors[1] == kGlobalActorId);

        // Catch-up suppresses trigger.
        fb.setCatchingUp(true);
        CHECK(!pingFx.trigger(10));
        CHECK(actors.size() == 2);
        fb.setCatchingUp(false);

        // Recording: trigger, recordOnly, recordOnlyGlobal.
        fb.setRecording(true, false);
        fb.setCurrentTick(12);
        CHECK(pingFx.trigger(10));
        CHECK(actors.size() == 3);
        fb.setCurrentTick(13);
        CHECK(pingFx.recordOnly(10));
        CHECK(pingFx.recordOnlyGlobal());
        CHECK(actors.size() == 3);
        CHECK(fb.writes().size() == 3);

        // Replay: catch-up silent, normal invokes handler.
        fb.setRecording(false, false);
        fb.setReplay(true, false);
        actors.clear();

        fb.deliverTick(12, true);
        CHECK(actors.empty());

        fb.deliverTick(12, false);
        CHECK(actors.size() == 1 && actors[0] == 90);

        fb.deliverTick(13, false);
        CHECK(actors.size() == 3 && actors[1] == 90 && actors[2] == kGlobalActorId);

        fb.reset();
        CHECK(resets == 1);
    }
}

void testRenderMirror() {
    // 1. Single-threaded lifecycle for lock-free POD and mutex-backed non-POD.
    {
        RenderMirror<PodMirrorData> podMirror;
        CHECK(!podMirror.hasValue());
        CHECK(!podMirror.tryLoad().has_value());
        CHECK(podMirror.load() == PodMirrorData{});
        CHECK(podMirror.version() == 0u);

        podMirror.publish(PodMirrorData{1, 2, 3});
        CHECK(podMirror.hasValue());
        CHECK(podMirror.version() == 1u);
        auto loaded = podMirror.tryLoad();
        CHECK(loaded.has_value() && *loaded == PodMirrorData{1, 2, 3});
        CHECK(podMirror.load() == PodMirrorData{1, 2, 3});

        podMirror.clear();
        CHECK(!podMirror.hasValue());
        CHECK(!podMirror.tryLoad().has_value());
        CHECK(podMirror.load() == PodMirrorData{});
        CHECK(podMirror.version() == 2u);

        RenderMirror<PodMirrorData> initialized(PodMirrorData{7, 14, 21});
        CHECK(initialized.hasValue() && initialized.version() == 1u && initialized.load() == PodMirrorData{7, 14, 21});
    }

    {
        RenderMirror<NonPodMirrorData> nonPodMirror;
        CHECK(!nonPodMirror.hasValue());
        CHECK(!nonPodMirror.tryLoad().has_value());
        CHECK(nonPodMirror.load() == NonPodMirrorData{});
        CHECK(nonPodMirror.version() == 0u);

        nonPodMirror.publish(NonPodMirrorData{5, 10, 15, "five"});
        CHECK(nonPodMirror.hasValue());
        CHECK(nonPodMirror.version() == 1u);
        auto loaded = nonPodMirror.tryLoad();
        CHECK(loaded.has_value() && *loaded == NonPodMirrorData{5, 10, 15, "five"});

        nonPodMirror.clear();
        CHECK(!nonPodMirror.hasValue());
        CHECK(!nonPodMirror.tryLoad().has_value());
        CHECK(nonPodMirror.version() == 2u);
    }

    // 2. Multi-threaded stress test: lock-free POD (25,000 publications).
    {
        constexpr uint64_t kIterations = 25000;
        RenderMirror<PodMirrorData> mirror;
        std::atomic<bool> readerReady{false};
        std::atomic<bool> done{false};
        std::atomic<uint64_t> tearErrors{0};
        std::atomic<uint64_t> orderErrors{0};
        std::atomic<uint64_t> reads{0};

        std::thread reader([&] {
            readerReady.store(true, std::memory_order_release);
            uint64_t prevA = 0;
            uint64_t prevVer = 0;
            do {
                uint64_t const v = mirror.version();
                if (v < prevVer) {
                    orderErrors.fetch_add(1, std::memory_order_relaxed);
                }
                prevVer = v;
                if (auto snap = mirror.tryLoad()) {
                    reads.fetch_add(1, std::memory_order_relaxed);
                    if (snap->b != snap->a * 2u || snap->c != snap->a * 3u) {
                        tearErrors.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (snap->a < prevA) {
                        orderErrors.fetch_add(1, std::memory_order_relaxed);
                    }
                    prevA = snap->a;
                }
            } while (!done.load(std::memory_order_acquire) || reads.load(std::memory_order_relaxed) == 0u);
        });

        std::thread writer([&] {
            while (!readerReady.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (uint64_t i = 1; i <= kIterations; ++i) {
                mirror.publish(PodMirrorData{i, i * 2u, i * 3u});
            }
            done.store(true, std::memory_order_release);
        });

        writer.join();
        reader.join();

        CHECK(tearErrors.load() == 0u);
        CHECK(orderErrors.load() == 0u);
        CHECK(mirror.version() == kIterations);
        CHECK(mirror.load() == PodMirrorData{kIterations, kIterations * 2u, kIterations * 3u});
        CHECK(reads.load() > 0u);
    }

    // 3. Multi-threaded stress test: mutex-backed std::string struct (20,000 publications).
    {
        constexpr uint64_t kIterations = 20000;
        RenderMirror<NonPodMirrorData> mirror;
        std::atomic<bool> readerReady{false};
        std::atomic<bool> done{false};
        std::atomic<uint64_t> tearErrors{0};
        std::atomic<uint64_t> orderErrors{0};
        std::atomic<uint64_t> reads{0};

        std::thread reader([&] {
            readerReady.store(true, std::memory_order_release);
            uint64_t prevA = 0;
            uint64_t prevVer = 0;
            do {
                uint64_t const v = mirror.version();
                if (v < prevVer) {
                    orderErrors.fetch_add(1, std::memory_order_relaxed);
                }
                prevVer = v;
                if (auto snap = mirror.tryLoad()) {
                    reads.fetch_add(1, std::memory_order_relaxed);
                    if (snap->b != snap->a * 2u || snap->c != snap->a * 3u || snap->label != std::to_string(snap->a)) {
                        tearErrors.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (snap->a < prevA) {
                        orderErrors.fetch_add(1, std::memory_order_relaxed);
                    }
                    prevA = snap->a;
                }
            } while (!done.load(std::memory_order_acquire) || reads.load(std::memory_order_relaxed) == 0u);
        });

        std::thread writer([&] {
            while (!readerReady.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (uint64_t i = 1; i <= kIterations; ++i) {
                mirror.publish(NonPodMirrorData{i, i * 2u, i * 3u, std::to_string(i)});
            }
            done.store(true, std::memory_order_release);
        });

        writer.join();
        reader.join();

        CHECK(tearErrors.load() == 0u);
        CHECK(orderErrors.load() == 0u);
        CHECK(mirror.version() == kIterations);
        CHECK(mirror.load() == NonPodMirrorData{kIterations, kIterations * 2u, kIterations * 3u, std::to_string(kIterations)});
        CHECK(reads.load() > 0u);
    }
}

} // namespace

int main() {
    testSchemaAndBuiltinCodecs();
    testLerpAndBlend();
    testPolicyAndRunMode();
    testTimelineClock();
    testSessionTrackerObserveAndTick();
    testLocalActorAndGlobalVars();
    testEffects();
    testRenderMirror();

    std::printf("playback-sdk high-level tests: %d passed, %d failed\n", gPassed, gFailed);
    return gFailed == 0 ? 0 : 1;
}
