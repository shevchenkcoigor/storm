#pragma once

#include <optional>
#include <stdlib.h> // setenv/unsetenv (POSIX, not in `import std;`)
#include <string>

namespace storm::test {

// The variable's name as its own type, so that name and value cannot be swapped silently.
struct EnvName {
    const char *text;
};

// Sets (or, with nullptr, unsets) an environment variable; restores it on scope exit.
class ScopedEnv {
  public:
    ScopedEnv(EnvName name, const char *value) : name_(name) {
        if (const char *old = ::getenv(name.text); old != nullptr) { // NOLINT(concurrency-mt-unsafe)
            old_ = old;
        }
        assign(value);
    }
    ~ScopedEnv() { assign(old_ ? old_->c_str() : nullptr); }
    ScopedEnv(const ScopedEnv &) = delete;
    auto operator=(const ScopedEnv &) -> ScopedEnv & = delete;
    ScopedEnv(ScopedEnv &&) = delete;
    auto operator=(ScopedEnv &&) -> ScopedEnv & = delete;

  private:
    auto assign(const char *value) const -> void {
        if (value != nullptr) {
            ::setenv(name_.text, value, 1); // NOLINT(concurrency-mt-unsafe)
        } else {
            ::unsetenv(name_.text); // NOLINT(concurrency-mt-unsafe)
        }
    }

    EnvName name_;
    std::optional<std::string> old_;
};

} // namespace storm::test
