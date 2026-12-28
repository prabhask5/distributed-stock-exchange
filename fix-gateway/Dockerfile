# The gateway's image, which is also the whole exchange in one container (§ Deployment). Built from the repository root:
#
#   docker build -f fix-gateway/Dockerfile .
#
# The toolchain is the image deploy/toolchain.ref pins; deploy/toolchain.sh --pin keeps the
# line below the same as that file, and CI fails when they differ.
ARG TOOLCHAIN=ghcr.io/prabhask5/dse-toolchain:61d243c25b90cf19@sha256:4664005c329842b90e1f085fd9e7d30e6cc28bb67652bb3d55c1dd97c3f3c721
FROM ${TOOLCHAIN} AS build
WORKDIR /src
COPY . .
# The release it is, for `version` and the metrics; empty for a build from source.
ARG VERSION=
RUN --mount=type=cache,target=/root/.cache/ccache,sharing=locked \
    cmake --preset release -DDSE_VERSION="${VERSION}" \
 && cmake --build --preset release --target dse-fix-gateway dse-matching-engine dse-data-service dse-all-in-one \
 && mkdir /out \
 && cp build/release/fix-gateway/dse-fix-gateway build/release/matching-engine/dse-matching-engine build/release/data-service/dse-data-service build/release/deploy/all-in-one/dse-all-in-one /out/
# The web terminal: static files, each text file with its Brotli and gzip variants beside it.
RUN --mount=type=cache,target=/root/.local/share/pnpm/store,sharing=locked \
    pnpm -C web install --frozen-lockfile \
 && pnpm -C web build

# What runs: Debian with tini and the program, as a user that is not root. No compiler, no
# package lists, no shell scripts of ours.
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates tini \
 && rm -rf /var/lib/apt/lists/* /var/cache/apt /var/log/apt /var/log/dpkg.log \
 && groupadd --gid 10001 dse \
 && useradd --uid 10001 --gid 10001 --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin dse \
 && install -d -o dse -g dse /var/lib/dse
COPY --from=build /out/ /usr/local/bin/
COPY deploy/seed /usr/share/dse/seed
COPY --from=build /src/web/app/dist /usr/share/dse/web
USER 10001:10001
# `all-in-one` (the default: `docker run` of this image is an exchange, and so is a preview)
# runs the three services with a DDS domain of their own on loopback; `gateway` is the
# gateway alone, which is what the gateway application of a deployment sets.
ENV DSE_MODE=all-in-one
# Only all-in-one keeps anything: the other two services' state.
VOLUME /var/lib/dse
# The web terminal and API; FIX; health and metrics.
EXPOSE 8080 9878 8081
HEALTHCHECK --interval=5s --timeout=3s --start-period=60s --retries=3 CMD ["dse-fix-gateway", "healthcheck"]
ENTRYPOINT ["tini", "--", "dse-all-in-one"]
