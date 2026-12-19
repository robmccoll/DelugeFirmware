# Minimal container for building the Synthstrom Deluge Desktop WASM port.
#
# Build the image (from repo root):
#   docker build -t deluge-wasm-builder -f desktop/wasm/Dockerfile .
#
# Run an interactive shell with the repo mounted at /workspace:
#   docker run --rm -it -v "$PWD:/workspace" -w /workspace deluge-wasm-builder
#
# Note: The WASM compile/link also expects CMake-generated headers under
# build/src/deluge/ (version.h, version.cpp.gen, firmware_version.h) and
# fetched headers under build/_deps/{argon-src,etl-src}/include. Those are
# produced by configuring the desktop build once with CMake, or pre-staged
# in the mounted workspace.

FROM debian:bookworm-slim AS builder

ARG EMSDK_VERSION=7.0.5
ARG SIMDE_REF=master

ENV DEBIAN_FRONTEND=noninteractive \
    EMSDK=/opt/emsdk \
    SIMDE_DIR=/opt/simde \
    PATH="/opt/emsdk:/opt/emsdk/upstream/emscripten:/usr/local/bin:/usr/bin:/bin"

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates \
        cmake \
        git \
        ninja-build \
        python3 \
        xz-utils \
    && rm -rf /var/lib/apt/lists/*

# Install pinned Emscripten SDK (C++23 libc++ required by DelugeFirmware)
RUN git clone --depth 1 https://github.com/emscripten-core/emsdk.git "${EMSDK}" \
    && "${EMSDK}/emsdk" install "${EMSDK_VERSION}" \
    && "${EMSDK}/emsdk" activate "${EMSDK_VERSION}" \
    && rm -rf "${EMSDK}/downloads" "${EMSDK}/.git"

# Pre-install SIMDe headers (used via -I${SIMDE_DIR}/simde)
RUN git clone --depth 1 --branch "${SIMDE_REF}" https://github.com/simd-everywhere/simde.git "${SIMDE_DIR}" \
    && rm -rf "${SIMDE_DIR}/.git"

# Pre-warm em++ / libc++ / system libraries into cache at image build time
RUN echo '#include <vector>' | em++ -std=c++23 -fno-rtti -x c++ -c - -o /tmp/warm.o \
    && rm -f /tmp/warm.o

WORKDIR /workspace

CMD ["/bin/bash", "-c", "source /opt/emsdk/emsdk_env.sh >/dev/null 2>&1 && exec bash"]
