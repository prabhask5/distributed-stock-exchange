# syntax=docker/dockerfile:1
# The toolchain image: compiler, build tools, Node and every C++ dependency of
# vcpkg.json. Built by scripts/build-toolchain.sh, which supplies the arguments.
ARG NODE_VERSION
FROM node:${NODE_VERSION}-trixie-slim AS node

FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0
ARG TARGETARCH
ARG VCPKG_COMMIT
ARG PNPM_VERSION
ARG LLVM_VERSION=19

RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      ca-certificates curl git zip unzip tar pkg-config make \
      cmake ninja-build ccache cmake-format shellcheck python3 \
      clang-${LLVM_VERSION} clang-tidy-${LLVM_VERSION} clang-format-${LLVM_VERSION} \
      lld-${LLVM_VERSION} llvm-${LLVM_VERSION} libclang-rt-${LLVM_VERSION}-dev \
      libstdc++-14-dev libc6-dev \
 && rm -rf /var/lib/apt/lists/* \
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

COPY vcpkg.json /opt/dse/manifest/vcpkg.json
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

COPY --from=node /usr/local/bin/node /usr/local/bin/node
COPY --from=node /usr/local/lib/node_modules /usr/local/lib/node_modules
RUN ln -s ../lib/node_modules/npm/bin/npm-cli.js /usr/local/bin/npm \
 && npm install -g "pnpm@${PNPM_VERSION}" \
 && rm -rf /root/.npm
