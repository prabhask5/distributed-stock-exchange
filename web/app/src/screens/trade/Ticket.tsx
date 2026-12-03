// The ticket (spec 09): buy or sell, at a price or at the market, so many shares. It says
// what the order would cost against what the account can pay before it is sent, and what
// the exchange said if it refused.

import { useSignalEffect } from '@preact/signals';
import { useEffect, useState } from 'preact/hooks';
import { balances, books, me, refusal, request } from '../../data/store';
import { money, quantity as shares, stepPrice } from '../../format';
import { Button, Choice, Field } from '../../ui';
import { instrument, phase, picked } from './state';
import css from './trade.module.css';

type Side = 'buy' | 'sell';
type Kind = 'limit' | 'market';

const kLots = [1, 5, 10];

export function Ticket() {
  const one = instrument.value;
  const [side, setSide] = useState<Side>('buy');
  const [kind, setKind] = useState<Kind>('limit');
  // What was typed, picked or stepped to. Until then the ticket proposes the price that
  // would trade now and one round lot, so that a first order is one press away.
  const [typed, setLimit] = useState<string>();
  const [lots, setSize] = useState<string>();
  const [sending, setSending] = useState(false);
  const [fault, setFault] = useState<string>();

  // Another symbol is another ticket.
  useEffect(() => {
    setLimit(undefined);
    setSize(undefined);
    setFault(undefined);
  }, [one?.symbol]);
  // A price clicked on the book: the ticket takes it, and the side that would trade with it.
  useSignalEffect(() => {
    const pick = picked.value;
    if (pick !== undefined) {
      setKind('limit');
      setLimit(pick.price);
      setSide(pick.side);
      setFault(undefined);
      picked.value = undefined;
    }
  });
  // What the exchange refused after taking the request.
  useSignalEffect(() => {
    const refused = refusal.value;
    if (refused !== undefined && refused.exec_type === 'rejected') {
      setFault(refused.text ?? refused.reason ?? 'The exchange refused the order.');
    }
  });

  if (one === undefined) {
    return <section class={css.ticket} aria-label="Order ticket" aria-busy="true" />;
  }
  const book = books.value[one.symbol];
  const touch = side === 'buy' ? book?.asks[0]?.price : book?.bids[0]?.price;
  const limit = typed ?? touch ?? one.last ?? '';
  const size = lots ?? String(one.round_lot);
  const count = Number(size);
  const at = kind === 'limit' ? Number(limit) : Number(touch ?? one.last ?? 0);
  const notional = at * count;
  const account = balances.value;
  const held = account?.positions.find((position) => position.symbol === one.symbol);
  const free = held === undefined ? 0 : held.quantity - held.reserved;
  const power = Number(account?.buying_power ?? me.value?.cash ?? 0);

  let blocked: string | undefined;
  if (!Number.isInteger(count) || count <= 0) {
    blocked = 'Enter a whole number of shares.';
  } else if (kind === 'limit' && !(Number(limit) > 0)) {
    blocked = 'Enter a limit price.';
  } else if (side === 'buy' && notional > power) {
    blocked = `That is ${money(notional)}; you have ${money(power)} to buy with.`;
  } else if (side === 'sell' && count > free) {
    blocked =
      free === 0
        ? `You have no ${one.symbol} to sell.`
        : `You have ${shares(free)} ${one.symbol} free to sell.`;
  } else if (kind === 'market' && phase.value !== 'continuous') {
    blocked = 'A market order needs the market to be open. Use a limit order until then.';
  }

  const send = (event: Event) => {
    event.preventDefault();
    if (blocked !== undefined || sending) {
      return;
    }
    setSending(true);
    setFault(undefined);
    refusal.value = undefined;
    request({
      type: 'order.new',
      symbol: one.symbol,
      side,
      order_type: kind,
      time_in_force: 'day',
      quantity: count,
      ...(kind === 'limit' ? { price: limit } : {}),
    })
      .catch((error: unknown) =>
        setFault(error instanceof Error ? error.message : 'The order was not sent.'),
      )
      .finally(() => setSending(false));
  };

  return (
    <section class={css.ticket} aria-label="Order ticket">
      <form class={css.form} onSubmit={send}>
        <Choice
          label="Side"
          chosen={side}
          onChoose={setSide}
          options={[
            { id: 'buy', name: 'Buy', tone: 'up' },
            { id: 'sell', name: 'Sell', tone: 'down' },
          ]}
        />
        <Choice
          label="Order type"
          chosen={kind}
          onChoose={setKind}
          options={[
            { id: 'limit', name: 'Limit' },
            { id: 'market', name: 'Market' },
          ]}
        />
        {kind === 'limit' && (
          <Field
            label="Limit price"
            value={limit}
            onInput={setLimit}
            onStep={(steps) => setLimit(stepPrice(limit, steps, one.ticks))}
          />
        )}
        <Field
          label="Shares"
          hint={side === 'sell' ? `${shares(free)} free` : undefined}
          value={size}
          inputMode="numeric"
          onInput={(typed) => setSize(typed.replace(/[^0-9]/g, ''))}
          onStep={(steps) =>
            setSize(String(Math.max(one.round_lot, count + steps * one.round_lot)))
          }
        />
        <div class={css.lots}>
          {kLots.map((lots) => (
            <Button key={lots} kind="quiet" onClick={() => setSize(String(lots * one.round_lot))}>
              {shares(lots * one.round_lot)}
            </Button>
          ))}
        </div>
        <dl class={css.sums}>
          <div>
            <dt>{kind === 'limit' ? 'Order value' : 'About'}</dt>
            <dd>{notional > 0 ? money(notional) : '–'}</dd>
          </div>
          <div>
            <dt>Buying power</dt>
            <dd>{money(power)}</dd>
          </div>
        </dl>
        <Button kind={side} wide type="submit" disabled={blocked !== undefined || sending}>
          {side === 'buy' ? 'Buy' : 'Sell'}{' '}
          {Number.isInteger(count) && count > 0 ? shares(count) : ''} {one.symbol}
        </Button>
        <p class={css.ticketSays} role="status">
          {fault !== undefined ? <span class={css.refused}>{fault}</span> : blocked}
        </p>
      </form>
    </section>
  );
}
