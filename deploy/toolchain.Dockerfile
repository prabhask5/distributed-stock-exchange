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
      default-jdk-headless \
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

# QuickFIX/J, the FIX engine most clients of a venue are built on: the gateway is tested against
# a client made with it (spec 07). The jars and what they need to run, from Maven Central, each
# held to its checksum.
ARG QUICKFIXJ_VERSION=3.0.2
ARG MINA_VERSION=2.2.9
ARG SLF4J_VERSION=2.0.18
RUN mkdir -p /opt/quickfixj && cd /opt/quickfixj \
 && maven=https://repo1.maven.org/maven2 \
 && curl -fsSLO "${maven}/org/quickfixj/quickfixj-base/${QUICKFIXJ_VERSION}/quickfixj-base-${QUICKFIXJ_VERSION}.jar" \
 && curl -fsSLO "${maven}/org/quickfixj/quickfixj-core/${QUICKFIXJ_VERSION}/quickfixj-core-${QUICKFIXJ_VERSION}.jar" \
 && curl -fsSLO "${maven}/org/quickfixj/quickfixj-messages-fix44/${QUICKFIXJ_VERSION}/quickfixj-messages-fix44-${QUICKFIXJ_VERSION}.jar" \
 && curl -fsSLO "${maven}/org/apache/mina/mina-core/${MINA_VERSION}/mina-core-${MINA_VERSION}.jar" \
 && curl -fsSLO "${maven}/org/slf4j/slf4j-api/${SLF4J_VERSION}/slf4j-api-${SLF4J_VERSION}.jar" \
 && printf '%s  %s\n' \
      47ac4aa92410877c9660e8a1f3b04dc988ac3ba813ebc802eabb37e923fd6c3d "quickfixj-base-${QUICKFIXJ_VERSION}.jar" \
      0eda0b8470846eb088126013da20d574f5eef02ed8d04604ca276ad4e6b33008 "quickfixj-core-${QUICKFIXJ_VERSION}.jar" \
      b07529e6c3f70b2eea8ddabeae03688b093bc769a8bd7a202f1c5bbc9b6e6993 "quickfixj-messages-fix44-${QUICKFIXJ_VERSION}.jar" \
      09b4b5e416834e5281dd0dfccac1a10413d6f42c89f133b1c43641e34f33e840 "mina-core-${MINA_VERSION}.jar" \
      44508fd1576500688c790b190acdd16fec4f8c79a3e0b900afd70503cf055f55 "slf4j-api-${SLF4J_VERSION}.jar" \
    | sha256sum -c -
ENV DSE_QUICKFIXJ_DIR=/opt/quickfixj
RUN printf '#!/bin/sh\nexec java -jar /opt/fastddsgen/fastddsgen.jar "$@"\n' >/usr/local/bin/fastddsgen \
 && chmod +x /usr/local/bin/fastddsgen

COPY --from=node /usr/local/bin/node /usr/local/bin/node
COPY --from=node /usr/local/lib/node_modules /usr/local/lib/node_modules
RUN ln -s ../lib/node_modules/npm/bin/npm-cli.js /usr/local/bin/npm \
 && npm install -g "pnpm@${PNPM_VERSION}" \
 && rm -rf /root/.npm

# The browsers the web terminal is tested in (spec 14), with the system libraries they
# need: those of the Playwright that web/package.json names, which says which builds of
# Chromium, Firefox and WebKit it drives. `scripts/e2e.sh` refuses to run when the two
# versions differ.
ARG PLAYWRIGHT_VERSION=1.65.2
ENV PLAYWRIGHT_BROWSERS_PATH=/opt/playwright \
    DSE_PLAYWRIGHT_VERSION=${PLAYWRIGHT_VERSION}
RUN npm exec --yes -- "playwright@${PLAYWRIGHT_VERSION}" install --with-deps chromium firefox webkit \
 && chmod -R a+rX /opt/playwright \
 && rm -rf /root/.npm /var/lib/apt/lists/*
