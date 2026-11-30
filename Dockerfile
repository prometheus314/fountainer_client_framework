# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Toolchain- und Laufzeit-Image fuer den fountainer_client.
# Quellcode, Zertifikate und Build-Verzeichnis kommen per Volume herein
# (siehe docker-compose.yml) — das Image enthaelt bewusst keinen Code.
FROM debian:trixie-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        g++ \
        cmake \
        make \
        libboost-dev \
        libboost-system-dev \
        libssl-dev \
        nlohmann-json3-dev \
        catch2 \
        libcatch2-dev \
        openssl \
        python3 \
        python3-websockets \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
