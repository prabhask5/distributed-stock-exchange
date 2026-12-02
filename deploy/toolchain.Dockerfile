# syntax=docker/dockerfile:1
# The toolchain image: compiler, build tools, Node and every C++ dependency of
# vcpkg.json. Built by scripts/build-toolchain.sh, which supplies the arguments.
ARG NODE_VERSION
FROM node:${NODE_VERSION}-trixie-slim AS node

# fastddsgen is distributed as source only. v4.3.0 is the generator that
# Fast DDS 3.6.2 (the version at the vcpkg baseline) is released with.
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0 AS fastddsgen
ARG FASTDDSGEN_COMMIT=cc0072b8849b35c67bd7e187990efad58e2871ae
RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      ca-certificates git default-jdk-headless \
 && rm -rf /var/lib/apt/lists/*
RUN git init -q /fastddsgen \
 && cd /fastddsgen \
 && git fetch -q --depth 1 https://github.com/eProsima/Fast-DDS-Gen "${FASTDDSGEN_COMMIT}" \
 && git checkout -q FETCH_HEAD \
 && git submodule update -q --init --depth 1 \
 && ./gradlew --no-daemon assemble

FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0
ARG TARGETARCH
ARG VCPKG_COMMIT
ARG PNPM_VERSION
ARG LLVM_VERSION=19
# The FIX client the conformance tests are written with (spec 15); Debian has no package of it.
ARG SIMPLEFIX_VERSION=1.0.17

RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      ca-certificates curl git zip unzip tar pkg-config make \
      autoconf autoconf-archive automake libtool \
      cmake ninja-build ccache cmake-format shellcheck python3 python3-pytest python3-pip perl \
      default-jre-headless \
      clang-${LLVM_VERSION} clang-tidy-${LLVM_VERSION} clang-format-${LLVM_VERSION} \
      lld-${LLVM_VERSION} llvm-${LLVM_VERSION} libclang-rt-${LLVM_VERSION}-dev \
      libstdc++-14-dev libc6-dev \
 && rm -rf /var/lib/apt/lists/* \
 && python3 -m pip install --no-cache-dir --break-system-packages simplefix==${SIMPLEFIX_VERSION} \
 && for tool in clang clang++ clang-tidy clang-format run-clang-tidy ld.lld llvm-symbolizer llvm-cov llvm-profdata llvm-ar llvm-ranlib; do \
      ln -s "/usr/bin/${tool}-${LLVM_VERSION}" "/usr/local/bin/${tool}"; \
    done \
 && git config --system --add safe.directory '*'

ENV CC=clang \
    CXX=clang++ \
    VCPKG_ROOT=/opt/vcpkg \
    VCPKG_FORCE_SYSTEM_BINARIES=1 \
    VCPKG_DISABLE_METRICS=1 \
    DSE_VCPKG_INSTALLED_DIR=/opt/dse/vcpkg_installed \
    DSE_TOOLCHAIN=1

RUN git init -q "${VCPKG_ROOT}" \
 && cd "${VCPKG_ROOT}" \
 && git fetch -q --depth 1 https://github.com/microsoft/vcpkg "${VCPKG_COMMIT}" \
 && git checkout -q FETCH_HEAD \
 && ./bootstrap-vcpkg.sh -disableMetrics

COPY vcpkg.json vcpkg-configuration.json /opt/dse/manifest/
COPY deploy/vcpkg-ports /opt/dse/manifest/deploy/vcpkg-ports
RUN case "${TARGETARCH}" in \
      amd64) triplet=x64-linux-release ;; \
      arm64) triplet=arm64-linux-release ;; \
      *) echo "unsupported architecture: ${TARGETARCH}" >&2; exit 1 ;; \
    esac \
 && "${VCPKG_ROOT}/vcpkg" install \
      --x-manifest-root=/opt/dse/manifest \
      --x-install-root="${DSE_VCPKG_INSTALLED_DIR}" \
      --triplet "${triplet}" --host-triplet "${triplet}" \
      --clean-after-build \
 && rm -rf "${VCPKG_ROOT}/downloads" "${VCPKG_ROOT}/buildtrees" "${VCPKG_ROOT}/packages" /root/.cache

COPY --from=fastddsgen /fastddsgen/share/fastddsgen/java/fastddsgen.jar /opt/fastddsgen/fastddsgen.jar
RUN printf '#!/bin/sh\nexec java -jar /opt/fastddsgen/fastddsgen.jar "$@"\n' >/usr/local/bin/fastddsgen \
 && chmod +x /usr/local/bin/fastddsgen

COPY --from=node /usr/local/bin/node /usr/local/bin/node
COPY --from=node /usr/local/lib/node_modules /usr/local/lib/node_modules
RUN ln -s ../lib/node_modules/npm/bin/npm-cli.js /usr/local/bin/npm \
 && npm install -g "pnpm@${PNPM_VERSION}" \
 && rm -rf /root/.npm
