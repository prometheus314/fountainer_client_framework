// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
#include "fountainer/security/tls_context.hpp"

#include <stdexcept>

#include <boost/system/system_error.hpp>

#include <openssl/ssl.h>

#include "fountainer/logging/logger.hpp"

namespace fountainer::security {

namespace ssl = boost::asio::ssl;

TlsContext::TlsContext(const TlsConfig& config)
    : config_(config)
    , context_(ssl::context::tls_client)
{
    try {
        // TLS >= 1.2
        context_.set_options(ssl::context::default_workarounds |
                             ssl::context::no_sslv2 |
                             ssl::context::no_sslv3 |
                             ssl::context::no_tlsv1 |
                             ssl::context::no_tlsv1_1);

        // Keine interaktive Passphrase-Abfrage: verschluesselte Keys werden
        // bewusst nicht unterstuetzt und schlagen sauber fehl.
        context_.set_password_callback(
            [](std::size_t, ssl::context::password_purpose) {
                return std::string();
            });

        if (config_.verify_peer) {
            context_.set_verify_mode(ssl::verify_peer);
            context_.load_verify_file(config_.ca_file);
            log::info("TLS", "root CA loaded: " + config_.ca_file);
        } else {
            context_.set_verify_mode(ssl::verify_none);
            log::warn("TLS", "peer verification is DISABLED");
        }

        if (config_.use_mtls) {
            context_.use_certificate_chain_file(config_.client_cert_file);
            context_.use_private_key_file(config_.client_key_file,
                                          ssl::context::pem);

            if (SSL_CTX_check_private_key(context_.native_handle()) != 1) {
                throw std::runtime_error(
                    "tls.client_key_file does not match "
                    "tls.client_cert_file");
            }

            log::info("TLS", "client certificate loaded: " +
                                 config_.client_cert_file);
        }
    } catch (const boost::system::system_error& e) {
        throw std::runtime_error(std::string("TLS context setup failed: ") +
                                 e.what());
    }
}

ssl::context& TlsContext::context()
{
    return context_;
}

const TlsConfig& TlsContext::config() const
{
    return config_;
}

}  // namespace fountainer::security
