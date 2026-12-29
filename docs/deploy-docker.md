# Running the exchange with Docker

Four ways, from the least to the most to set up. Every release has its images on GHCR for amd64 and arm64, `ghcr.io/prabhask5/dse-fix-gateway`, `dse-matching-engine` and `dse-data-service`, each as its version (`1.0.0`) and as `latest`; and each way below can build them from this repository instead. `gh attestation verify oci://ghcr.io/prabhask5/dse-fix-gateway:latest --repo prabhask5/distributed-stock-exchange --signer-repo prabhask5/standards` shows that an image was built from this repository, by its pipeline.

Port 8080 has the website, the HTTP API ([http-api.md](http-api.md)) and the WebSocket ([websocket-api.md](websocket-api.md)); port 9878 has FIX 4.4 ([fix-api.md](fix-api.md)). The simulator's bots make a market in every symbol: in the single container unless `DSE_SIM=off`, and in `deploy/compose.yml`, where its gateway has `DSE_SIM=on`.

**Accounts from a browser or a script.** A guest is made with `POST /api/v1/auth/guest` and from then on is its session cookie; a FIX credential or an API token is made by that session (the README has the three `curl` lines). Nothing needs to be set for this on one gateway reached at its own address. Set these on the gateway when it applies:

| When | Set |
|---|---|
| The exchange is reached under a name its gateway is not sent (`Host` rewritten by a proxy), or pages on another origin are to use it | `DSE_ALLOWED_ORIGINS=https://exchange.example.com` (then only the origins named are taken) |
| More than one gateway, or sessions that outlive a restart | `DSE_SESSION_SECRET`, 32 characters or more, the same on each (without it a gateway makes one at start, and its sessions end with it) |
| Behind a reverse proxy | `DSE_TRUSTED_PROXIES`, the proxy's address or its network: otherwise every visitor shares the limits of one address, five guest accounts an hour among them |
| Behind a Cloudflare tunnel too | `DSE_CLIENT_ADDRESS_HEADER=CF-Connecting-IP`: the proxy sees only the tunnel, and this header has the visitor |

The session cookie is `Secure` for a page that came over HTTPS. Opened over plain HTTP (`http://localhost:8080`, a server at home) the site works too, with a cookie that is not: whoever can listen on that network can read it, so give a public exchange HTTPS.

## One container: the whole exchange

The gateway's image holds all three programs and a small supervisor, `dse-all-in-one`, and by default runs them as an exchange of its own:

```bash
docker run --rm -p 8080:8080 -p 9878:9878 ghcr.io/prabhask5/dse-fix-gateway
```

From source: `docker build -f fix-gateway/Dockerfile -t dse-fix-gateway .`, and `dse-fix-gateway` in place of the image's address.

- The three services talk to one another on the container's loopback only, in a DDS domain chosen at random at each start: two such containers on one host, or one beside a real deployment, do not find each other.
- The container is healthy when the gateway is ready, which is when the other two are up. If any of the three ends, the container ends, with a line that says which and how.
- `docker stop` logs FIX clients out with `gateway restarting` and stops the three within 15 seconds.
- State (the database and the journal) is in `/var/lib/dse`. Without a volume it is gone with the container; `-v dse:/var/lib/dse` keeps it.
- Every setting of [configuration.md](configuration.md) can be given with `-e`; it reaches the service it belongs to. `DSE_DOMAIN_ID`, `DSE_DISCOVERY`, `DSE_DISCOVERY_SERVER` and `DSE_DDS_INTERFACES` are the supervisor's to set and are overwritten.

## One host, a container each: Compose

`deploy/compose.yml` is the deployment, on a laptop and on a server alike. It is a file of every release too, and runs that release's images by itself:

```bash
curl -fLO https://github.com/prabhask5/distributed-stock-exchange/releases/latest/download/compose.yml
docker compose -f compose.yml up -d
```

In a clone of the repository it builds them:

```bash
docker compose -f deploy/compose.yml up -d --build
```

One data service, one matching engine that owns every market, one gateway, with the web on port 8080 and FIX on 9878. The engine and the gateway find the data service by its service name (`DSE_DISCOVERY=data-service:11811`); the data service hosts the discovery server. The database and the journal are named volumes and outlive `docker compose down` (add `--volumes` to drop them).

The gateway's image is told `DSE_MODE=gateway` here: it is the gateway of this exchange, not an exchange of its own. Its first log line says which it is: `dse-all-in-one: domain …, discovery on 127.0.0.1:…` means it is not.

`deploy/compose.topology.yml` runs the same exchange in more parts, on one host: three gateways behind one address (a load balancer has 8080 and 9878), three engines that own a market each, and two copies of the data service.

### Settings on a plain server

- **Where it listens.** `PUBLISH_HTTP` and `PUBLISH_FIX` (in the shell, or in `deploy/.env`) say where the two ports are published. Behind a reverse proxy on the same host, `PUBLISH_HTTP=127.0.0.1:8080` keeps the web off the network; route the web name (`exchange.example.com`) to it with TLS.
- **Settings and secrets.** Each component reads `<service>.env` beside the compose file if it is there (`fix-gateway.env`, `data-service.env`, `matching-engine.env`; never committed). Every setting has a default that suits a single server; [configuration.md](configuration.md) lists them all.
- **DNS.** The web name, proxied or not, and the FIX name (`fix.exchange.example.com`) **DNS only**: an HTTP proxy such as Cloudflare's does not carry raw TCP.
- **Updating.** `docker compose -f compose.yml pull`, then `up -d`; from source `git pull`, then `docker compose -f deploy/compose.yml up -d --build`. Only the components whose image changed are replaced. Any one can be deployed or rolled back without the others (`… up -d --build fix-gateway`): the messages between them are compatible across releases, and the database and the journal stay readable by the release before. To roll one back, name the earlier release (`DSE_VERSION=1.0.0 docker compose -f compose.yml up -d fix-gateway`), or check out the earlier commit and rebuild that service.
- **Stopping and replacing.** Compose stops a container before it starts its replacement. That is what the data service and the engine need (each is the one writer of its volume). The gateway logs its FIX clients out with `gateway restarting` and lets go of their accounts, which can take eight seconds; the compose file gives it 15. Clients log on again once the new one is healthy. To replace a gateway while it serves, without that gap, run one app per component with `start-first` (below).

## On a platform: one app per component

Three apps on a platform that builds images from the repository, one for each component, so each deploys and rolls back alone. The reasons are in [Deployment](architecture/deployment.md). The names of the settings below describe what to set; the labels on your platform's screens will differ.

For all three: the repository, branch `main`, build type **Dockerfile** with the path below and build context `.` (the repository root), automatic deploys on, one replica, rollback on a failed update, and rollback to an earlier image if the platform keeps them in a registry.

| | Data service | Matching engine | Gateway |
|---|---|---|---|
| Dockerfile | `data-service/Dockerfile` | `matching-engine/Dockerfile` | `fix-gateway/Dockerfile` |
| Volume at `/var/lib/dse` | yes (the database) | yes (the journal) | no |
| Update order | `stop-first` | `stop-first` | `start-first` |
| Stop grace period | default | default | **15 s** |
| Domain | none | none | the web name → port 8080 |
| Environment | `DSE_DISCOVERY=<data service's service name>:11811` | the same | the same, **`DSE_MODE=gateway`**, **`DSE_SIM=on`**, and the visitors' addresses and web sessions (below) |

Five things in that table are easy to get wrong:

- **`DSE_MODE=gateway` on the gateway.** Without it the gateway app runs a private exchange of its own and never sees the real engine (see the first log line above).
- **The visitors' addresses, on the gateway.** Every visitor comes to it from the platform's proxy. Unless it is told so, it counts them all as one address, and the sixth person in an hour gets no account. The proxy's container has another address after a restart, so trust the private networks (only the proxy can reach the gateway's port on a platform):

  ```
  DSE_TRUSTED_PROXIES=10.0.0.0/8,172.16.0.0/12,192.168.0.0/16
  ```

  If a Cloudflare tunnel stands before the proxy, also `DSE_CLIENT_ADDRESS_HEADER=CF-Connecting-IP`. The gateway's log says so if one of the two is missing, at the first request that shows it.
- **Cloudflare's Web Analytics does nothing here.** Cloudflare can put its script into every page it proxies; the terminal's content security policy allows no script but its own, and the browser says so in its console. To be rid of the message, exclude the exchange's name in the Web Analytics rules.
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

## Web sessions

On the gateway, as a secret (its app's environment, or `deploy/fix-gateway.env`): `DSE_SESSION_SECRET` (any 32 characters or more of your own making, kept: changing it signs everyone out). Without it a gateway makes one each time it starts, so every deploy signs everyone out, and two gateways do not take each other's sessions. `DSE_ALLOWED_ORIGINS=https://exchange.example.com` names the pages whose requests may change things; without it the gateway takes the origin of the address a request was sent to, which is right as long as the proxy passes the `Host` on. On the data service, `DSE_GUEST_IDLE_DAYS` (30), `DSE_RETENTION_DAYS` (365), `DSE_PRINT_DAYS` (7) and `DSE_BOT_HISTORY_HOURS` (6) say how long an idle guest, candles, single prints and what the simulated traders did are kept: plan for 3 GB of disk for the database and 1 GB for the journal.

## Sign-in with GitHub

Optional; without it the exchange has guest accounts only.

1. On GitHub: Settings → Developer settings → OAuth Apps → New OAuth App. Homepage URL: the exchange's address (`https://exchange.example.com`). Authorization callback URL: the same with `/api/v1/auth/github/callback`.
2. On the gateway, as secrets: `DSE_GITHUB_CLIENT_ID` and `DSE_GITHUB_CLIENT_SECRET` from that app; `DSE_SESSION_SECRET` (the same on every gateway); `DSE_ALLOWED_ORIGINS=https://exchange.example.com` (the first origin is where GitHub sends people back to). The gateway does not start with a client id and without the other three.
3. The gateway must be able to reach `github.com` and `api.github.com` on port 443.

4. To let headlines out yourself, set `DSE_OWNER` on the gateway to your GitHub login: signed in, you have a *Drop news* button that nobody else sees.

A GitHub OAuth app has one callback address, so previews offer guest accounts only: leave these unset in the preview environment.

**Not run against GitHub itself yet.** The tests use a stand-in that checks what GitHub's documentation says GitHub checks (the client's secret, the code once, the redirect address, the PKCE verifier). The first sign-in on a real deployment is the check: if it ends at `/?auth=failed`, the gateway's log says which step did.

## Turnstile on guest accounts

Optional. Without it, guest accounts are held back only by the limit of five an hour for an address.

1. On Cloudflare: Turnstile → Add widget, for the exchange's hostname. It gives a site key and a secret key.
2. On the gateway: `DSE_TURNSTILE_SITE_KEY` and, as a secret, `DSE_TURNSTILE_SECRET`. Both or neither: the gateway does not start with one of them.
3. The gateway must be able to reach `challenges.cloudflare.com` on port 443. If it cannot, nobody can become a guest (`503`), by design: the check is not skipped when it cannot be made.

**Not run against Cloudflare itself yet**: the tests use a stand-in for `siteverify`. Making one guest account on a real deployment is the check.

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
