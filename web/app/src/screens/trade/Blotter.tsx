// The blotter (§ Website): what the account has open (to change or cancel, one or many), what
// it traded, every order it ever sent, and what it holds.

import type { Orders } from '@dse/api';
import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import {
  balances,
  fills,
  instruments,
  me,
  orders,
  request,
  stats,
  type OpenOrder,
} from '../../data/store';
import { clock, money, price, quantity, stand, stepPrice } from '../../format';
import { go } from '../../router';
import { Button, Empty, Field, Last, Tabs } from '../../ui';
import { placeAfter } from './rules';
import { instrument } from './state';
import css from './trade.module.css';

type Tab = 'orders' | 'fills' | 'history' | 'positions';

const kTypes: Record<string, string> = {
  limit: 'Limit',
  market: 'Market',
  stop: 'Stop',
  stop_limit: 'Stop limit',
};
const kStatuses: Record<string, string> = {
  open: 'Open',
  partially_filled: 'Part filled',
  filled: 'Filled',
  canceled: 'Cancelled',
  rejected: 'Refused',
  expired: 'Expired',
};

function Side({ side }: { side: 'buy' | 'sell' }) {
  return (
    <span class={side === 'buy' ? css.bought : css.sold}>{side === 'buy' ? 'Buy' : 'Sell'}</span>
  );
}

function cancel(order: OpenOrder): void {
  if (order.order_id !== undefined) {
    // What becomes of it comes back as a report, and the row goes with it.
    void request({ type: 'order.cancel', order_id: order.order_id }).catch(() => undefined);
  }
}

/** An open order being changed: its price and size, and what the change does to its place. */
function Change({ order, onDone }: { order: OpenOrder; onDone: () => void }) {
  const [limit, setLimit] = useState(order.price ?? '');
  const [size, setSize] = useState(String(order.quantity));
  const [fault, setFault] = useState<string>();
  const ticks = instruments.value.find((one) => one.symbol === order.symbol)?.ticks ?? [];
  const lot = instruments.value.find((one) => one.symbol === order.symbol)?.round_lot ?? 100;
  const count = Number(size);
  const priced = order.price !== undefined;
  const same = count === order.quantity && (!priced || Number(limit) === Number(order.price));
  const valid = Number.isInteger(count) && count > 0 && (!priced || Number(limit) > 0);
  const place = placeAfter(order, { price: priced ? limit : undefined, quantity: count });
  const save = (event: Event) => {
    event.preventDefault();
    if (!valid || same || order.order_id === undefined) {
      return;
    }
    request({
      type: 'order.replace',
      order_id: order.order_id,
      quantity: count,
      ...(priced ? { price: limit } : {}),
      ...(order.stop_price === undefined ? {} : { stop_price: order.stop_price }),
    })
      .then(onDone)
      .catch((error: unknown) =>
        setFault(error instanceof Error ? error.message : 'The change was not sent.'),
      );
  };
  return (
    <tr class={css.changing}>
      <td colSpan={8}>
        <form
          class={css.change}
          onSubmit={save}
          aria-label={`Change ${order.side} ${order.symbol}`}
        >
          <span>
            <Side side={order.side} /> {order.symbol}
          </span>
          {priced && (
            <Field
              label="Price"
              value={limit}
              onInput={setLimit}
              onStep={(steps) => setLimit(stepPrice(limit, steps, ticks))}
            />
          )}
          <Field
            label="Shares"
            value={size}
            inputMode="numeric"
            onInput={(text) => setSize(text.replace(/[^0-9]/g, ''))}
            onStep={(steps) => setSize(String(Math.max(lot, count + steps * lot)))}
          />
          <p class={css.place} role="status">
            {fault !== undefined ? (
              <span class={css.refused}>{fault}</span>
            ) : same || !valid ? (
              'A lower size at the same price keeps its place in the queue.'
            ) : place === 'kept' ? (
              'Keeps its place in the queue.'
            ) : (
              'Goes to the back of the queue at its price.'
            )}
          </p>
          <Button kind="primary" type="submit" disabled={!valid || same}>
            Change order
          </Button>
          <Button kind="quiet" onClick={onDone}>
            Keep as it is
          </Button>
        </form>
      </td>
    </tr>
  );
}

function OpenOrders() {
  const open = [...orders.value.values()].reverse();
  const [changing, setChanging] = useState<string>();
  const here = instrument.value?.symbol;
  if (open.length === 0) {
    return (
      <Empty>
        No open orders. An order that does not trade at once rests here until it does or you cancel
        it.
      </Empty>
    );
  }
  const several = (which: (order: OpenOrder) => boolean) => open.filter(which).forEach(cancel);
  return (
    <>
      <div class={css.many} role="group" aria-label="Cancel several orders">
        <Button
          kind="quiet"
          onClick={() => void request({ type: 'order.mass_cancel' }).catch(() => undefined)}
        >
          Cancel all
        </Button>
        {here !== undefined && open.some((order) => order.symbol === here) && (
          <>
            <Button
              kind="quiet"
              onClick={() =>
                void request({ type: 'order.mass_cancel', symbol: here }).catch(() => undefined)
              }
            >
              Cancel all {here}
            </Button>
            {/* The exchange cancels by account or by symbol; a side of a symbol is its orders one by one. */}
            <Button
              kind="quiet"
              onClick={() => several((order) => order.symbol === here && order.side === 'buy')}
            >
              Cancel {here} buys
            </Button>
            <Button
              kind="quiet"
              onClick={() => several((order) => order.symbol === here && order.side === 'sell')}
            >
              Cancel {here} sells
            </Button>
          </>
        )}
      </div>
      <table class={css.table}>
        <thead>
          <tr>
            <th>Time</th>
            <th>Symbol</th>
            <th>Side</th>
            <th>Type</th>
            <th class={css.number}>Price</th>
            <th class={css.number}>Shares</th>
            <th class={css.number}>Filled</th>
            <th>
              <span class="quiet">Actions</span>
            </th>
          </tr>
        </thead>
        <tbody>
          {open.map((order) =>
            order.order_id === changing ? (
              <Change key={order.order_id} order={order} onDone={() => setChanging(undefined)} />
            ) : (
              <tr key={order.order_id}>
                <td>{clock(order.time)}</td>
                <td>{order.symbol}</td>
                <td>
                  <Side side={order.side} />
                </td>
                <td>{kTypes[order.order_type]}</td>
                <td class={css.number}>
                  {order.stop_price !== undefined && (
                    <span class={css.stopAt}>stop {price(order.stop_price)} </span>
                  )}
                  {order.price === undefined
                    ? order.stop_price === undefined
                      ? 'Market'
                      : ''
                    : price(order.price)}
                </td>
                <td class={css.number}>{quantity(order.quantity)}</td>
                <td class={css.number}>{quantity(order.filled)}</td>
                <td class={`${css.number} ${css.does}`}>
                  <Button
                    kind="quiet"
                    aria-label={`Change ${order.side} ${order.quantity} ${order.symbol} at ${price(order.price)}`}
                    onClick={() => setChanging(order.order_id)}
                  >
                    Change
                  </Button>
                  <Button
                    kind="quiet"
                    aria-label={`Cancel ${order.side} ${order.quantity} ${order.symbol} at ${price(order.price)}`}
                    onClick={() => cancel(order)}
                  >
                    Cancel
                  </Button>
                </td>
              </tr>
            ),
          )}
        </tbody>
      </table>
    </>
  );
}

function Fills() {
  const done = fills.value;
  if (done.length === 0) {
    return (
      <Empty>
        No fills since this page was opened. Every order and what became of it is under History.
      </Empty>
    );
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Time</th>
          <th>Symbol</th>
          <th>Side</th>
          <th class={css.number}>Price</th>
          <th class={css.number}>Shares</th>
          <th class={css.number}>Value</th>
        </tr>
      </thead>
      <tbody>
        {done.map((fill) => (
          <tr key={fill.exec_id}>
            <td>{clock(fill.time)}</td>
            <td>{fill.symbol}</td>
            <td>
              <Side side={fill.side} />
            </td>
            <td class={css.number}>{price(fill.last_price)}</td>
            <td class={css.number}>{quantity(fill.last_quantity ?? 0)}</td>
            <td class={css.number}>
              {money(Number(fill.last_price ?? 0) * (fill.last_quantity ?? 0))}
            </td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

/** Every order of the account as the exchange has it, newest first: asked for when looked at. */
function History() {
  const [rows, setRows] = useState<Orders['orders']>();
  const [failed, setFailed] = useState(false);
  // What is open or filled changes it.
  const changes = `${orders.value.size}/${fills.value.length}`;
  useEffect(() => {
    let gone = false;
    api
      .everyOrder()
      .then((answer) => !gone && setRows(answer.orders))
      .catch(() => !gone && setFailed(true));
    return () => {
      gone = true;
    };
  }, [changes]);
  if (failed && rows === undefined) {
    return (
      <Empty>
        The order history could not be loaded. It is asked for again when an order changes.
      </Empty>
    );
  }
  if (rows === undefined) {
    return <Empty>Loading your orders…</Empty>;
  }
  if (rows.length === 0) {
    return <Empty>No orders yet.</Empty>;
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Time</th>
          <th>Symbol</th>
          <th>Side</th>
          <th>Type</th>
          <th class={css.number}>Price</th>
          <th class={css.number}>Shares</th>
          <th class={css.number}>Filled</th>
          <th>Status</th>
        </tr>
      </thead>
      <tbody>
        {rows.map((order) => (
          <tr key={order.order_id ?? order.exec_id}>
            <td>{clock(order.time)}</td>
            <td>{order.symbol}</td>
            <td>
              <Side side={order.side} />
            </td>
            <td>{kTypes[order.order_type]}</td>
            <td class={css.number}>{order.price === undefined ? '–' : price(order.price)}</td>
            <td class={css.number}>{quantity(order.quantity)}</td>
            <td class={css.number}>
              {quantity(order.filled)}
              {order.average_price !== undefined && (
                <span class={css.stopAt}> at {price(order.average_price)}</span>
              )}
            </td>
            <td>{kStatuses[order.status] ?? order.status}</td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

function Positions() {
  const held = balances.value?.positions ?? [];
  if (held.length === 0) {
    return <Empty>No shares held. Cash: {money(balances.value?.cash ?? me.value?.cash)}.</Empty>;
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Symbol</th>
          <th class={css.number}>Shares</th>
          <th class={css.number}>Average cost</th>
          <th class={css.number}>Last</th>
          <th class={css.number}>Value</th>
          <th class={css.number}>Gain</th>
        </tr>
      </thead>
      <tbody>
        {held.map((position) => {
          const at = stand(stats.value[position.symbol]);
          const last = at.price;
          const value = last === undefined ? undefined : Number(last) * position.quantity;
          const cost =
            position.average_cost === undefined
              ? undefined
              : Number(position.average_cost) * position.quantity;
          const gain = value === undefined || cost === undefined ? undefined : value - cost;
          return (
            <tr key={position.symbol}>
              <td>
                <button type="button" class={css.link} onClick={() => go(`/s/${position.symbol}`)}>
                  {position.symbol}
                </button>
              </td>
              <td class={css.number}>{quantity(position.quantity)}</td>
              <td class={css.number}>{price(position.average_cost)}</td>
              <td class={css.number}>
                <Last at={at} />
              </td>
              <td class={css.number}>{money(value)}</td>
              <td
                class={`${css.number} ${gain === undefined || gain === 0 ? '' : gain > 0 ? css.bought : css.sold}`}
              >
                {gain === undefined ? '–' : `${gain > 0 ? '+' : ''}${money(gain)}`}
              </td>
            </tr>
          );
        })}
      </tbody>
    </table>
  );
}

export function Blotter() {
  const [tab, setTab] = useState<Tab>('orders');
  return (
    <section data-tour="blotter" class={css.blotter} aria-label="Your orders and positions">
      <Tabs
        label="Your orders and positions"
        chosen={tab}
        onChoose={setTab}
        tabs={[
          { id: 'orders', name: 'Open orders', count: orders.value.size },
          { id: 'fills', name: 'Fills', count: fills.value.length },
          { id: 'history', name: 'History' },
          { id: 'positions', name: 'Positions', count: balances.value?.positions.length ?? 0 },
        ]}
      />
      <div class={css.blotterBody} role="tabpanel">
        {tab === 'orders' && <OpenOrders />}
        {tab === 'fills' && <Fills />}
        {tab === 'history' && <History />}
        {tab === 'positions' && <Positions />}
      </div>
    </section>
  );
}
