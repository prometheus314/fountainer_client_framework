// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Result<T> — small expected implementation (concept §19.1); the body could
// be replaced by std::expected without changing the call sites.
#pragma once

#include <cassert>
#include <new>
#include <type_traits>
#include <utility>
#include <variant>

#include <fountainer/error.hpp>

namespace fountainer {

// Avoids ambiguity when T itself is constructible from an Error.
struct unexpected_t {
    Error error;
};

// Usage: return fail(timeout_error("dp_read"));
inline unexpected_t fail(Error error) { return unexpected_t{std::move(error)}; }

// value() on an error and error() on a success throw
// std::bad_variant_access.
template <typename T>
class Result {
public:
    using value_type = T;

    Result(T value) : store_(std::in_place_index<0>, std::move(value)) {}
    Result(unexpected_t error)
        : store_(std::in_place_index<1>, std::move(error.error))
    {
    }

    // Errors may move losslessly between Result types:
    //   Result<Foo> f = ...; if (!f) return Result<Bar>{fail(f.error())};
    template <typename U>
    Result(const Result<U>& other, std::enable_if_t<!std::is_same_v<T, U>, int> = 0)
        : store_(std::in_place_index<1>, other.error())
    {
        assert(!other.has_value() && "only errors are convertible");
    }

    [[nodiscard]] bool has_value() const noexcept { return store_.index() == 0; }
    explicit operator bool() const noexcept { return has_value(); }

    T& value() & { return std::get<0>(store_); }
    const T& value() const& { return std::get<0>(store_); }
    T&& value() && { return std::get<0>(std::move(store_)); }

    T* operator->() { return &std::get<0>(store_); }
    const T* operator->() const { return &std::get<0>(store_); }
    T& operator*() & { return std::get<0>(store_); }
    const T& operator*() const& { return std::get<0>(store_); }
    T&& operator*() && { return std::get<0>(std::move(store_)); }

    const Error& error() const& { return std::get<1>(store_); }
    Error&& error() && { return std::get<1>(std::move(store_)); }

    T value_or(T fallback) const&
    {
        return has_value() ? std::get<0>(store_) : std::move(fallback);
    }

private:
    std::variant<T, Error> store_;
};

template <>
class Result<void> {
public:
    using value_type = void;

    // Default-constructed = success.
    Result() = default;
    Result(unexpected_t error) : error_(std::move(error.error)), ok_(false) {}

    // other must be an error (checked by assert in debug builds).
    template <typename U>
    Result(const Result<U>& other) : error_(other.error()), ok_(false)
    {
        assert(!other.has_value() && "only errors are convertible");
    }

    [[nodiscard]] bool has_value() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    // Only for generic code that calls value() on any Result.
    void value() const {}

    // On success a default-constructed Error (Internal).
    const Error& error() const& { return error_; }
    Error&& error() && { return std::move(error_); }

private:
    Error error_{};
    bool ok_ = true;
};

using Status = Result<void>;

inline Status ok() { return Status{}; }

}  // namespace fountainer
