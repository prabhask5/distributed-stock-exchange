# Running the exchange with Docker

Three ways, from the least to the most to set up. All of them build the images from this repository; nothing is pulled but the toolchain image the build happens in and Debian.

What works today is FIX 4.4 on port 9878 and the web API on port 8080: HTTP ([http-api.md](http-api.md)) and a WebSocket ([websocket-api.md](websocket-api.md)). The simulator's bots make a market in every symbol: in the single container unless `DSE_SIM=off`, and in `deploy/compose.yml`, where its gateway has `DSE_SIM=on`.

**Accounts from a browser or a script.** A guest is made with `POST /api/v1/auth/guest` and from then on is its session cookie; a FIX credential or an API token is made by that session (the README has the three `curl` lines). Nothing needs to be set for this on one gateway reached at its own address. Set these on the gateway when it applies:

| When | Set |
|---|---|
| The exchange is reached under a name its gateway is not sent (`Host` rewritten by a proxy), or pages on another origin are to use it | `DSE_ALLOWED_ORIGINS=https://exchange.example.com` (then only the origins named are taken) |
| More than one gateway, or sessions that outlive a restart | `DSE_SESSION_SECRET`, 32 characters or more, the same on each (without it a gateway makes one at start, and its sessions end with it) |
| Behind a reverse proxy | `DSE_TRUSTED_PROXIES`, the proxy's address: otherwise every visitor shares the limits of one address |

The session cookie is `Secure`: a browser sends it over HTTPS, and over plain HTTP to `localhost` only.

## One container: the whole exchange

The gateway's image holds all three programs and a small supervisor, `dse-all-in-one`, and by default runs them as an exchange of its own:

```bash
docker build -f fix-gateway/Dockerfile -t dse-fix-gateway .
docker run --rm -p 8080:8080 -p 9878:9878 dse-fix-gateway
```

- The three services talk to one another on the container's loopback only, in a DDS domain chosen at random at each start: two such containers on one host, or one beside a real deployment, do not find each other.
- The container is healthy when the gateway is ready, which is when the other two are up. If any of the three ends, the container ends, with a line that says which and how.
- `docker stop` logs FIX clients out with `gateway restarting` and stops the three within 15 seconds.
- State (the database and the journal) is in `/var/lib/dse`. Without a volume it is gone with the container; `-v dse:/var/lib/dse` keeps it.
- Every setting of [configuration.md](configuration.md) can be given with `-e`; it reaches the service it belongs to. `DSE_DOMAIN_ID`, `DSE_DISCOVERY`, `DSE_DISCOVERY_SERVER` and `DSE_DDS_INTERFACES` are the supervisor's to set and are overwritten.

## One host, a container each: Compose

```bash
docker compose -f deploy/compose.yml up --build
```

One data service, one matching engine that owns every market, one gateway, with FIX published on `localhost:9878`. The engine and the gateway find the data service by its service name (`DSE_DISCOVERY=data-service:11811`); the data service hosts the discovery server. The database and the journal are named volumes and outlive `docker compose down` (add `--volumes` to drop them).

The gateway's image is told `DSE_MODE=gateway` here: it is the gateway of this exchange, not an exchange of its own.

## The images, one by one

| Image | Dockerfile | Keeps in `/var/lib/dse` | Ports |
|---|---|---|---|
| data service | `data-service/Dockerfile` | the database | 11811/udp (discovery), 8081 (health, metrics) |
| matching engine | `matching-engine/Dockerfile` | the journal and snapshots | 8081 |
| gateway | `fix-gateway/Dockerfile` | nothing (as a gateway) | 8080 (web), 9878 (FIX), 8081 |

Each is built from the repository root (`docker build -f <Dockerfile> .`), runs as user 10001 with `tini` as its first process, and has the program's own `healthcheck` as its Docker health check. On any network where the containers can reach one another by name:

1. Start the data service. Give it a volume.
2. Start one engine for each set of markets (`DSE_MARKETS=main,growth`, or `all`), each with a volume of its own and `DSE_DISCOVERY=<data service>:11811`. A market has exactly one engine.
3. Start as many gateways as you like with `DSE_MODE=gateway` and the same `DSE_DISCOVERY`. Publish 8080 and 9878.

The order does not matter: each waits for what it needs. One data service and one engine write to their volumes, so they are stopped before their replacement starts (`stop-first` in a Swarm); a gateway keeps nothing and can be replaced while it runs: told to stop, it logs its clients out and lets go of their accounts, which the next gateway then has at once.

Port 8081 is for the host and for monitoring, not for the public: `/health` says `ok` when the service is ready, `/metrics` is Prometheus text.

## FIX over TLS

The gateway takes plain TCP unless it is given a certificate. Either put a TLS-terminating proxy that speaks raw TCP before it ([`deploy/traefik/dse-fix.yml`](../deploy/traefik/dse-fix.yml) is the configuration for Traefik), or let the gateway do it: see `DSE_FIX_TLS_CERT` in [configuration.md](configuration.md).
