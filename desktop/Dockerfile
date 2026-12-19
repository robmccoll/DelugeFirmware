# Minimal container for building and testing the Synthstrom Deluge desktop-headless (-m32) port.
#
# Build the image (from repo root):
#   docker build -t deluge-desktop-builder -f desktop/Dockerfile .
#
# Run an interactive shell with the repo mounted at /workspace:
#   docker run --rm -it -v "$PWD:/workspace" -w /workspace deluge-desktop-builder
#
# Example configure/build inside the container:
#   cmake -S desktop -B build-desktop -G Ninja \
#     -DCMAKE_CXX_COMPILER=clang++-19 \
#     -DSIMDE_INCLUDE_DIR=/opt/simde/simde
#   cmake --build build-desktop

FROM ubuntu:24.04 AS builder

ARG SIMDE_REF=master

ENV DEBIAN_FRONTEND=noninteractive \
    SIMDE_DIR=/opt/simde

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates \
        clang-19 \
        cmake \
        g++-multilib \
        git \
        libc++-19-dev \
        libc++abi-19-dev \
        libclang-rt-19-dev \
        lib32stdc++-14-dev \
        ninja-build \
        python3 \
    && rm -rf /var/lib/apt/lists/*

# Pre-install SIMDe headers (pass -DSIMDE_INCLUDE_DIR=/opt/simde/simde to CMake)
RUN git clone --depth 1 --branch "${SIMDE_REF}" https://github.com/simd-everywhere/simde.git "${SIMDE_DIR}" \
    && rm -rf "${SIMDE_DIR}/.git"

WORKDIR /workspace

CMD ["/bin/bash"]
