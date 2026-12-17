#include <gtest/gtest.h>
// Textual <meta> before the imports: without it this TU hits the PCH/`import std;`
// std::basic_string split described in tests/CMakeLists.txt ("... is not present in
// definition of 'std::__1::basic_string<char>'").
#include <meta>

import std;
import storm_orm_utilities;

// #727: ConstexprString used to drop whatever did not fit, so an undersized SQL buffer
// shipped a truncated statement that only failed at prepare time — or, for a list that
// still parsed, silently named fewer columns. Writing past the capacity is now a compile
// error. A write that does not fit makes the call fail constant evaluation, which inside a
// requires-expression is a substitution failure, so the concepts below observe it.

namespace {
    using storm::orm::utilities::ConstexprString;
    using storm::orm::utilities::LengthCounter;

    // Six characters need a capacity of seven: the buffer keeps a terminator.
    constexpr std::size_t kSix = 6;

    template <std::size_t N> consteval auto append_c_str() -> std::size_t {
        ConstexprString<N> s;
        s.append("abcdef");
        return s.len;
    }

    template <std::size_t N> consteval auto append_view() -> std::size_t {
        ConstexprString<N> s;
        s.append(std::string_view{"abcdef"});
        return s.len;
    }

    template <std::size_t N> consteval auto append_other() -> std::size_t {
        ConstexprString<N>        s;
        ConstexprString<kSix + 1> other{"abcdef"};
        s.append(other);
        return s.len;
    }

    template <std::size_t N> consteval auto append_number() -> std::size_t {
        ConstexprString<N> s;
        s.append_uint(123456);
        return s.len;
    }

    template <std::size_t N> consteval auto construct() -> std::size_t {
        ConstexprString<N> s{"abcdef"};
        return s.len;
    }

    template <std::size_t N>
    concept CStrFits = requires { typename std::integral_constant<std::size_t, append_c_str<N>()>; };
    template <std::size_t N>
    concept ViewFits = requires { typename std::integral_constant<std::size_t, append_view<N>()>; };
    template <std::size_t N>
    concept OtherFits = requires { typename std::integral_constant<std::size_t, append_other<N>()>; };
    template <std::size_t N>
    concept NumberFits = requires { typename std::integral_constant<std::size_t, append_number<N>()>; };
    template <std::size_t N>
    concept ConstructionFits = requires { typename std::integral_constant<std::size_t, construct<N>()>; };

    static_assert(CStrFits<kSix + 1> && !CStrFits<kSix>, "append(const char*) past the capacity must not compile");
    static_assert(ViewFits<kSix + 1> && !ViewFits<kSix>, "append(string_view) past the capacity must not compile");
    static_assert(
            OtherFits<kSix + 1> && !OtherFits<kSix>, "append(ConstexprString) past the capacity must not compile"
    );
    static_assert(NumberFits<kSix + 1> && !NumberFits<kSix>, "append_uint past the capacity must not compile");
    static_assert(
            ConstructionFits<kSix + 1> && !ConstructionFits<kSix>, "construction past the capacity must not compile"
    );

    // An exact fit keeps every character.
    static_assert(append_c_str<kSix + 1>() == kSix);
    static_assert(append_number<kSix + 1>() == kSix);

    // LengthCounter is the one counting sink (schema.cppm's ClauseSizer merged into it): it
    // takes every call a SQL writer makes on a ConstexprString and counts exactly what that
    // ConstexprString would hold, so a buffer sized from it fits by construction.
    template <typename Sink> consteval void write_sample(Sink& sink) {
        sink.append("CREATE TABLE ");
        sink.append(std::string_view{"\"t\""});
        sink.append(" (n VARCHAR(");
        sink.append_uint(0);
        sink.append_uint(9);
        sink.append_uint(10);
        sink.append_uint(18446744073709551615ULL);
        sink.append("))");
    }

    constexpr std::size_t kSampleLength = [] consteval {
        LengthCounter counter;
        write_sample(counter);
        return counter.len;
    }();

    constexpr auto kSample = [] consteval {
        ConstexprString<kSampleLength + 1> out;
        write_sample(out);
        return out;
    }();

    static_assert(kSample.len == kSampleLength, "LengthCounter counts exactly what the writer writes");
    static_assert(kSample.view() == "CREATE TABLE \"t\" (n VARCHAR(091018446744073709551615))");
} // namespace

TEST(ConstexprStringCapacity, ExactlySizedBufferHoldsTheWholeText) {
    EXPECT_EQ(kSample.view(), "CREATE TABLE \"t\" (n VARCHAR(091018446744073709551615))");
}
