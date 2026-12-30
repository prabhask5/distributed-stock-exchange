# Running the exchange safely

For whoever deploys an exchange. The threat model and the limits are in [Security](architecture/security.md); how to report a vulnerability is in [SECURITY.md](../SECURITY.md).

## What is public, and what must not be

Only the gateway faces the internet, on two ports: **8080** (the terminal, the REST API and the WebSocket, behind your TLS proxy) and **9878** (FIX, behind a proxy that ends TLS, such as the Traefik template in `deploy/traefik/`). Everything else is internal:

- **DDS** (UDP 7400 and up, and the discovery server on 11811) carries orders, executions and account changes between the three services **without authentication or encryption**. Anyone who can send to it can trade on any account. It is safe only on a network no one else can reach: a Docker or Swarm network of the deployment's own, as `deploy/compose.yml` and [the deployment guide](deploy-docker.md) set up. Never publish these ports, and never put the services on a network shared with machines you do not control.
- **Health and metrics** (8081 on each service) say how the services are and how much they trade. Keep them on the internal network; your monitoring reads them from there.

The Swarm test (`tests/deploy/swarm-test.sh`) checks this of the reference deployment: from outside its network, the only ports it adds to the host are the gateway's two.

If the services must cross a network you do not own, connect them through a VPN or a private network of your provider. Fast DDS can authenticate and encrypt DDS itself (DDS Security); the exchange's images are not built with it, and it is not configured by any of its settings.

## Settings that matter

- **`DSE_SESSION_SECRET`**: signs the web's session cookies. Give it at least 32 random characters, the same on every gateway, and keep it secret: whoever has it can sign in as anyone. A gateway with GitHub sign-in does not start without it; without one, a gateway makes its own at start and every guest session ends with that gateway.
- **`DSE_TRUSTED_PROXIES`**: the addresses of your reverse proxies. Rate limits and the guest-account limit count by source address, and only a request from one of these addresses is believed about where it came from (`X-Forwarded-For`). Leave it empty and every visitor behind the proxy looks like the proxy, which then shares one set of limits; list too much and anyone can claim any address.
- **`DSE_TURNSTILE_SECRET`** and **`DSE_TURNSTILE_SITE_KEY`**: with them, a guest account is only made for a visitor Cloudflare Turnstile has passed. Worth it on a public instance that bots find.
- **`DSE_GITHUB_CLIENT_ID`** and its secret: sign-in with GitHub. The exchange asks for no scopes and keeps the GitHub id, login and avatar address, nothing else.
- The limits of [Security](architecture/security.md) (guest accounts, FIX logons, messages, connections and requests) all have settings in [configuration.md](configuration.md); the defaults suit a public instance.

## When somebody floods it

The exchange holds each visitor, and all of them together, to its limits, and stays up under a flood of requests, connections, guest accounts and orders. Three things around it are yours to set:

- **Limits on the containers**, on a server that does other things too, so that the exchange can never take all of it. In Compose, for each service: `cpus: 1.5`, `mem_limit: 768m`, `pids_limit: 256`, `cpu_shares: 512` (other containers come first when the processor is busy), and a log that is rotated (`logging: { driver: json-file, options: { max-size: 10m, max-file: "3" } }`). The whole exchange with its simulated traders uses about half a processor and 400 MB, so these only matter when something is wrong. They go into `compose.override.yml` beside `compose.yml`, which Compose takes by itself.
- **Something in front of it.** The proxy and the line to your server are used before the exchange sees a request, and no limit of its own protects them. Behind Cloudflare, let the server be reached only through it (a tunnel, or a firewall that admits only Cloudflare), and add a rate limiting rule for the site.
- **Turnstile** (above), if guest accounts are being made by programs: the hourly total then keeps people out as well.

## What the images do for you

- Each service runs as an unprivileged user (uid 10001) and needs no capabilities. `deploy/compose.yml` also gives it a read-only root file system with a writable `/tmp`, drops every capability and forbids gaining privileges; do the same wherever you run them (`--read-only --cap-drop ALL` for a Swarm service).
- The gateway answers with a strict content security policy, HSTS, `X-Content-Type-Options`, `Referrer-Policy` and `frame-ancestors 'none'`.
- Everything that reads from the internet (FIX, HTTP, WebSocket frames, JSON) has a size limit and is fuzzed in CI.

## Keeping it up to date

The images are rebuilt with each release. The terminal's JavaScript dependencies are checked against known vulnerabilities every night (`pnpm audit`); Dependabot proposes updates of them, of the Actions and of the base images. The C++ libraries are pinned by the vcpkg baseline, for which there is no advisory database: the baseline is moved forward before each release.
