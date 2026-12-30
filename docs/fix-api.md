# Trading over FIX

The gateway takes FIX 4.4 clients on `DSE_FIX_ADDR` (default port 9878). Any FIX engine works; the tests use QuickFIX/J and Python's `simplefix`. This page is what a client needs to know. [The gateway's page](architecture/gateway.md) has every case, and [`fix-gateway/spec/FIX44.xml`](../fix-gateway/spec/FIX44.xml) is the data dictionary: a message, field or value that is not in it is refused.

## A credential

A credential is made over the web API, for the account that asks, and its password is shown once. This makes a guest account and a credential for it:

```bash
json=(-H 'Origin: http://localhost:8080' -H 'Content-Type: application/json')
session=$(curl -si -X POST "${json[@]}" -d '{}' http://localhost:8080/api/v1/auth/guest | sed -n 's/^[Ss]et-[Cc]ookie: \([^;]*\).*/\1/p')
curl -s -X POST "${json[@]}" -H "Cookie: $session" -d '{"label":"my bot"}' http://localhost:8080/api/v1/credentials/fix
```

The session in the cookie is that account from then on: a browser that has it sees the same orders. `POST /api/v1/credentials/tokens` makes a token for the [web API](http-api.md) in the same way.

## Connecting

| Setting | Value |
|---|---|
| `BeginString` | `FIX.4.4` |
| `SenderCompID` (49) | The credential's `name`, such as `DSE-K7Q2M9XA4T` |
| `TargetCompID` (56) | `DSE`, or the gateway's `DSE_FIX_COMP_ID` |
| `Username` (553) | The same as `SenderCompID` |
| `Password` (554) | The credential's `secret` |
| `HeartBtInt` (108) | 5 to 300 seconds |
| `ResetSeqNumFlag` (141) | `Y` |

Sequence numbers start at 1 at every logon: a session is not resumed. The logon is answered when the account is ready to trade. A logon that is turned away gets a `Logout` that says why (`invalid credentials`, `already logged on`, `unknown TargetCompID`).

The connection is plain TCP unless the gateway has a certificate (`DSE_FIX_TLS_CERT`, `DSE_FIX_TLS_KEY`) or stands behind a proxy that has one. Do not send a password over an open network without TLS.

A credential has one session at a time. The account's other credentials, and the website, can be used beside it. Unless the credential was made without it, **the account's open orders are cancelled when the session ends**.

## Messages

| You send | You get |
|---|---|
| `D` New order | `8` Execution report: `150=0` accepted, `F` traded, `4` cancelled, `C` expired, `8` rejected, `D` moved to the price band |
| `F` Cancel | `8` with `150=4`, or `9` Cancel reject |
| `G` Cancel/replace | `8` with `150=5`, or `9` |
| `q` Mass cancel (`530=1` one symbol, `7` all) | `8` for each order, then `r` with the count |
| `AF` Status of open orders (`585=7` all, `1` one symbol) | `8` with `150=I` for each; `912=Y` on the last |
| `x` Security list | `y`, 50 securities a message; `893=Y` on the last |
| `V` Market data | `W` the book, then `X` its changes; `Y` if refused |

### An order

```
35=D  11=my-1  55=QUILO  54=1  38=100  40=2  44=48.50  59=0  60=20261202-14:30:00
```

| Field | Values |
|---|---|
| `ClOrdID` (11) | Yours, at most 32 characters, not one that an open order has |
| `Side` (54) | `1` buy, `2` sell, `5` sell short: shares you do not have, and have to buy back. Reports say `2` |
| `CashMargin` (544) | `2` to buy with borrowed money; `1`, or nothing, to spend only what you have |
| `OrderQty` (38) | Whole shares |
| `OrdType` (40) | `1` market, `2` limit, `3` stop, `4` stop limit |
| `Price` (44), `StopPx` (99) | At most four decimals; needed where the type needs them |
| `TimeInForce` (59) | `0` day, `1` GTC, `2` at the open, `3` IOC, `4` FOK, `6` GTD (with `126`), `7` at the close |
| `ExecInst` (18) | `G` all or none, `M` unseen in the middle of the spread |
| `MaxFloor` (111) | The shares that others see at a time; `0` for an order that nobody sees |
| `7928` | If it would meet your own order: `N` cancel the newest, `O` the oldest, `B` both, `D` decrement and cancel |

What these do is in [the market rules](market-rules.md).

A trade is told with what it cost: `Commission` (12), in dollars for the whole trade (`13=3`), below zero when you waited in the book and are paid for it. `LastLiquidityInd` (851) says which: `1` waited, `2` took. The money moves in the night.

A cancel or replacement names its order by `OrigClOrdID` (41), the latest id in its chain. An order that an earlier session placed has no `ClOrdID` any more: it is told to you by `OrderID` (37), and a cancel names it by that.

### When something is refused

`Text` (58) always has the reason in the fixed words of [the market rules](market-rules.md#when-an-order-is-refused). `103` and `102` carry the closest number FIX has. A field that an order's type needs and does not have gets a business reject (`j`) that names it.

### Market data

`V` takes up to 64 symbols, a depth from 1 to 50 levels (`264`), and `263=0` for the book once or `1` for the book and its changes. A client that falls behind is not sent every step: when it has caught up it is told once how to get from what it has to what is. Trades are never merged, and a client 10,000 trades behind is logged out.

## Limits

| Limit | Value |
|---|---|
| Messages | 50 a second, 100 at once |
| Open orders | 500 an account |
| One order | 1,000,000 shares and $10,000,000 |
| Message size | 4,096 bytes |
| Logons | 10 a minute from one address, then none for 15 minutes |

A message beyond the rate is refused with `rate limit exceeded`; a client that goes on is logged out.
