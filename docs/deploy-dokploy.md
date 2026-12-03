# Deploying on Dokploy

The public instance runs as three Dokploy **Applications**, one for each component, built by Dokploy from this repository. This is the list of what to set. The reasons are in [spec 12](spec/12-deployment.md).

> **Not yet checked against a Dokploy.** Everything below that Docker itself does (the images, their health checks, an update that rolls back, a gateway replaced while clients trade, FIX through Traefik) is tested in CI on a single-node Swarm. What Dokploy adds on top (its screens, watch paths, previews, registry rollback) is written from its documentation and has not been run; the three questions at the end are the ones a first deployment has to answer. Until then, treat a field's name here as a description of the setting, not as the label on the screen.

## Before you start

- A server with Dokploy, and Dokploy's GitHub App installed on the repository.
- DNS records pointing at the server: the web name (`exchange.example.com`), the FIX name (`fix.exchange.example.com`, **DNS only**: not through an HTTP proxy such as Cloudflare's, which does not carry raw TCP), and, for previews, a wildcard (`*.preview.example.com`, DNS only).
- A registry for rollbacks: a GHCR token with `write:packages`, added to Dokploy as a registry.

## The three applications

For all three: provider GitHub, branch `main`, build type **Dockerfile** with the path below and build context `.` (the repository root), auto deploy on, one replica, rollback on a failed update (`failure_action: rollback`), registry rollback enabled.

| | Data service | Matching engine | Gateway |
|---|---|---|---|
| Dockerfile | `data-service/Dockerfile` | `matching-engine/Dockerfile` | `fix-gateway/Dockerfile` |
| Volume at `/var/lib/dse` | yes (the database) | yes (the journal) | no |
| Update order | `stop-first` | `stop-first` | `start-first` |
| Stop grace period | default | default | **15 s** |
| Domain | none | none | the web name → port 8080 |
| Environment | `DSE_DISCOVERY=<data service's service name>:11811` | the same | the same, and **`DSE_MODE=gateway`** |

Three things in that table are easy to get wrong:

- **`DSE_MODE=gateway` on the gateway.** The gateway's image is the whole exchange in one container unless told otherwise (that is what a preview is). Without the setting the gateway application runs a private exchange of its own and never sees the real engine. Its first log line says which it is: `dse-all-in-one: domain …, discovery on 127.0.0.1:…` means it is not the gateway of your deployment.
- **`stop-first` for the data service and the engine.** Each is the one writer of its volume. Two at once would be two writers.
- **15 seconds for the gateway to stop.** Told to stop, the gateway logs its FIX clients out with `gateway restarting`, lets go of their accounts, and exits, which can take eight seconds. Swarm kills a container ten seconds after asking it to stop unless told to wait longer.

`DSE_DISCOVERY` is the data service's Swarm service name on Dokploy's network, with port 11811: the data service hosts the discovery server the other two find it through. Every other setting has a default that suits a single server; [configuration.md](configuration.md) lists them all.

The health check is in the images (`<program> healthcheck`); Dokploy needs none of its own. A component is healthy when it is ready for work, so a `start-first` update of the gateway does not stop the old one before the new one can take clients.

### Watch paths

So that a push to `main` rebuilds only what it changed:

| Application | Watch paths |
|---|---|
| Data service | `data-service/**`, `common/**`, `idl/**`, `deploy/seed/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` |
| Matching engine | `matching-engine/**`, `common/**`, `idl/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` |
| Gateway | `fix-gateway/**`, `web/**`, `common/**`, `idl/**`, `deploy/all-in-one/**`, `deploy/toolchain.ref`, `vcpkg.json`, `CMakeLists.txt`, `CMakePresets.json` |

Any one of the three can be deployed or rolled back without the others: the messages between them are compatible across releases, and the database and the journal stay readable by the release before.

## The market's bots

On the gateway application, `DSE_SIM=on`: the simulator's market makers, noise traders and momentum traders (spec 10), so that every symbol has a two-sided market from the open. On exactly one gateway of a deployment. `DSE_SIM_RATE` (20) is the most they send a second for each symbol; the whole exchange with 24 symbols takes about an eighth of a processor with them. They are accounts of their own (`maker-1` and so on), never on the leaderboard.

## Many clients

The gateway's defaults suit a few hundred people at once. For thousands: `DSE_HTTP_THREADS`, one for every 2,500 WebSocket clients or so (a book's change reaches the clients of one event loop one after another; 10,000 clients on four loops have it within 10 ms as a rule and about 20 ms at worst, and take about 100 MB). Behind Traefik, also set `DSE_TRUSTED_PROXIES` to Traefik's address on the internal network: without it every visitor has the proxy's address, and the limits of an address (20 WebSocket connections, 5 guest accounts an hour, 20 API requests a second) are shared by everyone.

## Web sessions

On the gateway application, as a secret: `DSE_SESSION_SECRET` (any 32 characters or more of your own making, kept: changing it signs everyone out). Without it a gateway makes one each time it starts, so every deploy signs everyone out, and two gateways do not take each other's sessions. `DSE_ALLOWED_ORIGINS=https://exchange.example.com` names the pages whose requests may change things; without it the gateway takes the origin of the address a request was sent to, which is right as long as Traefik passes the `Host` on (it does unless told otherwise). On the data service, `DSE_GUEST_IDLE_DAYS` (30) and `DSE_RETENTION_DAYS` (365) say how long an idle guest and the history of prints and candles are kept.

## Sign-in with GitHub

Optional; without it the exchange has guest accounts only.

1. On GitHub: Settings → Developer settings → OAuth Apps → New OAuth App. Homepage URL: the exchange's address (`https://exchange.example.com`). Authorization callback URL: the same with `/api/v1/auth/github/callback`.
2. On the gateway application, as secrets: `DSE_GITHUB_CLIENT_ID` and `DSE_GITHUB_CLIENT_SECRET` from that app; `DSE_SESSION_SECRET` (any 32 characters or more of your own making, the same on every gateway, and kept: changing it signs everyone out); `DSE_ALLOWED_ORIGINS=https://exchange.example.com` (the first origin is where GitHub sends people back to). The gateway does not start with a client id and without the other three.
3. The gateway must be able to reach `github.com` and `api.github.com` on port 443.

A GitHub OAuth app has one callback address, so previews offer guest accounts only: leave these unset in the preview environment.

**Not run against GitHub itself yet.** The tests use a stand-in that checks what GitHub's documentation says GitHub checks (the client's secret, the code once, the redirect address, the PKCE verifier). The first sign-in on a real deployment is the check: if it ends at `/?auth=failed`, the gateway's log says which step did.

## Turnstile on guest accounts

Optional. Without it, guest accounts are held back only by the limit of five an hour for an address.

1. On Cloudflare: Turnstile → Add widget, for the exchange's hostname. It gives a site key and a secret key.
2. On the gateway application: `DSE_TURNSTILE_SITE_KEY` and, as a secret, `DSE_TURNSTILE_SECRET`. Both or neither: the gateway does not start with one of them.
3. The gateway must be able to reach `challenges.cloudflare.com` on port 443. If it cannot, nobody can become a guest (`503`), by design: the check is not skipped when it cannot be made.

**Not run against Cloudflare itself yet**: the tests use a stand-in for `siteverify`. Making one guest account on a real deployment is the check.

## FIX over TLS

FIX is raw TCP, so it goes through Traefik as a TCP router, not through the web domain. Put [`deploy/traefik/dse-fix.yml`](../deploy/traefik/dse-fix.yml) into Traefik's dynamic configuration (Dokploy → Traefik → File System) and change three things in it: the FIX host name, the name of your certificate resolver, and the gateway's service name. It shares port 443 with the web: Traefik tells the two apart by the name the client sends in its TLS handshake (SNI), so **a FIX client must send it**. QuickFIX/J does with `SocketUseSSL=Y`; a client that cannot can go through `stunnel`.

## Previews

On the **gateway application only**: enable preview deployments with the label filter `preview` and a limit of 3. The repository is public, and without the label filter anyone could start builds on your server by opening a pull request. Preview environment:

```
DSE_MODE=all-in-one
DSE_SEED=reset
DSE_JOURNAL_SYNC=none
```

A preview is then the whole exchange built from the pull request, in one container with a DDS domain of its own: it cannot reach the real exchange, and the real exchange cannot reach it.

## Rolling back

Use Dokploy's registry rollback on the one application that needs it. Nothing else has to move with it.

## What a first deployment has to answer

1. **Do watch paths gate preview builds?** If they do, a pull request that touches only the engine gets no preview. The fallback is to widen the gateway's watch paths to every source directory, and accept that an engine-only merge also redeploys the gateway.
2. **How are preview-only environment variables set** in the Dokploy version in use?
3. **Does Dokploy report deployments to GitHub's Deployments**, or only comment on the pull request?

The answers go into [spec 12](spec/12-deployment.md) and this page.
