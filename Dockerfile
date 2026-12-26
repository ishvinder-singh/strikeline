# Tools to build and test on Linux, the same as in continuous integration:
#   docker build -t strikeline-dev .
#   docker run --rm -v "$PWD:/source:ro" strikeline-dev scripts/ci.sh g++-14 release
FROM ubuntu:24.04
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    ca-certificates clang-18 clang-format-18 clang-tidy-18 cmake curl ethtool g++-14 git iproute2 \
    iputils-ping libbpf-dev libclang-rt-18-dev libgl-dev libx11-dev libxcursor-dev libxdp-dev libxi-dev \
    libxinerama-dev libxrandr-dev linux-libc-dev ninja-build python3 strace \
    && rm -rf /var/lib/apt/lists/*
# GoogleTest's build also looks for a C compiler.
ENV CC=gcc-14
WORKDIR /source
