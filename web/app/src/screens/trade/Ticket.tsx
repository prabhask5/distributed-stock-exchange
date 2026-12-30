// The ticket (§ Website): buy or sell, one of the four kinds of order, how long it stands, so
// many shares. It says what the order would cost against what the account can pay before it
// is sent, why a choice is not to be had now, and what the exchange said if it refused.

import type { OrderNew } from '@dse/api';
import { useSignalEffect } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import { balances, books, me, refusal, request, stats } from '../../data/store';
import { money, quantity as shares, stand, stepPrice } from '../../format';
import { Button, Choice, Field, Select } from '../../ui';
import { whyNot, type Kind, type Stands } from './rules';
import { instrument, phase, picked } from './state';
import css from './trade.module.css';

type Side = OrderNew['side'];
type Meets = NonNullable<OrderNew['self_trade']>;
type Seen = 'all' | NonNullable<OrderNew['display']>;

const kLots = [1, 5, 10];

const kKinds = [
  { id: 'limit', name: 'Limit' },
  { id: 'market', name: 'Market' },
  { id: 'stop', name: 'Stop' },
  { id: 'stop_limit', name: 'Stop limit' },
] as const;

const kStands: readonly { id: Stands; name: string }[] = [
  { id: 'day', name: 'Day' },
  { id: 'gtc', name: 'Until cancelled' },
  { id: 'ioc', name: 'Immediate or cancel' },
  { id: 'fok', name: 'Fill or kill' },
  { id: 'at_the_open', name: 'At the open' },
  { id: 'at_the_close', name: 'At the close' },
];

const kMeets: readonly { id: Meets; name: string }[] = [
  { id: 'account', name: 'As the account is set' },
  { id: 'cancel_newest', name: 'Cancel the new order' },
  { id: 'cancel_oldest', name: 'Cancel the resting order' },
  { id: 'cancel_both', name: 'Cancel both' },
  { id: 'decrement_and_cancel', name: 'Reduce both' },
];

const kSeen: readonly { id: Seen; name: string }[] = [
  { id: 'all', name: 'All of it' },
  { id: 'iceberg', name: 'A piece at a time' },
  { id: 'hidden', name: 'Nothing' },
  { id: 'midpoint', name: 'Nothing: halfway between bid and offer' },
];

const kSeenMeans: Readonly<Record<Exclude<Seen, 'all'>, string>> = {
  iceberg: 'When a piece has traded the next one goes to the back of the queue at its price.',
  hidden: 'Everybody whose order is seen at the same price trades before it.',
  midpoint:
    'It trades in the middle between the best bid and the best offer, wherever that is, and never beyond your limit.',
};

export function Ticket() {
  const one = instrument.value;
  const [side, setSide] = useState<Side>('buy');
  const [kind, setKind] = useState<Kind>('limit');
  const [stands, setStands] = useState<Stands>('day');
  const [meets, setMeets] = useState<Meets>('account');
  const [whole, setWhole] = useState(false);
  const [seen, setSeen] = useState<Seen>('all');
  const [piece, setPiece] = useState<string>();
  const [borrow, setBorrow] = useState(false);
  // What was typed, picked or stepped to. Until then the ticket proposes the price that
  // would trade now and one round lot, so that a first order is one press away.
  const [typed, setLimit] = useState<string>();
  const [stop, setStop] = useState('');
  const [lots, setSize] = useState<string>();
  const [sending, setSending] = useState(false);
  const [fault, setFault] = useState<string>();
  const form = useRef<HTMLFormElement>(null);

  const clear = () => {
    setLimit(undefined);
    setStop('');
    setSize(undefined);
    setPiece(undefined);
    setFault(undefined);
  };
  // Another symbol is another ticket.
  useEffect(clear, [one?.symbol]);
  // What the exchange said was of the order as it was: a change to it is a new order.
  useEffect(
    () => setFault(undefined),
    [side, kind, stands, meets, whole, seen, piece, borrow, typed, stop, lots],
  );
  // A price clicked on the book: the ticket takes it, and the side that would trade with it.
  useSignalEffect(() => {
    const pick = picked.value;
    if (pick !== undefined) {
      setKind((was) => (was === 'stop_limit' ? was : 'limit'));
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
  // B and S choose the side from anywhere that is not a field; Escape clears the ticket.
  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      const target = event.target as HTMLElement | null;
      const typing = target !== null && /^(INPUT|SELECT|TEXTAREA)$/.test(target.tagName);
      if (event.metaKey || event.ctrlKey || event.altKey) {
        return;
      }
      if (event.key === 'Escape' && (!typing || form.current?.contains(target) === true)) {
        clear();
        return;
      }
      if (typing) {
        return;
      }
      const chosen =
        event.key === 'b' || event.key === 'B'
          ? 'buy'
          : event.key === 's' || event.key === 'S'
            ? 'sell'
            : undefined;
      if (chosen !== undefined) {
        event.preventDefault();
        setSide(chosen);
        form.current?.querySelector<HTMLInputElement>('input[type="text"]')?.focus();
      }
    };
    addEventListener('keydown', onKey);
    return () => removeEventListener('keydown', onKey);
  }, []);

  if (one === undefined) {
    return <section class={css.ticket} aria-label="Order ticket" aria-busy="true" />;
  }
  const now = phase.value;
  const priced = kind === 'limit' || kind === 'stop_limit';
  const stopped = kind === 'stop' || kind === 'stop_limit';
  const book = books.value[one.symbol];
  const touch = side === 'buy' ? book?.asks[0]?.price : book?.bids[0]?.price;
  const stood = stand(stats.value[one.symbol] ?? one).price;
  const limit = typed ?? touch ?? stood ?? '';
  const size = lots ?? String(one.round_lot);
  const count = Number(size);
  // What a share costs at most: the limit, or for an order without one the price it would
  // meet now.
  const at = priced ? Number(limit) : Number(stopped && stop !== '' ? stop : (touch ?? stood ?? 0));
  const notional = at * count;
  const account = balances.value;
  const held = account?.positions.find((position) => position.symbol === one.symbol);
  const free = held === undefined ? 0 : held.quantity - held.reserved;
  const power = Number(account?.buying_power ?? me.value?.cash ?? 0);
  const last = Number(stood ?? touch ?? 0);
  // Shares it owes may be bought back whatever it has, and with `borrow` an order may take money
  // and shares that are not there, as far as the exchange lends.
  const owed = Math.max(0, -(held?.quantity ?? 0));
  const lent = Number(account?.borrowing_power ?? 0);
  const short = side === 'sell' && count > free;
  // Only a limit order that waits can be hidden, and one that is all or none is not.
  const hides =
    kind === 'limit' && !whole && (stands === 'day' || stands === 'gtc' || stands === 'ioc');
  const shown: Seen =
    hides && (stands !== 'ioc' || seen === 'midpoint' || seen === 'all') ? seen : 'all';
  const pieces = Number(piece ?? one.round_lot);
  const missing = short ? (count - Math.max(0, free)) * at : notional;

  let blocked: string | undefined;
  const unfit = whyNot(stands, kind, now);
  if (!Number.isInteger(count) || count <= 0) {
    blocked = 'Enter a whole number of shares.';
  } else if (priced && !(Number(limit) > 0)) {
    blocked = 'Enter a limit price.';
  } else if (stopped && !(Number(stop) > 0)) {
    blocked = 'Enter the price at which the stop becomes an order.';
  } else if (stopped && last > 0 && side === 'buy' && Number(stop) <= last) {
    blocked = 'A buy stop waits above the last price. Below it, use a limit order.';
  } else if (stopped && last > 0 && side === 'sell' && Number(stop) >= last) {
    blocked = 'A sell stop waits below the last price. Above it, use a limit order.';
  } else if (unfit !== undefined) {
    blocked = `${kStands.find((each) => each.id === stands)?.name ?? 'That'}: ${unfit}.`;
  } else if (borrow && (short || notional > power) && count > owed && missing > lent) {
    blocked = `That is ${money(missing)}; the exchange lends you up to ${money(lent)} more.`;
  } else if (!borrow && side === 'buy' && notional > power && count > owed) {
    blocked = `That is ${money(notional)}; you have ${money(power)} to buy with.`;
  } else if (!borrow && short) {
    blocked =
      free <= 0
        ? `You have no ${one.symbol} to sell.`
        : `You have ${shares(free)} ${one.symbol} free to sell.`;
  } else if (shown === 'iceberg' && !(Number.isInteger(pieces) && pieces > 0 && pieces < count)) {
    blocked = 'The piece that is seen has to be smaller than the order.';
  } else if (kind === 'market' && now === 'halted') {
    blocked = 'Trading in this symbol is halted. A market order is refused until it resumes.';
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
      time_in_force: stands,
      quantity: count,
      ...(priced ? { price: limit } : {}),
      ...(stopped ? { stop_price: stop } : {}),
      ...(meets === 'account' ? {} : { self_trade: meets }),
      ...(whole ? { all_or_none: true } : {}),
      ...(shown === 'all' ? {} : { display: shown }),
      ...(shown === 'iceberg' ? { display_quantity: pieces } : {}),
      ...(borrow ? { borrow: true } : {}),
    })
      .catch((error: unknown) =>
        setFault(error instanceof Error ? error.message : 'The order was not sent.'),
      )
      .finally(() => setSending(false));
  };

  return (
    <section class={css.ticket} data-tour="ticket" aria-label="Order ticket">
      <form class={css.form} ref={form} onSubmit={send}>
        <Choice
          label="Side"
          chosen={side}
          onChoose={setSide}
          options={[
            { id: 'buy', name: 'Buy', tone: 'up' },
            { id: 'sell', name: 'Sell', tone: 'down' },
          ]}
        />
        <Choice label="Order type" chosen={kind} onChoose={setKind} options={kKinds} wrap />
        {stopped && (
          <Field
            label="Stop price"
            hint={last > 0 ? `last ${stood ?? touch ?? ''}` : undefined}
            value={stop}
            onInput={setStop}
            onStep={(steps) =>
              setStop(stepPrice(stop === '' ? (stood ?? limit) : stop, steps, one.ticks))
            }
          />
        )}
        {priced && (
          <Field
            label="Limit price"
            value={limit}
            onInput={setLimit}
            onStep={(steps) => setLimit(stepPrice(limit, steps, one.ticks))}
          />
        )}
        <Field
          label="Shares"
          hint={
            owed > 0 && side === 'buy'
              ? `you owe ${shares(owed)}`
              : side === 'sell'
                ? `${shares(Math.max(0, free))} free`
                : undefined
          }
          value={size}
          inputMode="numeric"
          onInput={(text) => setSize(text.replace(/[^0-9]/g, ''))}
          onStep={(steps) =>
            setSize(String(Math.max(one.round_lot, count + steps * one.round_lot)))
          }
        />
        <div class={css.lots}>
          {kLots.map((each) => (
            <Button key={each} kind="quiet" onClick={() => setSize(String(each * one.round_lot))}>
              {shares(each * one.round_lot)}
            </Button>
          ))}
        </div>
        <Select
          label="Stands"
          chosen={stands}
          onChoose={setStands}
          options={kStands.map((each) => {
            const why = whyNot(each.id, kind, now);
            return {
              id: each.id,
              name: why === undefined ? each.name : `${each.name} (${why})`,
              disabled: why !== undefined,
            };
          })}
        />
        <label class={css.check}>
          <input
            type="checkbox"
            checked={borrow}
            onChange={(event) => setBorrow(event.currentTarget.checked)}
          />
          {side === 'buy' ? 'Buy with borrowed money' : 'Sell short: shares you do not have'}
        </label>
        {borrow && (
          <p class={css.lends}>
            {side === 'buy'
              ? 'You can lose more than you put in. If your account is worth too little for what it owes, the exchange sells for you.'
              : 'You borrow the shares, sell them, and have to buy them back. If the price rises you lose, and there is no limit to it.'}
          </p>
        )}
        <details class={css.more}>
          <summary>More</summary>
          <div>
            <label class={css.check}>
              <input
                type="checkbox"
                checked={whole}
                onChange={(event) => setWhole(event.currentTarget.checked)}
              />
              All or none: never filled in part
            </label>
            <Select
              label="Others see"
              chosen={shown}
              onChoose={setSeen}
              options={kSeen.map((each) => ({
                ...each,
                disabled:
                  each.id !== 'all' && (!hides || (stands === 'ioc' && each.id !== 'midpoint')),
              }))}
            />
            {shown === 'iceberg' && (
              <Field
                label="Shares seen at a time"
                value={piece ?? String(one.round_lot)}
                inputMode="numeric"
                onInput={(text) => setPiece(text.replace(/[^0-9]/g, ''))}
                onStep={(steps) =>
                  setPiece(String(Math.max(one.round_lot, pieces + steps * one.round_lot)))
                }
              />
            )}
            {shown !== 'all' && <p class={css.means}>{kSeenMeans[shown]}</p>}
            <Select
              label="If it meets your own order"
              chosen={meets}
              onChoose={setMeets}
              options={kMeets}
            />
          </div>
        </details>
        <dl class={css.sums}>
          <div>
            <dt>{priced ? 'Order value' : 'About'}</dt>
            <dd>{notional > 0 ? money(notional) : '–'}</dd>
          </div>
          <div>
            <dt>{borrow ? 'You may borrow for' : 'Buying power'}</dt>
            <dd>{money(borrow ? lent : power)}</dd>
          </div>
        </dl>
        <Button kind={side} wide type="submit" disabled={blocked !== undefined || sending}>
          {side === 'buy' ? 'Buy' : borrow && short ? 'Sell short' : 'Sell'}{' '}
          {Number.isInteger(count) && count > 0 ? shares(count) : ''} {one.symbol}
        </Button>
        <p class={css.ticketSays} role="status">
          {fault !== undefined ? <span class={css.refused}>{fault}</span> : blocked}
        </p>
        <p class={css.keys} aria-hidden="true">
          <kbd>B</kbd> buy <kbd>S</kbd> sell <kbd>Enter</kbd> send <kbd>Esc</kbd> clear
        </p>
      </form>
    </section>
  );
}
