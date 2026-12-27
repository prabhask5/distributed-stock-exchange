# The matching engine's image (§ Deployment). Built from the repository root:
#
#   docker build -f matching-engine/Dockerfile .
#
# The toolchain is the image deploy/toolchain.ref pins; deploy/toolchain.sh --pin keeps the
# line below the same as that file, and CI fails when they differ.
ARG TOOLCHAIN=ghcr.io/prabhask5/dse-toolchain:5205b338d343015d@sha256:cc48b16cbb3e19ad6315cd6aa14fced2038ad8b07914dba61180a12391fb6ec3
FROM ${TOOLCHAIN} AS build
WORKDIR /src
# Laid out by a profile of the matching path (§ Performance): scripts/pgo.sh runs the engine's
# benchmark in a build that counts, and the image's build uses the counts.
COPY . .
# The release it is, for `version` and the metrics; empty for a build from source.
ARG VERSION=
RUN --mount=type=cache,target=/root/.cache/ccache,sharing=locked \
    scripts/pgo.sh \
 && cmake --preset release-pgo -DDSE_VERSION="${VERSION}" \
 && cmake --build --preset release-pgo --target dse-matching-engine \
 && mkdir /out \
 && cp build/release-pgo/matching-engine/dse-matching-engine /out/

# What runs: Debian with tini and the program, as a user that is not root. No compiler, no
# package lists, no shell scripts of ours.
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0
RUN apt-get update \
 && apt-get install -y --no-install-recommends tini \
 && rm -rf /var/lib/apt/lists/* /var/cache/apt /var/log/apt /var/log/dpkg.log \
 && groupadd --gid 10001 dse \
 && useradd --uid 10001 --gid 10001 --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin dse \
 && install -d -o dse -g dse /var/lib/dse
COPY --from=build /out/dse-matching-engine /usr/local/bin/
USER 10001:10001
# The journal and the snapshots.
VOLUME /var/lib/dse
EXPOSE 8081
HEALTHCHECK --interval=5s --timeout=3s --start-period=60s --retries=3 CMD ["dse-matching-engine", "healthcheck"]
ENTRYPOINT ["tini", "--", "dse-matching-engine"]
