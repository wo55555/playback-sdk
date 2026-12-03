#pragma once
#ifndef PLAYBACK_SDK_SCHEMA_HPP
#define PLAYBACK_SDK_SCHEMA_HPP

#include "playback.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

// Playback SDK L2: declarative Schema<T> serialization, built-in Codec<T> specializations,
// and Lerp<T> / blend() sub-tick interpolation.
namespace playback::sdk {

/// Per-field interpolation strategy used by `playback::sdk::blend()`.
enum class BlendMode : uint8_t {
    /// Hold the current sample without interpolating (default for all fields).
    Step,
    /// Linearly interpolate using `Lerp<Member>` or nested `Schema<Member>`.
    Linear,
    /// Shortest-arc angular interpolation in degrees (`[-180, 180]`).
    AngleDeg,
    /// Shortest-arc angular interpolation in radians (`[-pi, pi]`).
    AngleRad,
};

/// Declarative schema customization point. Specialize `playback::sdk::Schema<T>` with:
/// - `static constexpr auto fields = std::tuple{ field(&T::a), ... };` OR
///   `static auto fields() { return std::tuple{ field(&T::a), ... }; }`
/// - Optional `static constexpr uint32_t version = N;` (defaults to `1`).
/// - Optional `static constexpr uint32_t minVersion = M;` (defaults to `1`).
template <class T>
struct Schema;

/// Interpolation customization point. Specialize `playback::sdk::Lerp<T>` with:
/// - `static T blend(T const& prev, T const& curr, float alpha);`
template <class T>
struct Lerp;

namespace detail {

/// Sentinel literal type indicating default-initialized (`Member{}`) fallback for absent fields.
struct DefaultFallback {};

} // namespace detail

template <class Struct, class Member, class FallbackT = detail::DefaultFallback>
struct FieldSpec;

namespace detail {

template <class T>
concept HasLerp = requires(T const& prev, T const& curr, float alpha) {
    { Lerp<T>::blend(prev, curr, alpha) } -> std::convertible_to<T>;
};

template <class Spec, class Struct>
struct IsFieldSpecFor : std::false_type {};

template <class FieldOwner, class Member, class FallbackT, class Struct>
    requires std::same_as<Struct, FieldOwner> || std::derived_from<Struct, FieldOwner>
struct IsFieldSpecFor<FieldSpec<FieldOwner, Member, FallbackT>, Struct> : std::true_type {};

template <class Tuple, class Struct>
struct IsFieldSpecTupleFor : std::false_type {};

template <class Struct, class... Specs>
struct IsFieldSpecTupleFor<std::tuple<Specs...>, Struct>
    : std::bool_constant<(IsFieldSpecFor<std::remove_cvref_t<Specs>, Struct>::value && ...)> {};

template <class Tuple, class Struct>
concept FieldSpecTupleFor = IsFieldSpecTupleFor<std::remove_cvref_t<Tuple>, Struct>::value;

template <class T>
concept HasSchemaFieldsFunction = requires {
    { Schema<T>::fields() } -> FieldSpecTupleFor<T>;
};

template <class T>
concept HasSchemaFieldsMember = (!HasSchemaFieldsFunction<T>) && requires {
    { Schema<T>::fields } -> FieldSpecTupleFor<T>;
};

template <class T>
concept HasSchema = HasSchemaFieldsFunction<T> || HasSchemaFieldsMember<T>;

template <HasSchema T>
constexpr decltype(auto) schemaFields() {
    if constexpr (HasSchemaFieldsFunction<T>) {
        return Schema<T>::fields();
    } else {
        return (Schema<T>::fields);
    }
}

template <class T>
constexpr uint32_t schemaVersion() noexcept {
    if constexpr (requires { Schema<T>::version; }) {
        return static_cast<uint32_t>(Schema<T>::version);
    } else {
        return 1u;
    }
}

template <class T>
constexpr uint32_t schemaMinVersion() noexcept {
    if constexpr (requires { Schema<T>::minVersion; }) {
        return static_cast<uint32_t>(Schema<T>::minVersion);
    } else {
        return 1u;
    }
}

} // namespace detail

/// Declarative descriptor for one member of a `Schema<Struct>` type.
template <class Struct, class Member, class FallbackT>
struct FieldSpec {
    using struct_type = Struct;
    using member_type = Member;
    using fallback_type = FallbackT;

    /// Pointer-to-member identifying the serialized field.
    Member Struct::* ptr = nullptr;
    /// First schema version in which this field is present on the wire.
    uint32_t minVersion = 1u;
    /// Fallback value used when decoding records older than `minVersion`.
    FallbackT fallback{};
    /// Sub-tick interpolation mode used by `blend()`.
    BlendMode blend = BlendMode::Step;
    /// When true on integral non-bool fields, encodes using LEB128/ZigZag varint instead of fixed width.
    bool useVarint = false;

    /// Marks this field as introduced in `version`, falling back to `Member{}` for older records.
    constexpr FieldSpec<Struct, Member, detail::DefaultFallback> since(uint32_t version) const noexcept {
        return FieldSpec<Struct, Member, detail::DefaultFallback>{
            ptr,
            version,
            detail::DefaultFallback{},
            blend,
            useVarint,
        };
    }

    /// Marks this field as introduced in `version`, falling back to `defaultValue` for older records.
    template <class NewFallbackT>
        requires std::constructible_from<Member, std::decay_t<NewFallbackT> const&>
    constexpr FieldSpec<Struct, Member, std::decay_t<NewFallbackT>>
    since(uint32_t version, NewFallbackT defaultValue) const {
        return FieldSpec<Struct, Member, std::decay_t<NewFallbackT>>{
            ptr,
            version,
            std::move(defaultValue),
            blend,
            useVarint,
        };
    }

    /// Sets this field's blend mode to `BlendMode::Step`.
    constexpr FieldSpec step() const {
        FieldSpec copy = *this;
        copy.blend = BlendMode::Step;
        return copy;
    }

    /// Sets this field's blend mode to `BlendMode::Linear`.
    constexpr FieldSpec lerp() const
        requires(std::floating_point<Member> || detail::HasLerp<Member> || detail::HasSchema<Member>)
    {
        FieldSpec copy = *this;
        copy.blend = BlendMode::Linear;
        return copy;
    }

    /// Sets this field's blend mode to `BlendMode::AngleDeg` (shortest arc in degrees).
    constexpr FieldSpec lerpAngleDeg() const
        requires std::floating_point<Member>
    {
        FieldSpec copy = *this;
        copy.blend = BlendMode::AngleDeg;
        return copy;
    }

    /// Sets this field's blend mode to `BlendMode::AngleRad` (shortest arc in radians).
    constexpr FieldSpec lerpAngleRad() const
        requires std::floating_point<Member>
    {
        FieldSpec copy = *this;
        copy.blend = BlendMode::AngleRad;
        return copy;
    }

    /// Encodes this integral non-bool field with varint (signed ZigZag) or varuint (unsigned) framing.
    constexpr FieldSpec varint() const
        requires(std::integral<Member> && !std::same_as<Member, bool>)
    {
        FieldSpec copy = *this;
        copy.useVarint = true;
        return copy;
    }
};

/// Creates a `FieldSpec` for `ptr` with default version (`1`), `BlendMode::Step`, and fixed-width encoding.
template <class Struct, class Member>
constexpr FieldSpec<Struct, Member> field(Member Struct::* ptr) noexcept {
    return FieldSpec<Struct, Member>{ptr};
}

namespace detail {

template <class U>
inline bool readNestedValue(Reader& r, U& out) {
    if constexpr (CodecRead<U>) {
        return static_cast<bool>(Codec<U>::read(r, out));
    } else if constexpr (HasSchema<U>) {
        return static_cast<bool>(Codec<U>::read(r, out, schemaVersion<U>()));
    } else if constexpr (CodecVersionedRead<U>) {
        return static_cast<bool>(Codec<U>::read(r, out, 1u));
    } else {
        static_assert(CodecRead<U> || CodecVersionedRead<U>, "playback::sdk::Codec<T> must define read()");
        return false;
    }
}

template <class T, class Spec>
inline void writeSchemaField(Writer& w, T const& value, Spec const& spec) {
    if (!w.ok()) {
        return;
    }
    using Member = typename Spec::member_type;
    if (spec.useVarint) {
        if constexpr (std::integral<Member> && !std::same_as<Member, bool>) {
            if constexpr (std::is_signed_v<Member>) {
                w.varint(static_cast<int64_t>(value.*(spec.ptr)));
            } else {
                w.varuint(static_cast<uint64_t>(value.*(spec.ptr)));
            }
            return;
        }
    }
    Codec<Member>::write(w, value.*(spec.ptr));
}

template <class T, class Spec>
inline bool readSchemaField(Reader& r, T& out, uint32_t recordedVersion, Spec const& spec) {
    using Member = typename Spec::member_type;
    using Fallback = typename Spec::fallback_type;
    if (spec.minVersion <= recordedVersion) {
        if (spec.useVarint) {
            if constexpr (std::integral<Member> && !std::same_as<Member, bool>) {
                if constexpr (std::is_signed_v<Member>) {
                    int64_t const raw = r.varint();
                    if (!r.ok()) {
                        return false;
                    }
                    if constexpr (sizeof(Member) < sizeof(int64_t)) {
                        if (raw < static_cast<int64_t>((std::numeric_limits<Member>::min)())
                            || raw > static_cast<int64_t>((std::numeric_limits<Member>::max)())) {
                            r.fail();
                            return false;
                        }
                    }
                    out.*(spec.ptr) = static_cast<Member>(raw);
                    return true;
                } else {
                    uint64_t const raw = r.varuint();
                    if (!r.ok()) {
                        return false;
                    }
                    if constexpr (sizeof(Member) < sizeof(uint64_t)) {
                        if (raw > static_cast<uint64_t>((std::numeric_limits<Member>::max)())) {
                            r.fail();
                            return false;
                        }
                    }
                    out.*(spec.ptr) = static_cast<Member>(raw);
                    return true;
                }
            }
        }
        return readNestedValue(r, out.*(spec.ptr));
    }
    if constexpr (std::same_as<Fallback, DefaultFallback>) {
        out.*(spec.ptr) = Member{};
    } else {
        out.*(spec.ptr) = static_cast<Member>(spec.fallback);
    }
    return true;
}

} // namespace detail

// --- Built-in Codec<T> specializations for scalars and strings ---

template <>
struct Codec<bool> {
    static void write(Writer& w, bool v) { w.boolean(v); }
    static bool read(Reader& r, bool& out) {
        out = r.boolean();
        return r.ok();
    }
};

template <>
struct Codec<uint8_t> {
    static void write(Writer& w, uint8_t v) { w.u8(v); }
    static bool read(Reader& r, uint8_t& out) {
        out = r.u8();
        return r.ok();
    }
};

template <>
struct Codec<uint16_t> {
    static void write(Writer& w, uint16_t v) { w.u16(v); }
    static bool read(Reader& r, uint16_t& out) {
        out = r.u16();
        return r.ok();
    }
};

template <>
struct Codec<uint32_t> {
    static void write(Writer& w, uint32_t v) { w.u32(v); }
    static bool read(Reader& r, uint32_t& out) {
        out = r.u32();
        return r.ok();
    }
};

template <>
struct Codec<uint64_t> {
    static void write(Writer& w, uint64_t v) { w.u64(v); }
    static bool read(Reader& r, uint64_t& out) {
        out = r.u64();
        return r.ok();
    }
};

template <>
struct Codec<int8_t> {
    static void write(Writer& w, int8_t v) { w.i8(v); }
    static bool read(Reader& r, int8_t& out) {
        out = r.i8();
        return r.ok();
    }
};

template <>
struct Codec<int16_t> {
    static void write(Writer& w, int16_t v) { w.i16(v); }
    static bool read(Reader& r, int16_t& out) {
        out = r.i16();
        return r.ok();
    }
};

template <>
struct Codec<int32_t> {
    static void write(Writer& w, int32_t v) { w.i32(v); }
    static bool read(Reader& r, int32_t& out) {
        out = r.i32();
        return r.ok();
    }
};

template <>
struct Codec<int64_t> {
    static void write(Writer& w, int64_t v) { w.i64(v); }
    static bool read(Reader& r, int64_t& out) {
        out = r.i64();
        return r.ok();
    }
};

template <>
struct Codec<float> {
    static void write(Writer& w, float v) { w.f32(v); }
    static bool read(Reader& r, float& out) {
        out = r.f32();
        return r.ok();
    }
};

template <>
struct Codec<double> {
    static void write(Writer& w, double v) { w.f64(v); }
    static bool read(Reader& r, double& out) {
        out = r.f64();
        return r.ok();
    }
};

template <>
struct Codec<std::string> {
    static void write(Writer& w, std::string const& v) { w.string(v); }
    static bool read(Reader& r, std::string& out) {
        out = r.string();
        return r.ok();
    }
};

// --- Built-in Codec<T> partial specializations for enums, containers, and Schema<T> ---

template <class E>
    requires std::is_enum_v<E> && (!detail::HasSchema<E>)
struct Codec<E> {
    using Underlying = std::underlying_type_t<E>;

    static void write(Writer& w, E v) { Codec<Underlying>::write(w, static_cast<Underlying>(v)); }

    static bool read(Reader& r, E& out) {
        Underlying raw{};
        if (!Codec<Underlying>::read(r, raw)) {
            return false;
        }
        out = static_cast<E>(raw);
        return r.ok();
    }
};

template <class T, size_t N>
    requires(!detail::HasSchema<std::array<T, N>>)
    && detail::CodecWrite<T>
    && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
struct Codec<std::array<T, N>> {
    static void write(Writer& w, std::array<T, N> const& v) {
        for (auto const& elem : v) {
            if (!w.ok()) {
                return;
            }
            Codec<T>::write(w, elem);
        }
    }

    static bool read(Reader& r, std::array<T, N>& out) {
        for (auto& elem : out) {
            if (!detail::readNestedValue(r, elem)) {
                return false;
            }
        }
        return r.ok();
    }
};

template <class T>
    requires(!detail::HasSchema<std::vector<T>>)
    && detail::CodecWrite<T>
    && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
struct Codec<std::vector<T>> {
    static void write(Writer& w, std::vector<T> const& v) {
        if constexpr (std::same_as<T, uint8_t>) {
            w.bytes(v);
        } else {
            w.varuint(static_cast<uint64_t>(v.size()));
            for (auto const& elem : v) {
                if (!w.ok()) {
                    return;
                }
                Codec<T>::write(w, elem);
            }
        }
    }

    static bool read(Reader& r, std::vector<T>& out) {
        if constexpr (std::same_as<T, uint8_t>) {
            out = r.bytes();
            return r.ok();
        } else {
            uint64_t const count = r.varuint();
            if (!r.ok() || count > Writer::kMaxSize) {
                r.fail();
                return false;
            }
            out.clear();
            auto const n = static_cast<size_t>(count);
            out.reserve((std::min)(n, r.remaining()));
            for (size_t i = 0; i < n; ++i) {
                T elem{};
                if (!detail::readNestedValue(r, elem)) {
                    return false;
                }
                out.push_back(std::move(elem));
            }
            return r.ok();
        }
    }
};

template <class T>
    requires(!detail::HasSchema<std::optional<T>>)
    && detail::CodecWrite<T>
    && (detail::CodecRead<T> || detail::CodecVersionedRead<T>)
struct Codec<std::optional<T>> {
    static void write(Writer& w, std::optional<T> const& v) {
        w.boolean(v.has_value());
        if (v.has_value()) {
            Codec<T>::write(w, *v);
        }
    }

    static bool read(Reader& r, std::optional<T>& out) {
        bool const has = r.boolean();
        if (!r.ok()) {
            return false;
        }
        if (!has) {
            out.reset();
            return true;
        }
        T elem{};
        if (!detail::readNestedValue(r, elem)) {
            return false;
        }
        out = std::move(elem);
        return r.ok();
    }
};

template <class T>
    requires detail::HasSchema<T>
struct Codec<T> {
    static void write(Writer& w, T const& value) {
        (void)detail::schemaVersion<T>();
        std::apply(
            [&](auto const&... specs) {
                if constexpr (sizeof...(specs) == 0) {
                    (void)w;
                    (void)value;
                } else {
                    (detail::writeSchemaField(w, value, specs), ...);
                }
            },
            detail::schemaFields<T>()
        );
    }

    static bool read(Reader& r, T& out, uint32_t recordedVersion) {
        uint32_t const minVer = detail::schemaMinVersion<T>();
        uint32_t const maxVer = detail::schemaVersion<T>();
        if (recordedVersion < minVer || recordedVersion > maxVer) {
            return false;
        }
        bool const allOk = std::apply(
            [&](auto const&... specs) -> bool {
                if constexpr (sizeof...(specs) == 0) {
                    (void)r;
                    (void)out;
                    (void)recordedVersion;
                    return true;
                } else {
                    return (detail::readSchemaField(r, out, recordedVersion, specs) && ...);
                }
            },
            detail::schemaFields<T>()
        );
        return allOk && r.ok();
    }
};

// --- Interpolation (`Lerp<T>`, angular helpers, and `blend()`) ---

namespace detail {

inline float clampAlpha(float alpha) noexcept {
    if (std::isnan(alpha)) {
        return 0.0f;
    }
    return std::clamp(alpha, 0.0f, 1.0f);
}

} // namespace detail

/// Shortest-arc angular interpolation in degrees between `a` and `b` at factor `alpha` clamped to `[0, 1]`.
/// Returns `b` if either endpoint is non-finite.
template <std::floating_point F>
inline F lerpAngleDeg(F a, F b, float alpha) noexcept {
    if (!std::isfinite(a) || !std::isfinite(b)) {
        return b;
    }
    F delta = std::fmod(b - a, F{360});
    if (!std::isfinite(delta)) {
        return b;
    }
    if (delta > F{180}) {
        delta -= F{360};
    }
    if (delta < F{-180}) {
        delta += F{360};
    }
    return a + delta * static_cast<F>(detail::clampAlpha(alpha));
}

/// Shortest-arc angular interpolation in radians between `a` and `b` at factor `alpha` clamped to `[0, 1]`.
/// Returns `b` if either endpoint is non-finite.
template <std::floating_point F>
inline F lerpAngleRad(F a, F b, float alpha) noexcept {
    if (!std::isfinite(a) || !std::isfinite(b)) {
        return b;
    }
    constexpr F kPi = static_cast<F>(3.14159265358979323846L);
    constexpr F kTwoPi = static_cast<F>(6.28318530717958647692L);
    F delta = std::fmod(b - a, kTwoPi);
    if (!std::isfinite(delta)) {
        return b;
    }
    if (delta > kPi) {
        delta -= kTwoPi;
    }
    if (delta < -kPi) {
        delta += kTwoPi;
    }
    return a + delta * static_cast<F>(detail::clampAlpha(alpha));
}

template <>
struct Lerp<float> {
    static float blend(float prev, float curr, float alpha) noexcept {
        if (!std::isfinite(prev) || !std::isfinite(curr)) {
            return curr;
        }
        return std::lerp(prev, curr, detail::clampAlpha(alpha));
    }
};

template <>
struct Lerp<double> {
    static double blend(double prev, double curr, float alpha) noexcept {
        if (!std::isfinite(prev) || !std::isfinite(curr)) {
            return curr;
        }
        return std::lerp(prev, curr, static_cast<double>(detail::clampAlpha(alpha)));
    }
};

template <class T>
inline T blend(T const& prev, T const& curr, float alpha);

namespace detail {

template <class T, class Spec>
inline void blendSchemaField(T const& prev, T const& curr, T& out, float t, Spec const& spec) {
    (void)prev;
    (void)curr;
    (void)out;
    (void)t;
    using Member = typename Spec::member_type;
    if (spec.blend == BlendMode::Step) {
        return;
    }
    if (spec.blend == BlendMode::Linear) {
        if constexpr (HasLerp<Member>) {
            out.*(spec.ptr) = static_cast<Member>(Lerp<Member>::blend(prev.*(spec.ptr), curr.*(spec.ptr), t));
        } else if constexpr (std::floating_point<Member>) {
            Member const p = prev.*(spec.ptr);
            Member const c = curr.*(spec.ptr);
            out.*(spec.ptr) = (!std::isfinite(p) || !std::isfinite(c)) ? c : std::lerp(p, c, static_cast<Member>(t));
        } else if constexpr (HasSchema<Member>) {
            out.*(spec.ptr) = playback::sdk::blend(prev.*(spec.ptr), curr.*(spec.ptr), t);
        }
        return;
    }
    if (spec.blend == BlendMode::AngleDeg) {
        if constexpr (std::floating_point<Member>) {
            out.*(spec.ptr) = lerpAngleDeg(prev.*(spec.ptr), curr.*(spec.ptr), t);
        }
        return;
    }
    if (spec.blend == BlendMode::AngleRad) {
        if constexpr (std::floating_point<Member>) {
            out.*(spec.ptr) = lerpAngleRad(prev.*(spec.ptr), curr.*(spec.ptr), t);
        }
        return;
    }
}

} // namespace detail

/// Blends between `prev` and `curr` at `alpha` (clamped to `[0, 1]`, NaN -> `0`).
/// Uses `Lerp<T>` if specialized, else per-field `Schema<T>` blending, else returns `curr`.
template <class T>
inline T blend(T const& prev, T const& curr, float alpha) {
    float const t = detail::clampAlpha(alpha);
    if constexpr (detail::HasLerp<T>) {
        return static_cast<T>(Lerp<T>::blend(prev, curr, t));
    } else if constexpr (detail::HasSchema<T>) {
        (void)detail::schemaVersion<T>();
        T out = curr;
        std::apply(
            [&](auto const&... specs) {
                if constexpr (sizeof...(specs) == 0) {
                    (void)prev;
                    (void)curr;
                    (void)out;
                    (void)t;
                } else {
                    (detail::blendSchemaField(prev, curr, out, t, specs), ...);
                }
            },
            detail::schemaFields<T>()
        );
        return out;
    } else {
        (void)prev;
        (void)t;
        return curr;
    }
}

} // namespace playback::sdk

#endif // PLAYBACK_SDK_SCHEMA_HPP
