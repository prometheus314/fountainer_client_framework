// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung des EventBus (Abonnieren, Zustellen ausserhalb des Locks).
#include "fountainer/events.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

namespace fountainer {
namespace {

// Kleiner Slot-Container: Abmelden waehrend einer laufenden Zustellung ist
// erlaubt, deshalb wird ueber eine Kopie der Handler iteriert.
template <typename Signature>
class SlotList {
public:
    using Handler = std::function<Signature>;

    // Traegt den Handler unter einem neuen Token ein (ab 1 aufsteigend, nie
    // wiederverwendet). Nimmt mutex_; von jedem Thread aufrufbar.
    std::uint64_t add(Handler handler)
    {
        std::lock_guard lock(mutex_);
        const std::uint64_t token = ++next_token_;
        slots_.emplace(token, std::move(handler));
        return token;
    }

    // Entfernt den Handler; unbekanntes Token ist ein No-op. Eine gerade
    // laufende Zustellung kann den Handler noch einmal rufen, weil sie
    // ueber eine vorher gezogene Kopie iteriert.
    void remove(std::uint64_t token)
    {
        std::lock_guard lock(mutex_);
        slots_.erase(token);
    }

    // Ruft alle Handler in Token-Reihenfolge (= Reihenfolge des
    // Abonnierens) auf dem Thread des Aufrufers. Der Mutex wird nur fuer
    // die Kopie gehalten, damit Handler abonnieren/abmelden duerfen, ohne
    // sich selbst zu blockieren. Die Argumente werden nicht weitergemovt,
    // weil jeder Handler denselben Wert sehen muss.
    template <typename... Args>
    void emit(Args&&... args)
    {
        std::vector<Handler> snapshot;
        {
            std::lock_guard lock(mutex_);
            snapshot.reserve(slots_.size());
            for (const auto& [token, handler] : slots_) snapshot.push_back(handler);
        }
        for (auto& handler : snapshot) handler(args...);
    }

private:
    std::mutex mutex_;
    std::map<std::uint64_t, Handler> slots_;
    std::uint64_t next_token_ = 0;
};

}  // namespace

// Eine SlotList pro Ereignistyp. Jede Liste hat ihren eigenen Mutex, die
// Typen blockieren sich also nicht gegenseitig.
struct EventBus::Impl {
    SlotList<void(const ConnectionStateChange&)> connection_state;
    SlotList<void(const Heartbeat&)> heartbeat;
    SlotList<void(const DeviceAlert&)> device_alert;
    SlotList<void(const OtaStatus&)> ota_status;
    SlotList<void(const ErrorReport&)> error_report;
    SlotList<void(const ProtocolWarning&)> protocol_warning;
    SlotList<void(std::string_view, const nlohmann::json&)> unknown;
};

// Impl liegt in einem shared_ptr, damit Subscriptions es schwach
// referenzieren koennen (siehe attach). Der Destruktor steht hier, weil
// Impl erst in dieser Datei vollstaendig ist.
EventBus::EventBus() : impl_(std::make_shared<Impl>()) {}
// Gibt Impl frei; noch lebende Subscriptions melden danach ins Leere ab.
EventBus::~EventBus() = default;

namespace {

// Das Token haelt Impl nur SCHWACH: ueberlebt eine Subscription den Bus,
// laeuft das Abmelden ins Leere statt in einen Dangling-Zugriff.
// (ImplT per Deduktion — der private Typ EventBus::Impl ist hier nicht
// benennbar, Zugriff via Template ist aber erlaubt.)
// Traegt handler in slots ein und liefert das RAII-Token dazu; ein leerer
// Handler ergibt ein inaktives Token ohne Eintrag.
template <typename ImplT, typename Slots, typename Handler>
Subscription attach(const std::shared_ptr<ImplT>& impl, Slots& slots,
                    Handler handler)
{
    // Ein leerer Handler wuerde beim naechsten publish() werfen.
    if (!handler) return Subscription{};
    const std::uint64_t token = slots.add(std::move(handler));
    // Abmeldeaktion des Tokens: nur entfernen, solange der Bus noch lebt.
    return Subscription(
        [weak = std::weak_ptr<ImplT>(impl), slots_ptr = &slots, token] {
            if (auto alive = weak.lock()) slots_ptr->remove(token);
        });
}

}  // namespace

// Die on_*-Methoden unterscheiden sich nur in der Slot-Liste: Handler
// eintragen und ein Subscription-Token zurueckgeben, dessen Zerstoerung
// wieder abmeldet. Von jedem Thread aufrufbar; die Handler laufen spaeter
// auf dem Thread, der publish() ruft (im Client der IO-Thread).

// Abonniert Zustandswechsel des Clients (inkl. Ursache bei Verlust).
Subscription EventBus::on_connection_state(
    std::function<void(const ConnectionStateChange&)> handler)
{
    return attach(impl_, impl_->connection_state, std::move(handler));
}

// Abonniert Heartbeat-Nachrichten des Geraets.
Subscription EventBus::on_heartbeat(std::function<void(const Heartbeat&)> handler)
{
    return attach(impl_, impl_->heartbeat, std::move(handler));
}

// Abonniert Alarmmeldungen des Geraets.
Subscription EventBus::on_device_alert(std::function<void(const DeviceAlert&)> handler)
{
    return attach(impl_, impl_->device_alert, std::move(handler));
}

// Abonniert OTA-Statusmeldungen.
Subscription EventBus::on_ota_status(std::function<void(const OtaStatus&)> handler)
{
    return attach(impl_, impl_->ota_status, std::move(handler));
}

// Abonniert Fehlerberichte des Geraets.
Subscription EventBus::on_error_report(std::function<void(const ErrorReport&)> handler)
{
    return attach(impl_, impl_->error_report, std::move(handler));
}

// Abonniert Warnungen der Protokollschicht (kein Verbindungsabbruch).
Subscription EventBus::on_protocol_warning(
    std::function<void(const ProtocolWarning&)> handler)
{
    return attach(impl_, impl_->protocol_warning, std::move(handler));
}

// Abonniert Nachrichten unbekannten Typs; der Handler bekommt Typname und
// rohe JSON-Nachricht.
Subscription EventBus::on_unknown_message(
    std::function<void(std::string_view, const nlohmann::json&)> handler)
{
    return attach(impl_, impl_->unknown, std::move(handler));
}

// publish()/publish_unknown(): synchrone Zustellung an alle Abonnenten des
// jeweiligen Typs auf dem Thread des Aufrufers. Kehrt erst zurueck, wenn
// alle Handler gelaufen sind; eine Exception eines Handlers bricht die
// Zustellung ab und geht an den Aufrufer.

// Stellt einen Zustandswechsel des Clients zu.
void EventBus::publish(const ConnectionStateChange& event)
{
    impl_->connection_state.emit(event);
}
// Stellt einen Heartbeat zu.
void EventBus::publish(const Heartbeat& event) { impl_->heartbeat.emit(event); }
// Stellt eine Alarmmeldung zu.
void EventBus::publish(const DeviceAlert& event) { impl_->device_alert.emit(event); }
// Stellt einen OTA-Status zu.
void EventBus::publish(const OtaStatus& event) { impl_->ota_status.emit(event); }
// Stellt einen Fehlerbericht zu.
void EventBus::publish(const ErrorReport& event) { impl_->error_report.emit(event); }
// Stellt eine Protokollwarnung zu.
void EventBus::publish(const ProtocolWarning& event)
{
    impl_->protocol_warning.emit(event);
}
// Stellt eine Nachricht unbekannten Typs samt Typnamen zu.
void EventBus::publish_unknown(std::string_view type, const nlohmann::json& message)
{
    impl_->unknown.emit(type, message);
}

// Kleinbuchstaben-Name des Zustands fuer Logs. "?" kommt nur bei einem
// ungueltigen Enum-Wert (der switch deckt alle Enumeratoren ab).
std::string_view to_string(ClientState state) noexcept
{
    switch (state) {
    case ClientState::Disconnected:         return "disconnected";
    case ClientState::Resolving:            return "resolving";
    case ClientState::TcpConnecting:        return "tcp_connecting";
    case ClientState::TlsHandshaking:       return "tls_handshaking";
    case ClientState::WebSocketHandshaking: return "websocket_handshaking";
    case ClientState::FountainHandshaking:  return "fountain_handshaking";
    case ClientState::Ready:                return "ready";
    case ClientState::Reconnecting:         return "reconnecting";
    case ClientState::Closing:              return "closing";
    }
    return "?";
}

}  // namespace fountainer
