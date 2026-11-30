// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Result<T> — kleine expected-Implementierung (Konzept §19.1). Das Projekt
// baut inzwischen mit C++23; der Rumpf kann durch std::expected ersetzt
// werden, ohne dass sich die Aufrufstellen aendern.
#pragma once

#include <cassert>
#include <new>
#include <type_traits>
#include <utility>
#include <variant>

#include <fountainer/error.hpp>

namespace fountainer {

// Explizit "das hier ist ein Fehler" — vermeidet Mehrdeutigkeit, wenn T
// selbst aus einem Error konstruierbar waere.
struct unexpected_t {
    Error error;
};

// Verpackt einen Error fuer die Rueckgabe aus einer Result-Funktion:
//   return fail(timeout_error("dp_read"));
inline unexpected_t fail(Error error) { return unexpected_t{std::move(error)}; }

// Entweder ein Wert vom Typ T oder ein Error. Vor value()/operator*/
// operator-> bzw. error() ist der Zustand zu pruefen: value() auf einem
// Fehler und error() auf einem Erfolg werfen std::bad_variant_access.
template <typename T>
class Result {
public:
    using value_type = T;

    // Erfolg: implizit aus einem Wert.
    Result(T value) : store_(std::in_place_index<0>, std::move(value)) {}
    // Fehler: implizit aus fail(...).
    Result(unexpected_t error)
        : store_(std::in_place_index<1>, std::move(error.error))
    {
    }

    // Fehler duerfen verlustfrei zwischen Result-Typen wandern:
    //   Result<Foo> f = ...; if (!f) return Result<Bar>{fail(f.error())};
    template <typename U>
    Result(const Result<U>& other, std::enable_if_t<!std::is_same_v<T, U>, int> = 0)
        : store_(std::in_place_index<1>, other.error())
    {
        assert(!other.has_value() && "nur Fehler sind konvertierbar");
    }

    // true = Erfolg (Wert vorhanden).
    [[nodiscard]] bool has_value() const noexcept { return store_.index() == 0; }
    // Gleichbedeutend mit has_value(): if (result) ...
    explicit operator bool() const noexcept { return has_value(); }

    // Zugriff auf den Wert; die &&-Ueberladung verschiebt ihn heraus.
    T& value() & { return std::get<0>(store_); }
    const T& value() const& { return std::get<0>(store_); }
    T&& value() && { return std::get<0>(std::move(store_)); }

    // Memberzugriff auf den Wert (result->feld); nur bei Erfolg gueltig.
    T* operator->() { return &std::get<0>(store_); }
    const T* operator->() const { return &std::get<0>(store_); }
    // Kurzform von value() (*result), gleiche Ueberladungen.
    T& operator*() & { return std::get<0>(store_); }
    const T& operator*() const& { return std::get<0>(store_); }
    T&& operator*() && { return std::get<0>(std::move(store_)); }

    // Der Fehler; nur gueltig, wenn has_value() == false. Die
    // &&-Ueberladung verschiebt ihn heraus.
    const Error& error() const& { return std::get<1>(store_); }
    Error&& error() && { return std::get<1>(std::move(store_)); }

    // Bequemer Default, wenn der Fehler die Anwendung nicht interessiert.
    T value_or(T fallback) const&
    {
        return has_value() ? std::get<0>(store_) : std::move(fallback);
    }

private:
    std::variant<T, Error> store_;
};

// Spezialisierung ohne Nutzwert — "erfolgreich" oder "Fehler".
template <>
class Result<void> {
public:
    using value_type = void;

    // Default-konstruiert = Erfolg.
    Result() = default;
    // Fehler: implizit aus fail(...).
    Result(unexpected_t error) : error_(std::move(error.error)), ok_(false) {}

    // Uebernimmt den Fehler eines anderen Result-Typs; other muss ein Fehler
    // sein (im Debug-Build per assert geprueft).
    template <typename U>
    Result(const Result<U>& other) : error_(other.error()), ok_(false)
    {
        assert(!other.has_value() && "nur Fehler sind konvertierbar");
    }

    // true = Erfolg.
    [[nodiscard]] bool has_value() const noexcept { return ok_; }
    // Gleichbedeutend mit has_value(): if (status) ...
    explicit operator bool() const noexcept { return ok_; }
    // Nur fuer generischen Code, der value() auf jedem Result aufruft.
    void value() const {}

    // Der Fehler; bei Erfolg ein default-konstruierter Error (Internal).
    // Die &&-Ueberladung verschiebt ihn heraus.
    const Error& error() const& { return error_; }
    Error&& error() && { return std::move(error_); }

private:
    Error error_{};
    bool ok_ = true;
};

// Rueckgabetyp fuer Operationen ohne Nutzwert (Validierung, Setter).
using Status = Result<void>;

// Erfolgswert fuer Status-Funktionen: return ok();
inline Status ok() { return Status{}; }

}  // namespace fountainer
