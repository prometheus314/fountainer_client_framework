// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Kapselt den OpenSSL/Asio-TLS-Kontext (Konzept §23/§24): Root-CA,
// Peer-Verification und (bei mTLS) Client-Zertifikat + Key inklusive
// Konsistenzpruefung. Wirft std::runtime_error bei fehlerhaften Dateien —
// solche Fehler sind permanent und sollen beim Start auffallen, nicht in
// einer Reconnect-Schleife.
#pragma once

#include <boost/asio/ssl/context.hpp>

#include "fountainer/config.hpp"

namespace fountainer::security {

class TlsContext
{
public:
    explicit TlsContext(const TlsConfig& config);

    boost::asio::ssl::context& context();

    const TlsConfig& config() const;

private:
    TlsConfig config_;

    boost::asio::ssl::context context_;
};

}  // namespace fountainer::security
