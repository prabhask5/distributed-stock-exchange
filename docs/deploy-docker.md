# Running your own exchange

Every way to run it, from one command to a public exchange in many parts. All of them use the same three images, made with every release for `amd64` and `arm64`.

| You want | Go to |
|---|---|
| To look at it, on your own computer | [One container](#one-container) |
| To keep one, on a computer or a server | [Compose](#compose) |
| Others to play on it, at your own address | [A public exchange, step by step](#a-public-exchange-step-by-step) |
| Your own companies, or New York's hours | [Your own companies and hours](#your-own-companies-and-hours) |
| It on a platform that builds from a repository | [One app for each service](#on-a-platform-one-app-for-each-service) |
| More of it, for speed or for safety | [Gateways](#more-gateways), [data services](#more-data-services), [engines](#more-engines-and-a-lost-volume) |

**What it needs:** Docker with Compose 2.24 or newer, about half a processor and 500 MB of memory with its simulated traders, and 10 GB of disk.

Port 8080 has the website, the [HTTP API](http-api.md) and the [WebSocket](websocket-api.md); port 9878 has [FIX 4.4](fix-api.md). [Configuration](configuration.md) lists every setting, and [Running it safely](security.md) is worth the ten minutes before it faces the internet.

## One container

```bash
docker run --rm -p 8080:8080 -p 9878:9878 ghcr.io/prabhask5/dse-fix-gateway
```

Open <http://localhost:8080>. The gateway's image holds all three services and a small supervisor, `dse-all-in-one`, which runs them as an exchange of its own.

- What it knows (accounts, prices, orders) is in `/var/lib/dse`, and gone with the container. `-v dse:/var/lib/dse` keeps it.
- Every setting can be given with `-e` and reaches the service it belongs to. `DSE_DOMAIN_ID`, `DSE_DISCOVERY`, `DSE_DISCOVERY_SERVER` and `DSE_DDS_INTERFACES` are the supervisor's own.
- Two such containers on one host do not find each other: the services in each talk on its loopback only.
- `docker stop` logs FIX clients out and stops the three within 15 seconds. If one of the three ends by itself, the container ends, and says which and how.

## Compose

A container for each service, and what they know in volumes that outlive them:

```bash
mkdir dse && cd dse
curl -fLO https://raw.githubusercontent.com/prabhask5/distributed-stock-exchange/main/deploy/compose.yml
docker compose up -d
```

`docker compose ps` says `healthy` for all three after a few seconds. `docker compose down` stops them and keeps the volumes; with `--volumes` it forgets everything.

**Settings go into one file, `.env`, beside `compose.yml`**, a line each (`DSE_SIM_RATE=50`); `docker compose up -d` puts them to work. `compose.yml` itself never has to be changed. Every service is given the whole file and takes what is its own. Beside the settings of [Configuration](configuration.md) it can have:

| In `.env` | |
|---|---|
| `PUBLISH_HTTP`, `PUBLISH_FIX` | Where the two ports are published: `8080` and `9878` unless you say otherwise. `127.0.0.1:8080` keeps one off the network |
| `DSE_VERSION` | A release to stay on, such as `1.2.0`. Without it, the newest there was when you last pulled |

From source, in a clone of the repository: `docker compose -f deploy/compose.yml up -d --build`. The settings are then in `deploy/.env`.

## A public exchange, step by step

For a server with Docker, a domain name, and ports 80 and 443 open. `exchange.example.com` stands for yours.

**1. Point the name at the server**, with an `A` record (and `AAAA`, if it has an IPv6 address).

**2. Get the files**, as [above](#compose), without starting it yet.

```bash
mkdir dse && cd dse
curl -fLO https://raw.githubusercontent.com/prabhask5/distributed-stock-exchange/main/deploy/compose.yml
```

**3. Write the settings.** Only the HTTPS proxy on the same server may reach the exchange, and the gateway is told its address and its secret:

```bash
cat > .env <<END
PUBLISH_HTTP=127.0.0.1:8080
PUBLISH_FIX=127.0.0.1:9878
DSE_ALLOWED_ORIGINS=https://exchange.example.com
DSE_SESSION_SECRET=$(openssl rand -hex 32)
DSE_TRUSTED_PROXIES=10.0.0.0/8,172.16.0.0/12,192.168.0.0/16
END
chmod 600 .env
```

| Setting | Without it |
|---|---|
| `DSE_ALLOWED_ORIGINS` | The gateway goes by the address a request was sent to, which is wrong where a proxy changes it |
| `DSE_SESSION_SECRET` | Everybody is signed out each time the gateway starts. Whoever has it can sign in as anyone: keep it |
| `DSE_TRUSTED_PROXIES` | Every visitor counts as one, the proxy, and the sixth person in an hour gets no account |

**4. Start it**, and see that it answers `ok`:

```bash
docker compose up -d --wait
curl http://127.0.0.1:8080/api/v1/status
```

**5. Put HTTPS before it.** Any proxy that passes WebSockets on will do. With [Caddy](https://caddyserver.com/docs/install), which gets the certificate by itself, this is all of `/etc/caddy/Caddyfile`:

```
exchange.example.com {
	reverse_proxy 127.0.0.1:8080
}
```

After `sudo systemctl reload caddy`, open `https://exchange.example.com`.

**6. Before you share the address:**

- Limit what the containers may take of the server, and put something in front that can stop a flood: [When somebody floods it](security.md#when-somebody-floods-it).
- [Turnstile](#turnstile-on-guest-accounts) keeps programs from making accounts.
- Have a monitor ask `https://exchange.example.com/api/v1/status`: `200` when all is well.

**Behind a Cloudflare tunnel** instead of step 5: let the tunnel lead to `http://127.0.0.1:8080`, and add `DSE_CLIENT_ADDRESS_HEADER=CF-Connecting-IP` to `.env`, because the header is where a visitor's address is then. Cloudflare's Web Analytics does nothing here: the site allows no script but its own, and the browser's console says so.

**FIX from outside** needs TLS and a way in of its own: [FIX over TLS](#fix-over-tls).

## Updating

```bash
docker compose pull && docker compose up -d
```

Only the services whose image changed are replaced. Accounts, orders and history stay. FIX clients are logged out and log on again; the website connects again by itself. To stay on one release, or go back to the one before, name it in `.env` (`DSE_VERSION=1.2.0`) and run `docker compose up -d`: what is on disk stays readable for the release before.

## Backing up

What cannot be made again is in two volumes, the database and the journal, which belong together. Copy both while the exchange stands still, which takes a few seconds:

```bash
docker compose stop
docker run --rm -v dse_database:/database:ro -v dse_journal:/journal:ro -v "$PWD":/backup \
  debian:trixie-slim tar czf /backup/dse-backup.tar.gz database journal
docker compose up -d
```

Keep `.env` with it. To put a backup back, over whatever is there:

```bash
docker compose down --volumes
docker compose create
docker run --rm -v dse_database:/database -v dse_journal:/journal -v "$PWD":/backup:ro \
  debian:trixie-slim tar xzf /backup/dse-backup.tar.gz
docker compose up -d
```

## Your own companies and hours

An empty database starts from a **seed**: files that name the markets and the companies. The one in the images is [`deploy/seed/exchange.toml`](../deploy/seed/exchange.toml). To have your own, write one into a folder `seed` beside `compose.yml`:

```toml
# seed/exchange.toml
[[market]]
id = 1
name = "main"

[[instrument]]
symbol = "ACORN"
market = 1
name = "Acorn Bakery"
sector = "Consumer Staples"
reference_price = "42.50"
shares = 120_000_000

[[instrument]]
symbol = "LANTRN"
market = 1
name = "Lantern Tools"
sector = "Industrials"
reference_price = "118.00"
volatility = 4500
shares = 60_000_000
```

and have the data service read it, in `compose.override.yml`, which Compose takes by itself:

```yaml
services:
  data-service:
    volumes:
      - ./seed:/usr/share/dse/seed:ro
```

**The seed is read once, into an empty database.** For an exchange that already ran, `docker compose down --volumes` first, which forgets its accounts too.

- `volatility` is how much a price moves in a year, in hundredths of a percent (3000 when left out). `tier = 1` is a large company, with narrower price bands; 2 is any other.
- A mistake in the file stops the data service, and its log says what is wrong with which company.
- **Hours.** A market has a trading day of eight hours unless its `[[market]]` says otherwise: `closed_seconds`, `pre_open_seconds`, `continuous_seconds` and `closing_call_seconds`, or `schedule = "real"` for the hours of New York, with `holidays` as a list of days (`[20270101, 20270118]`).

The simulated traders trade whatever is listed. How much they do is `DSE_SIM_RATE` in `.env`, 100 unless you say otherwise; `DSE_SIM=off` sends them home.

## Sign-in with GitHub

Optional. Without it everybody has a guest account, which lives in one browser.

1. On GitHub: Settings → Developer settings → OAuth Apps → New OAuth App. Homepage URL: `https://exchange.example.com`. Authorization callback URL: `https://exchange.example.com/api/v1/auth/github/callback`.
2. In `.env`: `DSE_GITHUB_CLIENT_ID` and `DSE_GITHUB_CLIENT_SECRET` from that app, beside the `DSE_SESSION_SECRET` and `DSE_ALLOWED_ORIGINS` of [step 3](#a-public-exchange-step-by-step), which it needs. GitHub sends people back to the first origin named there.
3. Start the gateway again and sign in once yourself. If that ends at `/?auth=failed`, the gateway's log says at which step. It has to reach `github.com` and `api.github.com` on port 443.

With `DSE_OWNER` set to your GitHub login you also have a *Drop news* button, which lets a headline of your choice out. Nobody else sees it.

## Turnstile on guest accounts

Optional. Without it, guest accounts are limited to five an hour from one address and 1,000 an hour in all.

1. On Cloudflare: Turnstile → Add widget, for the exchange's hostname. It gives a site key and a secret key.
2. In `.env`: `DSE_TURNSTILE_SITE_KEY` and `DSE_TURNSTILE_SECRET`, both or neither.
3. Start the gateway again and make one guest account yourself. The gateway has to reach `challenges.cloudflare.com` on port 443: while it cannot, nobody can become a guest, because the check is never skipped.

## How long things are kept

Settings of the data service. The simulated traders make nearly all of what there is.

| Setting | What | Days or hours |
|---|---|---|
| `DSE_RETENTION_DAYS` | Charts and each trading day's figures (candles of one second: two days) | 365 days |
| `DSE_PRINT_DAYS` | Every single trade, about 3 GB a day | 1 day |
| `DSE_BOT_HISTORY_HOURS` | What the simulated traders ordered, about 1.4 GB an hour | 1 hour |
| `DSE_GUEST_IDLE_DAYS` | A guest account nobody uses | 30 days |

## On a platform: one app for each service

Three apps on a platform that builds images from the repository, one for each component, so each deploys and rolls back alone. The names of the settings below describe what to set; the labels on your platform's screens will differ.

For all three: the repository, branch `main`, build type **Dockerfile** with the path below and build context `.` (the repository root), automatic deploys on, one replica, rollback on a failed update, and rollback to an earlier image if the platform keeps them in a registry.

| | Data service | Matching engine | Gateway |
|---|---|---|---|
| Dockerfile | `data-service/Dockerfile` | `matching-engine/Dockerfile` | `fix-gateway/Dockerfile` |
| Volume at `/var/lib/dse` | yes (the database) | yes (the journal) | no |
| Update order | `stop-first` | `stop-first` | `start-first` |
| Stop grace period | default | default | **15 s** |
| Domain | none | none | the web name → port 8080 |
| Environment | `DSE_DISCOVERY=<data service's service name>:11811` | the same | the same, **`DSE_MODE=gateway`**, **`DSE_SIM=on`**, and the settings of [step 3](#a-public-exchange-step-by-step) |

Five things in that table are easy to get wrong:

- **`DSE_MODE=gateway` on the gateway.** Without it the gateway app runs a private exchange of its own and never sees the real engine (its first log line then begins with `dse-all-in-one`).
- **The visitors' addresses, on the gateway.** `DSE_TRUSTED_PROXIES`, and behind a Cloudflare tunnel `DSE_CLIENT_ADDRESS_HEADER`, as [above](#a-public-exchange-step-by-step). The platform's proxy has another address after a restart, so trust the private networks: only the proxy can reach the gateway's port there. The gateway's log says so if one of the two is missing, at the first request that shows it.
- **`DSE_SIM=on` on the gateway.** It runs the simulated traders. Without them the books are empty and nobody has anyone to trade with. With several gateways, set it on all: one of them runs the traders, and another when that one is gone.
- **`stop-first` for the data service and the engine.** Each is the one writer of its volume. Two at once would be two writers.
- **15 seconds for the gateway to stop.** Told to stop, the gateway logs its FIX clients out with `gateway restarting`, lets go of their accounts, and exits, which can take eight seconds. Docker kills a container ten seconds after asking it to stop unless told to wait longer.

`DSE_DISCOVERY` is the data service's service name on the platform's internal network, with port 11811. The health check is in the images; the platform needs none of its own. A component is healthy when it is ready for work, so a `start-first` update of the gateway does not stop the old one before the new one can take clients.

### Watch paths

So that a push to `main` rebuilds only what it changed:

| App | Watch paths |
|---|---|
| Data service | `data-service/**`, `common/**`, `idl/**`, `deploy/seed/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` |
| Matching engine | `matching-engine/**`, `common/**`, `idl/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` |
| Gateway | `fix-gateway/**`, `web/**`, `common/**`, `idl/**`, `deploy/all-in-one/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` |

### Previews

On the **gateway app only**, if the platform offers pull request previews: enable them with the label filter `preview` and a limit of 3. The repository is public, and without the label filter anyone could start builds on your server by opening a pull request. Preview environment:

```
DSE_MODE=all-in-one
DSE_SEED=reset
DSE_JOURNAL_SYNC=none
DSE_TRUSTED_PROXIES=10.0.0.0/8,172.16.0.0/12,192.168.0.0/16
```

Behind Cloudflare also `DSE_CLIENT_ADDRESS_HEADER=CF-Connecting-IP`, as for the exchange itself. A platform may not give a preview the app's own settings: enter all of them. The port of the preview is 8080.

A preview is then the whole exchange built from the pull request, in one container with a DDS domain of its own: it cannot reach the real exchange, and the real exchange cannot reach it.

### Rolling back

Roll back the one app that needs it, to its previous image. Nothing else has to move with it: the messages between components are compatible across releases, and the database and the journal stay readable by the release before.

## Several of each on one host

[`deploy/compose.topology.yml`](../deploy/compose.topology.yml) is an example of everything below: three gateways behind one address, three engines with a market each, and two copies of the data service. In a clone of the repository:

```bash
docker compose -f deploy/compose.topology.yml up -d --build
```

## More gateways

One gateway holds thousands of clients ([Many clients](#many-clients)). Several share them, and the others go on when one is replaced or lost. They stand behind one address: turn up the **number of replicas** of the gateway's app (or service), and what is in front of it spreads the connections. Nothing has to stay with the gateway it came to first: any gateway serves any account.

- **`DSE_SESSION_SECRET`**, the same on all of them, which one app's environment is by itself. Without it a visitor who is signed in at one is a stranger at the next; the gateways' logs say so.
- `DSE_SIM=on` for all of them, as above.
- `DSE_NODE_NAME=gateway-{{.Task.Slot}}` on a Swarm, if you like them to have names on "How it works"; left out, each has its container's id.
- The limits of an address (WebSocket connections, guest accounts, requests) are counted by each gateway for itself.

A gateway that is stopped gives its accounts back and its clients are on another in a moment. One that dies takes up to 15 seconds: that long nobody else trades for its accounts, because it might still be there.

`deploy/haproxy.cfg` is a load balancer's configuration for web and FIX that can be taken as it is; Traefik and a Swarm's own service address need none. FIX through a Swarm's address or a TCP proxy: the gateway sees the proxy's address, and its 10 logons a minute for an address are for everyone together (`DSE_FIX_LOGONS_PER_MINUTE`).

## More data services

One data service is enough for speed: orders do not wait for it, and a second one does not make them faster. More of them are **live copies**: each has the whole record on a volume of its own, they share the reading (charts, history, the leaderboard), and when the one that leads is gone another does within a few seconds, with nothing lost that anyone was told. Trading goes on meanwhile.

To add one: a second app like the data service's, with **an empty volume of its own**, and on **every** app, the engines and gateways too, all the addresses:

```
DSE_DISCOVERY=<first data service>:11811,<second data service>:11811
```

While some have the new addresses and others not yet, the first goes on leading and the second waits (`starting: another data service leads, which was not told of this one`). Then it fetches the record by itself and says `ready: a copy` in its log. Which one leads is theirs to decide and changes when one is replaced: `dse_data_leads` in its metrics is 1 on that one. Two are enough for nearly everybody, best on two machines or at least two disks. Some things to know:

- An app for each, not replicas of one: replicas would share a volume, and one database has one writer.
- When all of them were stopped, start them together, or the one that led last first: another waits 20 s for it and then goes on with what it has.
- To go back to one, take the other's address out of `DSE_DISCOVERY` everywhere, restart, and delete its app and volume.
- It is no backup against a mistake: what is deleted in one is deleted in all.

## More engines, and a lost volume

A market has one engine, and an engine has the markets of its `DSE_MARKETS`: `main`, `growth` and `micro` in the seed, or `all`. So the exchange runs with one, two or three engines, each an app with a volume of its own. From outside it is one exchange however many there are.

**To split or join them later:** stop the engines, give each one that will have other markets than before an **empty volume** and its `DSE_MARKETS`, and start them. An engine without a journal goes on from what the data service has recorded: prices, history and accounts are as they were, and the orders that were open are cancelled and their owners told. The same happens when an engine's volume is lost. Do it while the markets are closed and there is little to cancel.

An engine that finds its journal older than the record (a backup of the volume put back) does not start and says so: put the newest back, or empty the volume. **If the data service's volume is lost, and it had no copy, empty the engines' volumes too:** their orders are of accounts that are no more.

## Many clients

The gateway's defaults suit a few hundred people at once. For thousands: `DSE_HTTP_THREADS`, one for every 2,500 WebSocket clients or so (a book's change reaches the clients of one event loop one after another; 10,000 clients on four loops have it within 10 ms as a rule and about 20 ms at worst, and take about 100 MB). Behind a reverse proxy, `DSE_TRUSTED_PROXIES` must be set (above): without it every visitor has the proxy's address, and the limits of an address (20 WebSocket connections, 5 guest accounts an hour, 20 API requests a second) are shared by everyone.

## The images, one by one

| Image | Dockerfile | Keeps in `/var/lib/dse` | Ports |
|---|---|---|---|
| data service | `data-service/Dockerfile` | the database | 11811/udp (discovery), 8081 (health, metrics) |
| matching engine | `matching-engine/Dockerfile` | the journal and snapshots | 8081 |
| gateway | `fix-gateway/Dockerfile` | nothing (as a gateway) | 8080 (web), 9878 (FIX), 8081 |

Each is built from the repository root (`docker build -f <Dockerfile> .`), runs as user 10001 with `tini` as its first process, and has the program's own `healthcheck` as its Docker health check. On any network where the containers can reach one another by name:

1. Start the data service. Give it a volume. ([Copies](#more-data-services) of it, if you like, each with its own.)
2. Start one engine for each set of markets (`DSE_MARKETS=main,growth`, or `all`), each with a volume of its own and `DSE_DISCOVERY=<data service>:11811`. A market has exactly one engine.
3. Start as many gateways as you like with `DSE_MODE=gateway` and the same `DSE_DISCOVERY`. Publish 8080 and 9878.

The order does not matter: each waits for what it needs. One data service and one engine write to their volumes, so they are stopped before their replacement starts (`stop-first` in a Swarm); a gateway keeps nothing and can be replaced while it runs: told to stop, it logs its clients out and lets go of their accounts, which the next gateway then has at once.

Port 8081 is for the host and for monitoring, not for the public: `/health` says `ok` when the service is ready, `/metrics` is Prometheus text.

## FIX over TLS

The gateway takes plain TCP unless it is given a certificate. Either put a TLS-terminating proxy that speaks raw TCP before it, or let the gateway do it: see `DSE_FIX_TLS_CERT` in [configuration.md](configuration.md).

For Traefik, [`deploy/traefik/dse-fix.yml`](../deploy/traefik/dse-fix.yml) is a file for its file provider: put it where Traefik reads its dynamic configuration and change three things in it: the FIX host name, the name of your certificate resolver, and the gateway's address (`fix-gateway:9878` when Traefik is attached to the compose project's network, `dse_default`). It shares port 443 with the web: Traefik tells the two apart by the name the client sends in its TLS handshake (SNI), so **a FIX client must send it**. QuickFIX/J does with `SocketUseSSL=Y`; a client that cannot can go through `stunnel`.

## Where an image comes from

```bash
gh attestation verify oci://ghcr.io/prabhask5/dse-fix-gateway:latest \
  --repo prabhask5/distributed-stock-exchange --signer-repo prabhask5/standards
```

shows that it was built from this repository, by its pipeline.
