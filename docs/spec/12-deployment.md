# 12 — Deployment

Each component is its own image, built from its Dockerfile in this repository, so any container host can run the exchange. Two shapes are supported, and nothing in the repository names a particular host:

- **One app per component** on a platform that builds from the repository (the public instance): each component deploys and rolls back alone, a push rebuilds only what it changed, and the gateway gets pull request previews. Swarm-style services give health-checked updates with automatic rollback.
- **`deploy/compose.yml`**, one service per component, for any host that runs a compose file, a plain server included.

## Images

- `deploy/toolchain.Dockerfile` builds the **toolchain image**: compiler, CMake, Ninja, `fastddsgen`, and every C++ dependency built from the vcpkg manifest. CI publishes it to GHCR as a public package tagged with the hash of its inputs, and pins its digest in `deploy/toolchain.ref`. When a pull request changes `vcpkg.json` or the toolchain Dockerfile, CI builds and pushes the new toolchain and commits the new digest to the pull request, which runs CI again with it (and rebuilds a preview with it). `deploy/toolchain.sh` builds it locally for anyone without network access to GHCR.
  - **Contents:** Debian trixie; clang 19 with libstdc++ 14, lld, clang-tidy, clang-format; CMake, Ninja, ccache, cmake-format, shellcheck, Python 3; `fastddsgen` 4.3.1 (built from source at a pinned commit, with a Java runtime to run it; it is the generator Fast DDS 3.6.3 is released with); Node (`.node-version`) and pnpm (`packageManager` in `web/package.json`); vcpkg at the manifest's baseline with the dependencies installed for the `x64-linux-release` or `arm64-linux-release` triplet (release-only static libraries, compiled with the same clang). The image sets `DSE_VCPKG_INSTALLED_DIR`, which makes `CMakeLists.txt` use those instead of installing from the manifest.
  - **Inputs and tag:** the Dockerfile (which pins the `fastddsgen` commit), `vcpkg.json`, `vcpkg-configuration.json` and the overlay ports it names (`deploy/vcpkg-ports/`), the Node version and the pnpm version. `deploy/toolchain.sh --print-hash` hashes them; the image is `ghcr.io/<owner>/dse-toolchain:<hash>`, a manifest list for `linux/amd64` and `linux/arm64` (each built on a native runner).
  - **Pin:** `deploy/toolchain.ref` holds one line, `ghcr.io/<owner>/dse-toolchain:<hash>@sha256:<digest>`. The `toolchain-pin` suite fails when its hash is not the hash of the current inputs.
  - **Workflow** (`toolchain.yml`, called first by every CI run): if the image for the current hash is not published it builds and pushes it, then writes the pin; if the pin changed it commits it to the branch and starts CI on the new commit (a push made with the workflow token starts no workflow by itself), which replaces the run in progress. A pull request from a fork or from Dependabot has a read-only token and cannot publish: the owner starts the CI workflow by hand on that branch.
  - **Locally:** `standards run <suite>` uses the pinned image, and pulls it if it is not there.
- `fix-gateway/Dockerfile`, `matching-engine/Dockerfile`, `data-service/Dockerfile` (build context: repository root) start `FROM` the pinned toolchain, build with the `release` preset (BuildKit cache mounts for ccache), and copy the result into a `debian:trixie-slim` runtime (pinned by digest) with `tini`, a non-root user (uid and gid 10001), and nothing else. The binary's `healthcheck` subcommand is the Docker health check, so no `curl`. A Dockerfile cannot read a file for its `FROM`, so each carries the pin as the default of its `TOOLCHAIN` argument; `scripts/pin-images.sh` writes it from `deploy/toolchain.ref`, the toolchain workflow runs that when it commits a new pin, and the `hygiene` suite fails when a Dockerfile and the file differ. The binaries keep their symbols. The images of the data service and the gateway carry the seed in `/usr/share/dse/seed`.
- The **gateway image also contains the engine and data-service binaries** and `dse-all-in-one` (`deploy/all-in-one/`), a small supervisor that is the image's entry point. With `DSE_MODE=all-in-one`, **which is the image's default**, it starts the three with a private DDS domain (a domain id chosen at random from 1 to 200, the data service's discovery server on a free loopback port, `DSE_DDS_INTERFACES=127.0.0.1`), gives the data service and the engine a directory each under `DSE_DATA_DIR` and a health port each on loopback, leaves the gateway's health where the container's health check looks, and passes everything else of its environment on. When any of the three ends it stops the other two and exits with a failure, saying which ended and how; told to stop, it stops them (15 s, then they are killed) and exits 0 if each did. With `DSE_MODE=gateway` it replaces itself with the gateway: that is what the gateway service of a deployment sets. Any other value is an error. This is how previews run, and it lets anyone try the whole exchange with one `docker run`. The default is all-in-one because spec 12 promises that `docker run` of the image is an exchange; a deployment that forgets `DSE_MODE=gateway` gets a gateway that sees none of its engines' markets but its own private ones, which the supervisor's first log line (`domain …, discovery on 127.0.0.1:…`) shows.
- **A release has images** for `linux/amd64` and `linux/arm64` on GHCR (`dse-fix-gateway`, `dse-matching-engine`, `dse-data-service`, each as its version and as `latest`), with build attestations, for self-hosters who do not build from source. The shared pipeline makes the release, from its button or from a pushed tag, once every suite has passed; `images.yml` follows it and builds what the tag names (`--build-arg VERSION`, which is what the programs then say they are; a build from source says `<version>+source`). `deploy/compose.yml` is a file of the release and runs those images: with it alone, `docker compose up` pulls them; from a clone, `--build` builds them.

## One app per component

Written step by step in `docs/deploy-docker.md`. For all three: built from the repository, branch `main`, the component's Dockerfile with context `.`, **automatic deploys on**, **watch paths** as below, one replica, the health check that is in the images (the `healthcheck` subcommand), rollback on a failed update, **a stop grace period of 15 s for the gateway** (Docker's default of 10 s is less than its drain may take), `DSE_MODE=gateway` on the gateway, and rollback to an earlier image where the host keeps them in a registry.

| App | Watch paths | Volume | Update order | Domain |
|---|---|---|---|---|
| data service | `data-service/**`, `common/**`, `idl/**`, `deploy/seed/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` | `/var/lib/dse` (database) | `stop-first` (one SQLite writer) | none |
| matching engine | `matching-engine/**`, `common/**`, `idl/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` | `/var/lib/dse` (journal) | `stop-first` (one journal writer) | none |
| fix gateway | `fix-gateway/**`, `web/**`, `common/**`, `idl/**`, `deploy/all-in-one/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` | none | `start-first` (stateless; drains, below) | `exchange.example.com` → port 8080 |

- The engine and data service find each other and the gateway through `DSE_DISCOVERY=<data service's service name>:11811`, its name on the host's internal network.
- **More of each:** gateways are replicas of one app; an engine for each group of markets, and each copy of the data service (spec 06), are apps of their own, because each has a volume of its own. With copies `DSE_DISCOVERY` lists all of them, on every app.
- **Gateway drain:** on `SIGTERM` the gateway stops accepting sessions, sends WebSocket clients a `reconnect` message and FIX clients a `Logout` with `gateway restarting`, releases its leases, and exits within 10 s. Each gateway process picks a random instance id at start, so an old and a new instance overlapping during a `start-first` update never receive each other's execution reports; reports missed during a handover are reconciled from the data service when the account is loaded. In detail, for FIX: the listening socket is closed at once (the address is free for the gateway that takes its place, and a client that connects is refused by the system); `/health` answers `503 degraded: draining`; a client that has not logged on yet is closed; a session ends as at any logout the gateway begins, when the client has answered the `Logout` or has had QuickFIX's two seconds to, and with it go the cancel of the account's orders if its credential asks for cancel on disconnect and the release of the account's lease, so the next gateway has the account at once and not when the lease would have run out. The gateway is gone 0.2 s after the last client, and after 8 s whoever is left.
- **Rollback safety for stateful components:** database migrations are additive and journal-format changes stay readable by the previous release (specs 04, 06), tested by the compatibility job, so rolling back one component never needs the others or a data restore.


## The compose file

`deploy/compose.yml` runs one of each component, `restart: unless-stopped`, for any host that takes a compose file.

| Service | Volume at `/var/lib/dse` | Published | Settings and secrets |
|---|---|---|---|
| `data-service` | `database` | nothing | `deploy/data-service.env` (optional) |
| `matching-engine` | `journal` | nothing | `deploy/matching-engine.env` (optional) |
| `fix-gateway` | none | `PUBLISH_HTTP` (8080), `PUBLISH_FIX` (9878) | `deploy/fix-gateway.env` (optional) |

- `DSE_DISCOVERY=data-service:11811` and `DSE_MODE=gateway` are set in the file; the `*.env` files are never committed.
- A deploy is `docker compose -f deploy/compose.yml up -d --build`; one component alone by naming it. Compose stops a container before starting its replacement, which the data service and engine need; the gateway's clients are logged out and log on again (15 s grace period). The one-app-per-component shape replaces the gateway with no gap.

## Preview deployments

- Enabled **on the gateway app only**, with a label filter (`preview`) because the repository is public and anyone could otherwise trigger builds on the server; the owner adds the label to pull requests that should get one. Limit 3.
- Preview environment: `DSE_MODE=all-in-one`, `DSE_SEED=reset`, `DSE_JOURNAL_SYNC=none`, `DSE_SIM=on`, no GitHub OAuth (GitHub OAuth apps accept one callback host, so previews offer guest accounts only), `DSE_ALLOWED_ORIGINS` set to the preview's own address (the host's variable for it).
- A preview therefore runs all three components built from the pull request, fully isolated from production, at a wildcard domain (`*.preview.example.com`).
- **What differs between hosts**, to look at on the one in use: whether watch paths gate preview builds (if they do, a pull request touching only the engine gets no preview; the remedy is to widen the gateway's watch paths to all source directories and accept that engine-only merges also redeploy the gateway), how environment variables for previews alone are set, and whether deployments are reported to GitHub's Deployments page or only commented on the pull request.

## FIX over TLS

FIX is raw TCP, so it cannot go through an HTTP proxy or Cloudflare's free proxy. The gateway's FIX port is published through Traefik as a **TCP router**: a dynamic configuration file for Traefik's file provider with `HostSNI(fix.exchange.example.com)` on the `websecure` entrypoint, TLS from the existing certificate resolver, forwarding to the gateway service on port 9878 (Traefik attached to the compose project's network). The DNS record for the FIX host must be DNS-only (not proxied). This shares port 443, so no extra port forward is needed. `deploy/traefik/dse-fix.yml` is the template (`tests/deploy/traefik-test.sh` runs it in Traefik 3.6 before the gateway's image, with a certificate of the test's in place of the resolver: a FIX logon over TLS with the name in the handshake is answered by the gateway, and one with another name is not); `docs/deploy-docker.md` explains it, including that clients must send SNI (QuickFIX/J does with `SocketUseSSL=Y`; `stunnel` for clients that cannot).

## Local and self-hosted

- `docker run -p 8080:8080 -p 9878:9878 ghcr.io/prabhask5/dse-fix-gateway` — the all-in-one exchange.
- `deploy/compose.yml` — the deployment above (`tests/deploy/compose-test.sh` brings it up, logs on over FIX, and restarts the data service on its volume).
- `deploy/compose.topology.yml` — three gateways behind one address (HAProxy, `deploy/haproxy.cfg`), three engines with a market each and two data services on one host, as a demonstration of configuration. `tests/deploy/topology-test.sh` brings it up, asks each gateway what it knows of, and has eight people trade through the one address while a gateway is killed, another is stopped, more are added, and the data service that leads is killed.
- A Swarm and plain Docker hosts are documented in `docs/deploy-docker.md`.

## Monitoring

`GET /api/v1/status` on the public domain for an uptime monitor; `/metrics` on each component's internal health port for Prometheus.

## Owner steps (once)

1. GitHub: give the host access to the repository (if not already); create a GitHub OAuth app for the production domain; a GHCR token with `write:packages` if the host keeps images in a registry for rollbacks.
2. DNS: `exchange` (proxied or not), `fix.exchange` (DNS-only), `*.preview` (DNS-only, wildcard) pointing at the server.
3. The host: create the three apps per `docs/deploy-docker.md`; enable rollbacks; add the Traefik TCP file; set secrets (`DSE_SESSION_SECRET`, `DSE_GITHUB_CLIENT_ID`/`SECRET`, optional `DSE_TURNSTILE_SECRET`).
4. Repository: label `preview`; ruleset requiring `required` (spec 16).

## After a deployment changes (owner)

What only the host itself shows, looked at once when it is set up: a push to `main` deploys only the components whose watch paths changed; a labelled pull request gets a working preview; each component rolls back to its earlier image.

## Acceptance criteria

- [x] The `image.toml` beside each Dockerfile has CI build the three images and check sizes (spec 11), non-root user, health check, and that the runtime images contain no compiler or package manager caches. The sizes are `max-mb` there (measured 53, 37 and 37 MB compressed).
- [x] The all-in-one image is an exchange by `docker run` alone. In every CI run: its `image.toml` starts the image, waits for it to be healthy, reads its public status and loads the terminal from it; `tests/deploy/test_all_in_one.py` trades through the supervisor as a process, and `tests/e2e/real.spec.ts` does so in a browser. Before 1.0.0 a clone of the repository was built and run as the README says and walked through in five browsers (Chromium, Firefox and WebKit at a desk, Chromium and WebKit as phones): the first visit, every kind of order, the portfolio, a key, the side pages, and each service killed and started again; 93 steps, nothing wrong.
- [x] Swarm test in CI (single-node `docker swarm init`): deploy the three services as a Swarm would run them (overlay network, service names, volumes), run the end-to-end scenario, perform a failing update and observe automatic rollback, perform a `start-first` gateway update under load without a lost acknowledged order. `tests/deploy/swarm-test.sh` in the `deploy` suite: the three images as services on an attachable overlay network, the database and the journal on volumes, the seed as a Swarm config; a FIX logon answered through the gateway's service name; an update of the gateway to a mode it does not have ends as `rollback_completed` with the old settings back and the old task still serving; then the gateway is replaced (`--force`, `start-first`, 15 s to stop) while a client places an order every 0.2 s: it is logged out with `gateway restarting`, logs on to the new task, and every order ever acknowledged to it (104 in the run this was written from) is open in the data service's record.
