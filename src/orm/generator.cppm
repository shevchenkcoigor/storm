///////////////////////////////////////////////////////////////////////////////
// Reference implementation of std::generator proposal P2168.
// Adapted for C++26 modules from lewissbaker/generator; reserved identifiers renamed (#919).
//
// See https://wg21.link/P2168 for details.
//
///////////////////////////////////////////////////////////////////////////////
// Copyright Lewis Baker, Corentin Jabot
//
// Use, modification and distribution is subject to the Boost Software License,
// Version 1.0.
// (See accompanying file LICENSE or http://www.boost.org/LICENSE_1_0.txt)
///////////////////////////////////////////////////////////////////////////////

module;

#include <cassert>

export module storm_orm_generator;

import std;

export namespace storm {

    template <typename T> class manual_lifetime {
      public:
        manual_lifetime() noexcept {}
        ~manual_lifetime() {}

        template <typename... Args> T& construct(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
            return *::new (static_cast<void*>(std::addressof(value_))) T((Args&&)args...); // NOSONAR
        }

        void destruct() noexcept(std::is_nothrow_destructible_v<T>) {
            value_.~T();
        }

        T& get() & noexcept {
            return value_;
        }
        T&& get() && noexcept {
            return static_cast<T&&>(value_);
        }
        const T& get() const& noexcept {
            return value_;
        }
        const T&& get() const&& noexcept {
            return static_cast<const T&&>(value_);
        }

      private:
        union {
            std::remove_const_t<T> value_;
        };
    };

    template <typename T> class manual_lifetime<T&> {
      public:
        manual_lifetime() noexcept : value_(nullptr) {}
        ~manual_lifetime() {}

        T& construct(T& value) noexcept {
            value_ = std::addressof(value);
            return value;
        }

        void destruct() noexcept {}

        T& get() const noexcept {
            return *value_;
        }

      private:
        T* value_;
    };

    template <typename T> class manual_lifetime<T&&> {
      public:
        manual_lifetime() noexcept : value_(nullptr) {}
        ~manual_lifetime() {}

        T&& construct(T&& value) noexcept {
            value_ = std::addressof(value);
            return static_cast<T&&>(value);
        }

        void destruct() noexcept {}

        T&& get() const noexcept {
            return static_cast<T&&>(*value_);
        }

      private:
        T* value_;
    };

    struct use_allocator_arg {};

    template <typename Ref, typename Value = std::remove_cvref_t<Ref>, typename Allocator = use_allocator_arg>
    class generator;

    template <typename Ref> struct generator_promise_base {
        template <typename Ref2, typename Value, typename Alloc> friend class generator;

        // Nested generators are unused here (#919): elements_of / nested yield was not carried over from
        // the reference implementation, so root_ is always this, and parentOrLeaf_ is always this
        // coroutine. The root_ != this branches and exception_ are kept on purpose: this file mirrors the
        // reference std::generator, which our libc++ does not ship yet. Before re-enabling nesting,
        // construct exception_ first: unhandled_exception() would assign into unconstructed storage.
        generator_promise_base*             root_;
        std::coroutine_handle<>             parentOrLeaf_;
        manual_lifetime<std::exception_ptr> exception_;
        manual_lifetime<Ref>                value_;

        explicit generator_promise_base(std::coroutine_handle<> thisCoro) noexcept
            : root_(this), parentOrLeaf_(thisCoro) {}

        ~generator_promise_base() {
            if (root_ != this) {
                exception_.destruct();
            }
        }

        std::suspend_always initial_suspend() noexcept {
            return {};
        }

        void return_void() noexcept {}

        void unhandled_exception() {
            if (root_ != this) {
                exception_.get() = std::current_exception();
            } else {
                throw;
            }
        }

        struct final_awaiter {
            bool await_ready() noexcept {
                return false;
            }

            template <typename Promise>
            std::coroutine_handle<> await_suspend(std::coroutine_handle<Promise> h) noexcept {
                Promise&                promise = h.promise();
                generator_promise_base& root    = *promise.root_;
                if (&root != &promise) {
                    auto parent        = promise.parentOrLeaf_;
                    root.parentOrLeaf_ = parent;
                    return parent;
                }
                return std::noop_coroutine();
            }

            void await_resume() noexcept {}
        };

        final_awaiter final_suspend() noexcept {
            return {};
        }

        std::suspend_always yield_value(Ref&& value) noexcept(std::is_nothrow_move_constructible_v<Ref>) {
            root_->value_.construct((Ref&&)value);
            return {};
        }

        template <typename T>
            requires(!std::is_reference_v<Ref>) && std::is_convertible_v<T, Ref>
        std::suspend_always yield_value(T&& value) noexcept(std::is_nothrow_constructible_v<Ref, T>) {
            root_->value_.construct((T&&)value);
            return {};
        }

        void resume() {
            parentOrLeaf_.resume();
        }

        void await_transform() = delete;
    };

    template <typename Generator, typename ByteAllocator, bool ExplicitAllocator = false> struct generator_promise;

    template <typename Ref, typename Value, typename Alloc, typename ByteAllocator, bool ExplicitAllocator>
    struct generator_promise<generator<Ref, Value, Alloc>, ByteAllocator, ExplicitAllocator> final
        : public generator_promise_base<Ref> {
        generator_promise() noexcept
            : generator_promise_base<Ref>(std::coroutine_handle<generator_promise>::from_promise(*this)) {}

        generator<Ref, Value, Alloc> get_return_object() noexcept {
            return generator<Ref, Value, Alloc>{std::coroutine_handle<generator_promise>::from_promise(*this)};
        }

        using generator_promise_base<Ref>::yield_value;
    };

    // Type-erased allocator specialisation (default)
    template <typename Ref, typename Value>
    class generator<Ref, Value, use_allocator_arg> : public std::ranges::view_base {
        using promise_base = generator_promise_base<Ref>;

      public:
        generator() noexcept : promise_(nullptr), coro_(), started_(false) {}

        generator(generator&& other) noexcept
            : promise_(std::exchange(other.promise_, nullptr))
            , coro_(std::exchange(other.coro_, {}))
            , started_(std::exchange(other.started_, false)) {}

        ~generator() noexcept {
            if (coro_) {
                if (started_ && !coro_.done()) {
                    promise_->value_.destruct();
                }
                coro_.destroy();
            }
        }

        generator& operator=(generator g) noexcept {
            swap(g);
            return *this;
        }

        void swap(generator& other) noexcept {
            std::swap(promise_, other.promise_);
            std::swap(coro_, other.coro_);
            std::swap(started_, other.started_);
        }

        struct sentinel {};

        class iterator {
          public:
            using iterator_category = std::input_iterator_tag;
            using difference_type   = std::ptrdiff_t;
            using value_type        = Value;
            using reference         = Ref;
            using pointer           = std::add_pointer_t<Ref>;

            iterator() noexcept       = default;
            iterator(const iterator&) = delete;

            iterator(iterator&& other) noexcept
                : promise_(std::exchange(other.promise_, nullptr)), coro_(std::exchange(other.coro_, {})) {}

            iterator& operator=(iterator&& other) noexcept {
                promise_ = std::exchange(other.promise_, nullptr);
                coro_    = std::exchange(other.coro_, {});
                return *this;
            }

            ~iterator() = default;

            friend bool operator==(const iterator& it, sentinel) noexcept {
                return it.coro_.done();
            }

            iterator& operator++() {
                promise_->value_.destruct();
                promise_->resume();
                return *this;
            }

            void operator++(int) {
                (void)operator++();
            }

            reference operator*() const noexcept {
                return static_cast<reference>(promise_->value_.get());
            }

          private:
            friend generator;

            explicit iterator(promise_base* promise, std::coroutine_handle<> coro) noexcept
                : promise_(promise), coro_(coro) {}

            promise_base*           promise_;
            std::coroutine_handle<> coro_;
        };

        // Preconditions, checked by assert only (undefined behaviour under NDEBUG):
        //   - call it once per generator: this is a single-pass range;
        //   - not on a moved-from or default-constructed generator, which has no coroutine.
        iterator begin() {
            assert(coro_);
            assert(!started_);
            started_ = true;
            coro_.resume();
            return iterator{promise_, coro_};
        }

        sentinel end() noexcept {
            return {};
        }

      private:
        template <typename Generator, typename ByteAllocator, bool ExplicitAllocator> friend struct generator_promise;

        template <typename Promise>
        explicit generator(std::coroutine_handle<Promise> coro) noexcept
            : promise_(std::addressof(coro.promise())), coro_(coro) {}

        promise_base*           promise_;
        std::coroutine_handle<> coro_;
        bool                    started_ = false;
    };

} // namespace storm

// Specialisations in namespace std — must be outside storm namespace
namespace std {

    template <typename Ref, typename Value, typename... Args>
    struct coroutine_traits<storm::generator<Ref, Value>, Args...> {
        using promise_type = storm::generator_promise<storm::generator<Ref, Value>, std::allocator<std::byte>>;
    };

    namespace ranges {
        template <typename T, typename U, typename Alloc>
        constexpr inline bool enable_view<storm::generator<T, U, Alloc>> = true;
    } // namespace ranges

} // namespace std
