# 07 — FIX gateway

The gateway is the only component reachable from outside. This section covers its FIX side, its order handling and risk; spec 08 covers HTTP and WebSocket, spec 10 the simulator it hosts.

## Internal session API

Every client kind (FIX session, WebSocket connection, bot) is a *session* bound to one account, and goes through one C++ interface: `submit(OrderRequest)`, `cancel`, `replace`, `mass_cancel`, `subscribe(market data)`, `status`. Risk, leases, rate limits and translation live behind it, so the three front ends cannot behave differently. Tests drive this interface directly.

How it works (`sessions.hpp`, `Sessions`):

- **Opening.** The first session of an account makes the gateway acquire the account's lease from the data service (asked again every half second while another gateway holds it, which is what tells that gateway to let go), then load the account's cash and positions and its open orders; then the session is ready. Twenty seconds without getting that far end it. A further session of the same account is ready at once. Until it is ready a session's requests are refused `exchange busy`.
- **Numbers.** A session numbers its orders and requests itself (1 to 2⁴⁰−1, unique among its open orders); the FIX and web front ends map `ClOrdID` and their own ids to these. The gateway gives every order and request an id of its own for the engine, rising with the clock in microseconds, so that a gateway started again never reuses one that an order of its predecessor still has. Reports come back to a session under its own numbers.
- **An order's account is the session's**, whatever the client wrote in it.
- **Refusals by the gateway** are told as execution reports like the engine's (`REJECTED` for an order, `CANCEL_REJECTED` for a cancel, replace or mass cancel), with no exchange order id, so that a front end has one thing to translate.
- **Who is told.** A FIX session is told of its own orders. A web session (and a simulated trader) is told of every order of its account, those of its other sessions with a client number of 0: it knows them by the exchange's order id.
- **A request without an answer.** The orders stream has no retransmission (spec 03): a request the engine never got is never answered. After half a second without an answer the gateway asks the engine for whatever reports follow its last one, and again every half second: it may be the answer that was lost, the last of a burst with nothing after it to show the gap (spec 03). After 5 s the gateway answers `exchange busy` itself and frees what the order had set aside. If the engine had the order after all and its report comes later, the order is taken up again as an open order and set aside for.
- **The lease while it is held** is renewed every 5 s. A `LEASE_KICK` for this gateway ends the account's sessions and releases the lease at once; so does a renewal that is refused, which says the same thing (another gateway has asked) and can arrive before the kick does. A lease within 2 s of running out by the data service's clock (the allowance for the difference between the clocks) is taken to be lost and ends them too. The account's orders stay at the engine: they are the account's, not the session's, and the next gateway loads them.
- **Cancel on disconnect.** When a session with the option ends, a mass cancel of all the account's orders goes to every market it has had orders in. When an account's last session ends, its lease is released.
- **An account changed from outside** (reset, merge into it, credit: `AccountEvent`) has its cash and positions loaded again; its open orders are as they are. An account merged away ends its sessions.
- A request to the data service that gets no answer is sent again, unchanged, every 2 s.

On DDS (`connection.hpp`, `Connection`): the gateway learns the markets and their symbols from the reference data, and for each market writes the orders topic in its partition and reads its execution reports (its own, by a filter on `gateway_id` that the engine applies) and its market data, of which it keeps each symbol's upper band. It asks the data service of `DSE_SHARD`'s partition and hears its account events. Until a symbol's statistics have been seen its band is not known, and an order without a limit price for it is refused `exchange busy`. **Its execution reports are a stream it follows** (spec 03): numbered from 1 for this gateway in each market, a report that comes a second time is dropped, one that comes early is kept while the missing ones are asked of the engine again, and each reaches the sessions once and in order. If the engine no longer has what is missing, nothing the gateway knows of any account can be trusted: every account is let go and its sessions end (`exchange busy` over FIX); logging on again loads the account from the data service, which has every report.

## FIX 4.4

- **QuickFIX** (C++) handles the session layer: logon, heartbeats and test requests, sequence numbers, resend and gap fill, sequence reset, logout. Message stores are in memory with `ResetOnLogon=Y` (sessions are not resumable across gateway restarts, which the docs state), and logs go to the gateway's structured log, not files.
- The data dictionary is `fix-gateway/spec/FIX44.xml`, trimmed to the supported messages and fields plus custom tag `7928` (self-trade prevention).
- **Acceptor:** plain TCP on `DSE_FIX_ADDR` (default `0.0.0.0:9878`). TLS is terminated by the reverse proxy in production (spec 12); the gateway also terminates TLS itself for self-hosters without one: with `DSE_FIX_TLS_CERT` (a PEM file, the certificate and then its chain) and `DSE_FIX_TLS_KEY` (its private key, PEM) every connection to the address is TLS and none is taken in the clear. TLS 1.2 or later, with OpenSSL's default ciphers; no client certificate is asked for (a client is who its logon says); sessions are not resumed and nothing is negotiated again. The two files are read once, at start: a renewed certificate takes a restart. A gateway given only one of them, a file it cannot read, or a key that is not the certificate's does not start, and says which. A client that does not speak TLS to such a gateway is let go without an answer; a connection the gateway closes is told so in TLS (`close_notify`) after what was sent to it, so that a client can tell a logout from a cut line. Everything else about a connection (what may wait for a slow client, the second it is given to close) is as without TLS, and the limits count the bytes before encryption.
- **Dynamic sessions:** any `SenderCompID` may connect; the logon (`35=A`) must carry `553` (Username, the credential's SenderCompID, the same as the session's `49`) and `554` (Password). Credentials are checked with the data service; failure gets a `Logout` with the fixed text `invalid credentials`, rate-limited per address. `TargetCompID` must be the gateway's `DSE_FIX_COMP_ID` (default `DSE`).

Supported application messages:

| In | Out |
|---|---|
| `D` NewOrderSingle | `8` ExecutionReport (`150` = `0` new, `F` trade, `4` canceled, `5` replaced, `8` rejected, `C` expired, `D` restated for band re-pricing, `H` a trade broken) |
| `F` OrderCancelRequest | `8` or `9` OrderCancelReject |
| `G` OrderCancelReplaceRequest | `8` or `9` |
| `q` OrderMassCancelRequest (`530` = 1 by symbol, 7 all) | `r` OrderMassCancelReport |
| `AF` OrderMassStatusRequest | `8` per order (`150=I`; `912` LastRptRequested on the last) |
| `x` SecurityListRequest | `y` SecurityList |
| `V` MarketDataRequest (snapshot and snapshot+updates; `264` depth; entry types bid, offer, trade, opening, closing, high, low, VWAP, volume, imbalance) | `W` snapshot, `X` incremental refresh, `Y` reject |
| any other message of the dictionary (one only the exchange sends) | `j` BusinessMessageReject (`380=3`) |
| a message that is not in the dictionary | `3` Reject (`373=11`), QuickFIX's answer |

`ClOrdID` must be unique per session per trading day; `OrigClOrdID` refers to the latest id in a replace chain. Execution reports carry `37` OrderID (exchange id), `17` ExecID, `31`/`32` last price and quantity, `14`/`151` cumulative and leaves, `6` average price, `60` transact time (UTC, microseconds). The gateway refuses a `ClOrdID` that an open order of the session or a request not yet answered has (`duplicate client order id`); it does not look for one that an order now over had.

How a session goes (`fix_server.hpp`, `Server`):

- **QuickFIX 1.16.0's acceptors serve only sessions that their settings list**, so the connections are the gateway's own and a QuickFIX `Session` is made for each client that has logged on, and given every message from its logon on.
- **A connection's first message must be a logon** of FIX 4.4 that the dictionary accepts, within 10 s; anything else closes it without a word. Then, in this order: an address that has sent more than 10 logons in a minute is closed without a word for 15 minutes (every logon counts, good or not); `TargetCompID` other than the gateway's gets a `Logout` with `unknown TargetCompID`; `553` or `554` missing, or `553` other than `49`, gets `invalid credentials`; a `HeartBtInt` outside 5 to 300 s gets `HeartBtInt not accepted`; a credential that has a session on this gateway already gets `already logged on`. Each such `Logout` is the only message sent, numbered 1, and the connection is closed.
- **The logon is answered when the account can trade.** The data service is asked about the credential (no answer in 5 s: `Logout` with `exchange busy`), the account's session is opened (its lease taken, which tells another gateway that holds it to let go; the account and its open orders loaded), and only then does the client get its `Logon`. An order sent before that waits behind it.
- **From there QuickFIX keeps the session**: sequence numbers from 1 at every logon, heartbeats at the client's interval, a test request to a silent client and the end of the session if it stays silent, resending on request (session messages as a gap fill), a `Logout` with `MsgSeqNum too low` for a number below the expected one, a resend request for one above.
- **The gateway ends a session** with a `Logout` that says why: `account in use elsewhere` (another gateway took the account), `account closed`, `rate limit exceeded`, `exchange busy` (the lease could not be kept).
- **When a session ends**, however it does, and when the gateway stops, the account's open orders are cancelled if the credential says so (cancel on disconnect).
- **Size:** a message of more than 4,096 bytes closes the connection. Bytes that are no message are passed over, as FIX has it, until 8,192 of them have come.
- A session is told of its own orders only, under the ids it gave them: `11` is the order's `ClOrdID`, or that of the cancel or replacement the report answers with the order's in `41`. After a replacement the order goes by the replacement's `ClOrdID`.
- A cancel names its order by `OrigClOrdID`, the order's `ClOrdID` in this session. **An order the session did not place** (an earlier session's of the same account) has no `ClOrdID` that anyone still knows: a `ClOrdID` never leaves the gateway. Such an order is told by the exchange's id alone (`37`, no `11`), and a cancel names it by `37` (the exchange's number; `41` must be there, as FIX has it, and is not looked at). A cancel or replacement that names no open order of the account is answered by a cancel reject with `unknown order`, `37=NONE`. The session API itself (`Sessions`) takes a replacement by the exchange's id as it takes a cancel, and the order is then the replacing session's under the replacement's number: the web API uses that (spec 08), where a page that was loaded again has no other name for its account's orders; a FIX replacement names its order by `OrigClOrdID` only.
- **`AF`** (order mass status, `585=7` every order or `585=1` those of `55`) is answered from the data service's record with one execution report for each open order of the account: `150=I`, how the order stands (`39` `38` `14` `151` `6` `44`), `584` the request's id, `911` how many reports there are and `912=Y` on the last; under `11` if this session placed the order. With no such order the answer is one report of none (`39=8`, `103=5`, `unknown order`, `912=Y`). One request is answered at a time; if the data service does not answer in 5 s, a business reject (`380=4`, `exchange busy`). The record is a moment behind the engine: an order accepted an instant ago may not be in it yet.
- **A session is told of its account's orders that no session of now placed** as well as of its own: their fills and their end, by `37`.

How the messages are read and written (`fix_messages.hpp`; QuickFIX's messages, checked against the dictionary first):

- **The dictionary is the whole of what is taken.** A message type, a field or a value that is not in it is refused at the session level (`35=3`) by QuickFIX with its reason: selling short (`54=5`), a pegged order, a field of FIX 4.4 that an order here does not have. `1` Account, `21` HandlInst and `60` TransactTime are taken in an order and not used; `54`, `38` in a cancel and `37`, `54`, `59` in a replacement likewise: a replacement changes its order's price, stop price and quantity only, and names it by `OrigClOrdID`.
- **Prices** are decimals of at most four places (ten-thousandths of a dollar); more zeros may follow. **Quantities** are whole shares. `ExpireTime` is UTC, with or without a fraction of a second.
- **`ClOrdID`** is at most 32 characters.
- **`7928`** (self-trade prevention of this order): `N` cancel newest, `O` cancel oldest, `B` cancel both, `D` decrement and cancel; without it the account's setting. **All-or-none** is `18=G`.
- **What its type calls for**: a limit order needs `44`, a stop `99`, a stop-limit both, good-till-date `126`, a mass cancel by symbol `55`. Without it the answer is a business reject (`j`, `380=5`) naming the field. A price a market order carries is not read.
- **What cannot be an order** is answered as the exchange answers every refusal, by an execution report (`150=8`), a cancel reject or a rejected mass cancel report with the reason's words in `58`: a quantity that is not whole and more than none (`invalid quantity`), a price finer than a ten-thousandth or not more than nothing (`invalid price increment`), a symbol longer than eight characters (`unknown symbol`).
- **A value that cannot be read at all**, though the dictionary let it through (a `ClOrdID` too long, an `ExpireTime` on the thirtieth of February), is refused at the session level (`35=3`, `373=5`) naming the tag.
- **Execution reports** carry `37` the exchange's order id (`NONE` when the gateway refused the request itself), `17` `E<market>-<number>` for the engine's executions and `G<number>` for the gateway's own reports, `11` and `41` as the client wrote them, `38` `40` `44` `99` `59` of the order as it is now, `14` `151`, `6` the average price to the nearest ten-thousandth, and `60` in UTC with microseconds. A fill also has `31` `32`, `880` the trade's number (the same on both sides) and, outside a cross, `851` (`1` the order was resting, `2` it took). A restatement has `378=8`.
- **Prices are written** with at least two decimals and at most four (`99.50`, `99.125`).
- **`103` and `102`.** FIX 4.4 has numbers for few of the exchange's reasons; `58` always has the fixed words (spec 05).

  | Reason | `103` in an execution report | `102` in a cancel reject |
  |---|---|---|
  | unknown symbol | 1 | 99 |
  | market closed | 2 | 2 |
  | symbol halted, price outside bands | 0 | 2 |
  | TIF not valid in this phase | 11 | 2 |
  | order too large, insufficient buying power, insufficient shares, too many open orders | 3 | 99 |
  | unknown order | 5 | 1 (with `37=NONE` and `39=8`) |
  | duplicate client order id | 6 | 6 |
  | invalid quantity | 13 | 99 |
  | too late to cancel | 99 | 0 |
  | request pending | 99 | 3 |
  | anything else | 99 | 99 |

- **A mass cancel report** has `531` equal to `530` and `533` the number of orders cancelled, or `531=0` with `532` (`1` unknown symbol, `99` otherwise) and the words. Each order it cancels is told first, by an execution report under the order's own `ClOrdID`. The session API refuses a mass cancel as it refuses a cancel; over FIX the refusal is a mass cancel report. A mass cancel of everything goes to every market the account has orders in and is answered once, when all of them have answered, with what they cancelled between them; if one of them does not answer in time, the one answer is the refusal (`exchange busy`), and what the others cancelled has been told order by order.
- A report of a kind the gateway's build does not know (a newer engine's) is not sent.

## Order handling and pre-trade risk

On every new order or replace, before publishing to the engine:

1. Validate fields, symbol, tick, quantity, TIF against the market's current phase where the gateway can know it (the engine checks again authoritatively).
2. Limits per order: at most 1,000,000 shares and $10,000,000 notional (market orders use the far band for notional); configurable.
3. Per account: buy notional reserved against cash; sell quantity reserved against shares; at most 500 open orders; the reservations are released on cancel, expiry or fill.
4. Rate limits per session: 50 messages/s sustained with bursts of 100 for FIX, lower for the web and guests (spec 13). Excess messages are rejected with `rate limit exceeded`; a session that keeps exceeding is logged out.

How the reservations work (`risk.hpp`, `AccountRisk`):

- **An order sets aside from the moment the gateway takes it**, before the engine has it: a buy its limit price for every share still to fill, a sell the shares. An order without a limit price (market, stop) sets aside at the far band of the moment, the most it can trade at. If the engine rejects the order, it is freed.
- **There is no short selling**: a sell needs the shares, less those other sells have set aside. Shares bought can be sold at once, and the cash of a sale spent at once.
- **A fill** moves cash and shares and frees what was set aside for the part filled; a buy that fills below its limit frees the difference.
- **A replacement** is one at a time for an order (`request pending` for another while it is on its way to the engine). Until the engine answers, the order sets aside the most it could take whichever way things go: replaced at once (the new terms for what is left), or filled entirely on its old terms first and then replaced for whatever the new quantity adds. The larger of the two alone is not enough: one share at $100 replaced by ten at $10 costs no more, but the share can fill at $100 before the replacement arrives, and nine at $10 would then be open unpaid for. When the engine makes the replacement the order goes on under its new id and terms; when it refuses, the order is as it was.
- **An order the exchange changed** (its price brought to a band, its quantity cut by self-trade prevention) sets aside what it is afterwards.
- **Refusals**, in this order: `invalid quantity`; `order too large` (more than 1,000,000 shares or $10,000,000 at its reserve price); `duplicate client order id` (of an order that is open); `too many open orders` (500); `insufficient buying power` or `insufficient shares`.

**Rate limits** (`rate_limit.hpp`) are a token bucket per session: the sustained rate, and the burst that may come at once (spec 13). A message beyond it is refused with `rate limit exceeded`. A session is logged out when the messages refused since its bucket was last full number more than twice the burst; one that pauses until the bucket is full starts over.

Risk state comes from the data service at logon and is kept in the gateway, which is correct because the account's lease guarantees that only this gateway accepts its orders. **The account's open orders come with it**: when the account is loaded with orders open, the gateway tells the engine of each market they are in that they are its own now (`TAKE_ORDERS`, spec 04), and asks again every five seconds until the engine has answered. From then on their fills are told to this gateway and applied to the account, as those of its own orders are. When the lease is lost (kick or expiry) the gateway cancels nothing (orders belong to the account, not the session), stops accepting orders for the account and disconnects its sessions. **Cancel on disconnect** is a per-credential option (default on for FIX, off for the web), implemented as a mass cancel.

## Market data fan-out

The gateway subscribes to the market-data partitions its clients need, keeps a book per subscribed symbol (from snapshot + increments, with gap recovery), and fans out to sessions. Slow consumers get **conflation**: per session, per symbol, only the latest state of each level and the latest statistics are queued; trades are never conflated but a session more than 10,000 trades behind is disconnected with a reason.

How the books are kept (`books.hpp`, `Books`; `Connection` feeds them):

- The gateway reads the market data of **every market** the reference data names, not only of the symbols a client has asked for: it needs every symbol's upper band for orders without a limit price, and a book that is already there can be given to a client at once.
- **A market's stream is joined where it is.** From the first update seen, or from the update after the first snapshot when the stream has been quiet since before the gateway read it (so that the next update changes the book and does not make it anew), the updates are applied in the stream's order, each once (`dds::Follower`): one that comes early is kept (up to 16,384), the missing range is asked of the engine again, and the request is made again after a second without an answer.
- **A book is whole** from the first complete snapshot that includes every update before the one the stream was joined at; updates that came before that snapshot wait for it (up to 4,096 for a symbol; with more, a later snapshot is waited for). A snapshot with a chunk missing is not used: snapshots are sent without repair, and the next comes within the interval. Only a whole book is shown to anyone.
- **The end of a stream** that is lost shows no gap, since nothing comes after it. The engine's status says how far each market's stream has come; a stream that is still short of that after half a second asks for the rest.
- **When the engine no longer has what was missed** (`OUT_OF_WINDOW`), the stream goes on where the engine's window begins and the market's books are not whole until snapshots that reach that far have come; the engine starts a round of them for the asking (spec 03).
- **Every snapshot is also a check**: one that was made at the very update the gateway's stream is at must be the gateway's book, level for level and in its statistics. One that is not is counted, and the engine's word is taken.
- The band is taken from the statistics as they come, whether or not the book is whole.

What a FIX client is shown (`fix_market_data.hpp`, and `fix::Server` for who is told when):

- **`V`** names up to 64 symbols, a depth (`264`: 1 to 50 levels a side; `0`, the whole book, is 50) and the entry types it wants. `263=0` is answered with one `W` for each symbol and is then over; `263=1` with a `W` and then every change; `263=2` ends the request of that `MDReqID`. A book that is not whole yet (the gateway has just started, or is making it anew) is sent when it is. A session may have 64 requests open, over 256 symbols.
- **An update is the difference** between what the client was last sent of the book and the book as it is: `X` with `279` `0` for a price that is new among the levels it is shown, `1` for one that changed, `2` for one that is gone, each side from its best price. A level that comes into view because one above it went is new; one pushed out of view is deleted. With `265=0` each update is the book again (`W`) instead.
- **A client that keeps up is told of every update as it comes.** One with more than 64 KB it has not taken is told nothing until it has caught up, and then once, how to get from what it has to what is: however much happened in between, what waits for it is bounded by the depth it asked for. Trades are the exception: each is told (`269=2`, `278` its number), none merged with another, and a client that is 10,000 trades behind is logged out with `market data too far behind`.
- **A book made anew** (updates were lost for good, spec 03) is sent whole again as a `W`.
- **Entry types:** `0` bid and `1` offer (`270` `271` `346`); `2` trade; `4` the day's opening price, `5` the previous close, `7` high, `8` low, `9` VWAP to the nearest ten-thousandth, `B` volume (`271`); `A` the imbalance of the cross a call is for (`270` its indicative price, `271` the shares left over). A statistic is new when it first has a value, changed after, and deleted when it has none again. In a `W`, `2` is the last trade's price.
- **`Y`** refuses a request: `281` `0` unknown symbol, `1` the `MDReqID` is in use (or longer than 32 characters), `5` a depth beyond 50, `7` a book by order (`266=N`), `8` an entry type that is not offered; and without `281`, with the words, `unknown MDReqID`, `too many subscriptions`, `rate limit exceeded`. QuickFIX does not hold the values inside a repeating group to the dictionary, so an entry type of FIX that the exchange has none of gets the `Y`, not a session-level reject.
- **`x`** is answered with `y`: every security (`559=4`) or the one named (`559=0`), by symbol, 50 to a message, each with `55`, `107` its name, `15=USD` and `561` its round lot; `393` says how many there are in all and `893=Y` marks the last message. A symbol the exchange does not have gets `560=2` and no securities.
- Market data requests and security list requests count against the session's rate like orders.



## Configuration

`DSE_FIX_ADDR`, `DSE_FIX_COMP_ID`, `DSE_GATEWAY_MAX_ORDERS` (orders open at a time through the gateway, default 65,536; one more is refused `exchange busy`), `DSE_FIX_TLS_*`, `DSE_HTTP_ADDR` (spec 08), limits as listed above. `/health` is ready when the gateway has heard of a market; a FIX client that connects before is not answered until its account can be loaded. A client that does not take what it is sent is disconnected when a megabyte waits for it. Each gateway process picks a random 64-bit instance id at start; it routes execution reports and keys leases, so gateways need no configured identity and two instances overlapping during an update never confuse their traffic (spec 12).

## Acceptance criteria

- [x] FIX session conformance suite (`tests/fix/session`): logon variants, bad credentials, heartbeat and test request, resend request and gap fill, sequence too low, logout, garbled messages, wrong `TargetCompID`. `tests/fix/session` (23 tests, `simplefix` clients on sockets against the three built services): `test_logon.py`, `test_session.py`; and on bytes, `FixServer.*`.
- [x] Application suite: every supported message with valid and invalid variants, golden FIX output. `tests/fix/application/test_orders.py` (27 tests): every order type, time in force and instruction; each refusal with its words and `103`; cancel, replace chain, mass cancel by symbol and of everything; a trade told to both sides. The text of each message, field for field, is held by `FixMessages.*`. Market data, security list and mass status join the suite with their features.
- [x] Two clients on different gateways trade with each other; cancel and replace chains; mass cancel by symbol and all; order mass status after a gateway restart. `tests/fix/topology/test_topology.py`, `tests/fix/application/test_orders.py` (chains, mass cancel), `test_after_a_gateway_restart_a_client_finds_its_orders_is_told_their_fills_and_can_cancel_them`
- [x] Risk: random sequences of orders, fills and cancels never let reserved cash or shares go negative or exceed the balance (property test). `Risk.RandomOrdersFillsAndCancelsNeverSetAsideMoreThanTheAccountHas`: four runs of 60,000 steps (orders, partial fills at the price or better, cancels, replacements asked for, made and refused); after every step what is set aside is exactly what the open orders call for and within the account's cash and shares, cash never goes below nothing and no share is sold that is not held. It found the rule for a pending replacement above. `Risk.*` (10 more), `RateLimit.*` (3).
- [x] Conflation: a stalled consumer's queue stays bounded while a fast consumer sees every update. `FixServer.AClientThatIsBehindIsToldOnceHowToCatchUpAndAFastOneEverything` (a client that reads gets each of 1,300 updates; one that does not gets nothing, and then one message of four levels and the 500 trades), `FixServer.AClientTenThousandTradesBehindIsLoggedOutWithTheReason`. What waits for a stalled client is what it was last sent (at most its depth) and its trades; there is no queue of updates.
- [x] FIX decoder fuzzing (libFuzzer over QuickFIX's parser with our dictionary) runs in CI without findings. `fuzz_fix_decode`: any bytes are refused by QuickFIX or read into a request that is whole or has a fault; QuickFIX itself is not instrumented, so the corpus (`tests/fuzz/corpus/fix_decode`) carries one of every message.
- [x] Clients tested against: QuickFIX/J and `simplefix` (Python) in the end-to-end suite. `simplefix` 1.0.17 is the client of every suite under `tests/fix`. QuickFIX/J 3.0.2 is the client of `tests/fix/quickfixj`: a program made with it, validating against QuickFIX/J's own FIX 4.4 dictionary and not ours, logs on with `553`/`554`, asks for the security list, places an order, replaces it, asks for its orders' status, cancels, has an order for an unknown symbol refused, and logs out; a message of ours that its dictionary refused would be answered with a reject and fail the run.
