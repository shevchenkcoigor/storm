#include <gtest/gtest.h>
#include <sys/wait.h> // waitpid (POSIX, not in `import std;`)
#include <unistd.h>   // fork, pipe, _exit

import std;
import storm_orm_value_bind;
import storm_orm_stitch_key;
// Deliberately NOT importing storm_orm_utilities or storm: this TU proves the value-binding
// helpers and StitchKey live in leaf modules that stand on their own (#671).

namespace {
    using namespace storm::orm::utilities;

    struct NotBindable {
        int payload{};
    };

    // A random device with a fixed output: word i is i, except `changed_word`, which is inverted.
    struct FakeRandomDevice {
        using result_type = std::uint32_t;
        static constexpr auto min() -> result_type {
            return std::numeric_limits<result_type>::min();
        }
        static constexpr auto max() -> result_type {
            return std::numeric_limits<result_type>::max();
        }
        auto operator()() -> result_type {
            const result_type word = next_word++;
            return word == changed_word ? ~word : word;
        }

        result_type changed_word{max()}; // default: no word is changed
        result_type next_word{0};
    };

    // ── storm_orm_value_bind ─────────────────────────────────────────────────────
    static_assert(is_optional_v<std::optional<float>>);
    static_assert(!is_optional_v<float>);
    static_assert(std::is_same_v<optional_inner_type_t<std::optional<std::string>>, std::string>);
    static_assert(is_chrono_duration_v<std::chrono::minutes>);
    static_assert(BindableType<std::optional<std::chrono::year_month_day>>);
    static_assert(!BindableType<NotBindable>);
    // #920: the readers run on the noexcept extract path, so they must never throw.
    static_assert(noexcept(chrono_conv::string_to_ymd(std::string_view{})));
    static_assert(noexcept(chrono_conv::string_to_tp(std::string_view{})));

    // ── storm_orm_stitch_key ─────────────────────────────────────────────────────
    static_assert(StitchKey::MAX_PARTS == 4, "StitchKey holds at most four 8-byte parts");

    // ── fork helpers (#1055) ─────────────────────────────────────────────────────
    // Below the static_asserts on purpose: with the PCH, using UUID before the first mention of std::string
    // makes that name ambiguous (see SKIP_PRECOMPILE_HEADERS in tests/CMakeLists.txt).
    constexpr std::size_t UUID_TEXT_SIZE = 36;

    // One write of 36 bytes is below PIPE_BUF, so it is atomic: several processes can share the pipe.
    auto send_new_uuid(int write_fd) -> bool {
        const UUID uuid = UUID::generate();
        return ::write(write_fd, uuid.value.data(), uuid.value.size()) == static_cast<ssize_t>(UUID_TEXT_SIZE);
    }

    auto exited_cleanly(pid_t child) -> bool {
        int status = 0;
        return child > 0 && ::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

    enum class ForksChild : std::uint8_t { No, Yes };

    // The whole life of a forked child: no gtest, and _exit, so no destructor touches the parent's
    // database connections. noexcept: an exception aborts the child, which fails the parent's test.
    // ForksChild::Yes: it forks a child of its own, then sends a second UUID.
    [[noreturn]] auto run_uuid_child(int write_fd, ForksChild forks_child) noexcept -> void {
        ::alarm(60); // a stuck child must not hang the suite
        bool sent = send_new_uuid(write_fd);
        if (forks_child == ForksChild::Yes) {
            const pid_t child = ::fork();
            if (child == 0) {
                run_uuid_child(write_fd, ForksChild::No);
            }
            const bool sent_after_fork = send_new_uuid(write_fd);
            const bool child_ok        = exited_cleanly(child);
            sent                       = sent && sent_after_fork && child_ok;
        }
        ::_exit(sent ? 0 : 1);
    }

    // Everything written to the pipe until every writer has closed it.
    auto read_to_end(int read_fd) -> std::string {
        std::string           text;
        std::array<char, 256> chunk{};
        ssize_t               count = 0;
        while ((count = ::read(read_fd, chunk.data(), chunk.size())) > 0) {
            text.append(chunk.data(), static_cast<std::size_t>(count));
        }
        return text;
    }
} // namespace

TEST(UtilitiesModules, ValueBindRoundTripsDateThroughChronoConv) {
    constexpr std::chrono::year_month_day ymd{std::chrono::year{2026}, std::chrono::month{10}, std::chrono::day{22}};
    const auto                            text = chrono_conv::ymd_to_string(ymd);
    EXPECT_EQ(text, "2026-10-22");
    EXPECT_TRUE(chrono_conv::string_to_ymd(text) == ymd);
}

TEST(UtilitiesModules, ValueBindRoundTripsTimePointThroughChronoConv) {
    const auto tp = std::chrono::sys_days{std::chrono::year{2026} / 10 / 22} + std::chrono::hours{13} +
                    std::chrono::minutes{4} + std::chrono::seconds{5};
    const auto text = chrono_conv::tp_to_string(tp);
    EXPECT_EQ(text, "2026-10-22 13:04:05");
    EXPECT_TRUE(chrono_conv::string_to_tp(text) == tp);
}

// #920: text a foreign writer left in a date column must not terminate the process.
TEST(UtilitiesModules, MalformedDateTextYieldsDefaultInsteadOfThrowing) {
    for (const std::string_view bad :
         {"N/A",
          "2024",
          "2024-01",
          "2024-01-",
          "abcd-ef-gh",
          "2024/01/15",
          "2024-13-01",
          "2024-02-30",
          "2024-00-10",
          "-",
          "  ",
          ""}) {
        EXPECT_TRUE(chrono_conv::string_to_ymd(bad) == std::chrono::year_month_day{}) << bad;
    }
}

TEST(UtilitiesModules, MalformedTimePointTextYieldsDefaultInsteadOfThrowing) {
    for (const std::string_view bad :
         {"N/A",
          "2024",
          "2024-01-15",
          "2024-01-15 10",
          "2024-01-15 10:30",
          "2024-01-15 10:30:",
          "2024-01-15 ab:cd:ef",
          "2024-13-15 10:30:00",
          "2024-01-15T10:30:00",
          "garbage garbage garbage",
          "",
          "2024-01-15 24:00:00",
          "2024-01-15 10:60:00",
          "2024-01-15 10:30:60",
          "2024-01-15 99:99:99"}) {
        EXPECT_TRUE(chrono_conv::string_to_tp(bad) == std::chrono::system_clock::time_point{}) << bad;
    }
}

TEST(UtilitiesModules, WellFormedDateAndTimePointTextStillParses) {
    using namespace std::chrono;
    const year_month_day expected_date{year{2024} / 2 / 29};
    EXPECT_TRUE(chrono_conv::string_to_ymd("2024-02-29") == expected_date);
    const auto expected_tp = sys_days{year{2024} / 1 / 15} + hours{10} + minutes{30} + seconds{45};
    EXPECT_TRUE(chrono_conv::string_to_tp("2024-01-15 10:30:45") == expected_tp);
    // Text after the seconds (PG fraction / zone) is ignored, and so is text after a date.
    EXPECT_TRUE(chrono_conv::string_to_tp("2024-01-15 10:30:45.123456") == expected_tp);
    EXPECT_TRUE(chrono_conv::string_to_tp("2024-01-15 10:30:45+00") == expected_tp);
    const year_month_day jan15{year{2024} / 1 / 15};
    EXPECT_TRUE(chrono_conv::string_to_ymd("2024-01-15 10:30:45") == jan15);
}

TEST(UtilitiesModules, ZeroPaddedPadsToWidthAndNeverTruncates) {
    EXPECT_EQ(zero_padded(0, 4), "0000");
    EXPECT_EQ(zero_padded(7, 2), "07");
    EXPECT_EQ(zero_padded(12345, 2), "12345");
    EXPECT_EQ(zero_padded(42, 20), "00000000000000000042");
    EXPECT_EQ(zero_padded(std::numeric_limits<std::uint64_t>::max(), 20), "18446744073709551615");
}

TEST(UtilitiesModules, AppendZeroPaddedAppendsAfterExistingText) {
    std::string out{"x"};
    append_zero_padded(out, 5, 3);
    EXPECT_EQ(out, "x005");
}

TEST(UtilitiesModules, ChronoConvPadsSmallDateAndTimeFields) {
    constexpr std::chrono::year_month_day ymd{std::chrono::year{5}, std::chrono::month{1}, std::chrono::day{2}};
    EXPECT_EQ(chrono_conv::ymd_to_string(ymd), "0005-01-02");

    const auto tp = std::chrono::sys_days{std::chrono::year{2026} / 1 / 2} + std::chrono::hours{1} +
                    std::chrono::minutes{2} + std::chrono::seconds{3};
    EXPECT_EQ(chrono_conv::tp_to_string(tp), "2026-01-02 01:02:03");
}

// The sign counts toward the 4-character year field, as std::format("{:04d}") rendered it.
TEST(UtilitiesModules, ChronoConvKeepsTheSignOfANegativeYear) {
    constexpr std::chrono::year_month_day ymd{std::chrono::year{-5}, std::chrono::month{1}, std::chrono::day{2}};
    EXPECT_EQ(chrono_conv::ymd_to_string(ymd), "-005-01-02");
}

TEST(UtilitiesModules, ValueBindExposesUuidAndItsHash) {
    const auto generated = UUID::generate();
    EXPECT_TRUE(UUID::is_valid(generated.value));
    EXPECT_FALSE(UUID::is_valid("not-a-uuid"));

    std::unordered_map<UUID, int> by_uuid;
    by_uuid.try_emplace(generated, 7);
    EXPECT_EQ(by_uuid.at(UUID{generated.value}), 7);
}

// #922: canonical() formats the parsed bytes itself. The literal holds every hex digit as the high and
// as the low half of a byte; generate() gets its text from uuids::to_string, an independent formatter.
TEST(UtilitiesModules, UuidCanonicalFormatsEveryDigitAndPosition) {
    static_assert(noexcept(UUID::canonical(std::string_view{})));
    const auto canonical = [](std::string_view text) {
        return UUID::canonical(text).transform([](const auto& chars) {
            return std::string(chars.begin(), chars.end());
        });
    };
    EXPECT_EQ(canonical("{0123456789ABCDEFFEDCBA9876543210}"), "01234567-89ab-cdef-fedc-ba9876543210");
    for (int i = 0; i < 100; ++i) {
        const UUID generated = UUID::generate();
        EXPECT_EQ(canonical(generated.value), generated.value);
    }
    EXPECT_FALSE(canonical("not-a-uuid").has_value());
    EXPECT_FALSE(canonical("").has_value());
}

// #922: equality and the hash follow the UUID, not its spelling; text that is not a UUID keeps
// comparing as text.
TEST(UtilitiesModules, UuidEqualityAndHashIgnoreTheSpelling) {
    const UUID canonical{"abcdefab-cdef-4abc-8def-abcdefabcdef"};
    for (const std::string_view spelling :
         {"ABCDEFAB-CDEF-4ABC-8DEF-ABCDEFABCDEF",
          "{abcdefab-cdef-4abc-8def-abcdefabcdef}",
          "abcdefabcdef4abc8defabcdefabcdef",
          "ab-cdefabcdef4abc8defabcdefabcd-ef"}) {
        EXPECT_TRUE(canonical == UUID{spelling}) << spelling;
        EXPECT_EQ(std::hash<UUID>{}(canonical), std::hash<UUID>{}(UUID{spelling})) << spelling;
    }
    EXPECT_FALSE(canonical == UUID{"abcdefab-cdef-4abc-8def-abcdefabcdee"});
    EXPECT_FALSE(canonical == UUID{"not-a-uuid"});
    EXPECT_FALSE(UUID{"not-a-uuid"} == canonical);
    EXPECT_FALSE(canonical == UUID{});

    EXPECT_TRUE(UUID{} == UUID{});
    EXPECT_TRUE(UUID{"not-a-uuid"} == UUID{"not-a-uuid"});
    EXPECT_FALSE(UUID{"not-a-uuid"} == UUID{"NOT-A-UUID"});
    EXPECT_EQ(std::hash<UUID>{}(UUID{"not-a-uuid"}), std::hash<UUID>{}(UUID{"not-a-uuid"}));
}

// #921: with one 32-bit seed word there were only 2^32 UUID sequences. Every word up to the
// engine's full state must reach the seed, so changing any one of them changes the engine.
TEST(UtilitiesModules, UuidEngineSeedDependsOnAFullStateOfDeviceWords) {
    const auto baseline = seeded_mt19937(FakeRandomDevice{});
    EXPECT_TRUE(baseline == seeded_mt19937(FakeRandomDevice{}));
    for (std::uint32_t word = 0; word < std::mt19937::state_size; ++word) {
        EXPECT_FALSE(baseline == seeded_mt19937(FakeRandomDevice{.changed_word = word})) << "seed word " << word;
    }
}

// #1055: fork() copies the thread's engine. The parent, two sibling children and a grandchild must not
// continue the same UUID sequence.
TEST(UtilitiesModules, UuidGenerateDoesNotRepeatAcrossFork) {
    std::set<std::string, std::less<>> uuids;
    uuids.insert(UUID::generate().value); // seeds the engine that fork() copies

    std::array<int, 2> pipe_fds{};
    ASSERT_EQ(::pipe(pipe_fds.data()), 0);
    const auto [read_fd, write_fd] = pipe_fds;

    const pid_t first_child = ::fork();
    if (first_child == 0) {
        run_uuid_child(write_fd, ForksChild::Yes);
    }
    const pid_t second_child = ::fork();
    if (second_child == 0) {
        run_uuid_child(write_fd, ForksChild::No);
    }
    ::close(write_fd);
    const std::string received = read_to_end(read_fd);
    ::close(read_fd);
    EXPECT_TRUE(exited_cleanly(first_child));
    EXPECT_TRUE(exited_cleanly(second_child));

    // First child before and after its own fork, the grandchild, the second child.
    constexpr std::size_t RECEIVED_UUIDS = 4;
    ASSERT_EQ(received.size(), RECEIVED_UUIDS * UUID_TEXT_SIZE);
    for (std::size_t pos = 0; pos < received.size(); pos += UUID_TEXT_SIZE) {
        const std::string uuid = received.substr(pos, UUID_TEXT_SIZE);
        EXPECT_TRUE(UUID::is_valid(uuid)) << uuid;
        EXPECT_TRUE(uuids.insert(uuid).second) << "repeated in a forked process: " << uuid;
    }
    EXPECT_TRUE(uuids.insert(UUID::generate().value).second) << "the parent repeated a child's UUID";
}

TEST(UtilitiesModules, StitchKeyModuleExposesEqualityHashAndFirstWord) {
    StitchKey lhs;
    lhs.append_int64(99);
    StitchKey rhs;
    rhs.append_int64(99);
    EXPECT_TRUE(lhs == rhs);
    EXPECT_EQ(std::hash<StitchKey>{}(lhs), std::hash<StitchKey>{}(rhs));
    EXPECT_EQ(lhs.first_word(), std::uint64_t{99});
}
