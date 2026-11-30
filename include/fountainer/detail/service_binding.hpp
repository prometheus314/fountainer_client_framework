// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// The two function types through which the client binds its services to
// session and IO thread; the services only carry them as aliases.
#pragma once

#include <functional>

#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/result.hpp>

namespace fountainer::detail {

// Bridge to the session: submit a request (runs on the IO thread).
using SubmitFn =
    std::function<void(protocol::RequestSpec, protocol::ResponseHandler)>;

// Synchronous wrappers: hands the work to the IO thread; returns an error
// when called from the IO thread itself (deadlock guard in the client).
using BlockingRunner = std::function<Status(std::function<void()>)>;

}  // namespace fountainer::detail
