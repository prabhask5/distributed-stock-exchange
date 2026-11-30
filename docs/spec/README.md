# Specification

What the exchange must do, and the tests that prove it. Each section ends with **acceptance criteria**; a milestone in `docs/milestones.md` is done when the criteria of the sections it names are met, each ticked box naming the test that holds it.

| # | Section | Covers |
|---|---|---|
| 01 | [Product](01-product.md) | Who it is for, the public playground, what a visitor can do |
| 02 | [Architecture](02-architecture.md) | Components, topology, partitioning, data flow, configuration |
| 03 | [Messaging](03-messaging.md) | FastDDS transports and discovery, IDL contracts, QoS, sequencing, compatibility |
| 04 | [Matching engine](04-matching-engine.md) | Book data structures, sequencing, journal and recovery, threading |
| 05 | [Market rules](05-market-rules.md) | Order types, time in force, priority, cancel/replace, STP, sessions, auctions, bands, halts |
| 06 | [Data service](06-data-service.md) | Storage, accounts, reference data, history, order status, engine seeding |
| 07 | [FIX gateway](07-fix-gateway.md) | FIX 4.4 session and application layer, pre-trade risk, leases, rate limits |
| 08 | [Web API](08-web-api.md) | HTTP and WebSocket API, guest and GitHub accounts, FIX credentials |
| 09 | [Web UI](09-web-ui.md) | Every screen and feature, design process, visual baselines |
| 10 | [Simulator](10-simulator.md) | Market-maker and noise-trader bots |
| 11 | [Performance](11-performance.md) | Budgets, techniques, benchmarks, resource limits |
| 12 | [Deployment](12-deployment.md) | Images, Dokploy applications, previews, rollbacks, auto-deploy, FIX over TLS, local topologies |
| 13 | [Security](13-security.md) | Threat model for a public playground, auth, abuse limits, secrets |
| 14 | [Testing and CI](14-testing-ci.md) | Test layers, fakes, fuzzing, sanitizers, CI jobs, the `required` gate |
| 15 | [Dependencies](15-dependencies.md) | Every dependency and why |
| 16 | [Public readiness](16-public-readiness.md) | The end state of the repository and its documentation |

Conventions: "must" is a requirement with a test; "should" is a default that may change with a reason written here. Times in the market rules are in *session time* (spec 05), which the compressed schedule maps onto wall-clock time.
