# The data service's image (§ Deployment). Built from the repository root:
#
#   docker build -f data-service/Dockerfile .
#
# The toolchain is the image deploy/toolchain.ref pins; deploy/toolchain.sh --pin keeps the
# line below the same as that file, and CI fails when they differ.
ARG TOOLCHAIN=ghcr.io/prabhask5/dse-toolchain:02594151781e9ffa@sha256:ebbcf6f238665b669ec0bf48bf31e1c55a021d71de18ad0ce78750dc1d9f8330
FROM ${TOOLCHAIN} AS build
WORKDIR /src
COPY . .
# The release it is, for `version` and the metrics; empty for a build from source.
ARG VERSION=
RUN --mount=type=cache,target=/root/.cache/ccache,sharing=locked \
    cmake --preset release -DDSE_VERSION="${VERSION}" \
 && cmake --build --preset release --target dse-data-service \
 && mkdir /out \
 && cp build/release/data-service/dse-data-service /out/

# What runs: Debian with tini and the program, as a user that is not root. No compiler, no
# package lists, no shell scripts of ours.
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0
RUN apt-get update \
 && apt-get install -y --no-install-recommends tini \
 && rm -rf /var/lib/apt/lists/* /var/cache/apt /var/log/apt /var/log/dpkg.log \
 && groupadd --gid 10001 dse \
 && useradd --uid 10001 --gid 10001 --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin dse \
 && install -d -o dse -g dse /var/lib/dse
COPY --from=build /out/dse-data-service /usr/local/bin/
COPY deploy/seed /usr/share/dse/seed
USER 10001:10001
# The database.
VOLUME /var/lib/dse
# Health and metrics; the discovery server the others find one another through.
EXPOSE 8081 11811/udp
HEALTHCHECK --interval=5s --timeout=3s --start-period=60s --retries=3 CMD ["dse-data-service", "healthcheck"]
ENTRYPOINT ["tini", "--", "dse-data-service"]
