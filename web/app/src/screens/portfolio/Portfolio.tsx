// The portfolio (§ Website): what the account is worth and how it got there. Cash, buying
// power, equity, the day's and the whole gain; the positions with their cost and what they
// gained; every execution, a page at a time, to read or to take away as CSV; the reset, and
// what an order does by default when it meets the account's own.

import type { Account, AccountHistory, AccountView, Executions } from '@dse/api';
import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { balances, fills, me, reset, setSelfTrade, stats, want } from '../../data/store';
import { clock, money, price, quantity, ratio, stand } from '../../format';
import { follow } from '../../router';
import { Button, Dialog, Empty, Last, Select, tone } from '../../ui';
import { Logo } from '../../ui/Logo';
import { Fortune } from '../firms/Fortune';
import css from './portfolio.module.css';

/** What every account starts with (§ Product). */
const kStart = 100_000;

type Report = Executions['executions'][number];

const kMeets: readonly { id: AccountView['self_trade']; name: string }[] = [
  { id: 'cancel_newest', name: 'Cancel the new order' },
  { id: 'cancel_oldest', name: 'Cancel the resting order' },
  { id: 'cancel_both', name: 'Cancel both' },
  { id: 'decrement_and_cancel', name: 'Reduce both' },
];

const kKinds: Record<string, string> = {
  accepted: 'Accepted',
  trade: 'Fill',
  canceled: 'Cancelled',
  replaced: 'Changed',
  rejected: 'Refused',
  expired: 'Expired',
  restated: 'Restated',
  cancel_rejected: 'Cancel refused',
  trade_break: 'Fill broken',
};

/** A page of the account's reports about its orders: that a "cancel all" is done is about none. */
async function ofOrders(before?: string): Promise<Executions> {
  const page = await api.executions(before);
  return {
    ...page,
    executions: page.executions.filter((report) => report.exec_type !== 'mass_cancel_done'),
  };
}

/** A field of CSV: quoted when it must be. */
function field(value: string | number | undefined): string {
  const text = value === undefined ? '' : String(value);
  return /[",\n]/.test(text) ? `"${text.replaceAll('"', '""')}"` : text;
}

/** The account's executions as CSV, every page of them, oldest first. */
async function executionsCsv(): Promise<string> {
  const rows: Report[] = [];
  let before: string | undefined;
  do {
    const page = await ofOrders(before);
    rows.push(...page.executions);
    before = page.next;
  } while (before !== undefined);
  const header = [
    'time',
    'symbol',
    'side',
    'type',
    'order_id',
    'exec_id',
    'price',
    'quantity',
    'last_price',
    'last_quantity',
    'status',
  ];
  const lines = rows
    .reverse()
    .map((row) =>
      [
        row.time,
        row.symbol,
        row.side,
        row.exec_type,
        row.order_id,
        row.exec_id,
        row.price,
        row.quantity,
        row.last_price,
        row.last_quantity,
        row.status,
      ]
        .map(field)
        .join(','),
    );
  return `${[header.join(','), ...lines].join('\n')}\n`;
}

function Figure({
  label,
  value,
  direction,
}: {
  label: string;
  value: string;
  direction?: 'up' | 'down' | 'flat' | undefined;
}) {
  return (
    <div class={css.figure}>
      <dt>{label}</dt>
      <dd class={tone(direction)}>{value}</dd>
    </div>
  );
}

function signed(amount: number): string {
  return amount > 0 ? `+${money(amount)}` : money(amount);
}

function direction(amount: number | undefined): 'up' | 'down' | 'flat' | undefined {
  return amount === undefined ? undefined : amount > 0 ? 'up' : amount < 0 ? 'down' : 'flat';
}

function History() {
  const [rows, setRows] = useState<Report[]>();
  const [next, setNext] = useState<string>();
  const [failed, setFailed] = useState(false);
  const [saving, setSaving] = useState(false);
  const changes = fills.value.length;
  useEffect(() => {
    let gone = false;
    ofOrders()
      .then((page) => {
        if (!gone) {
          setRows(page.executions);
          setNext(page.next);
        }
      })
      .catch(() => !gone && setFailed(true));
    return () => {
      gone = true;
    };
  }, [changes]);
  const more = () => {
    if (next !== undefined) {
      void ofOrders(next).then((page) => {
        setRows((had) => [...(had ?? []), ...page.executions]);
        setNext(page.next);
      });
    }
  };
  const save = () => {
    setSaving(true);
    executionsCsv()
      .then((text) => {
        const link = document.createElement('a');
        link.href = URL.createObjectURL(new Blob([text], { type: 'text/csv' }));
        link.download = 'executions.csv';
        link.click();
        URL.revokeObjectURL(link.href);
      })
      .finally(() => setSaving(false));
  };
  return (
    <section class={css.part} aria-labelledby="executions">
      <header class={css.partHead}>
        <h2 id="executions">Executions</h2>
        <Button
          kind="quiet"
          onClick={save}
          disabled={saving || rows === undefined || rows.length === 0}
        >
          {saving ? 'Preparing CSV…' : 'Download CSV'}
        </Button>
      </header>
      {rows === undefined ? (
        <Empty>{failed ? 'The executions could not be loaded.' : 'Loading the executions…'}</Empty>
      ) : rows.length === 0 ? (
        <Empty>Nothing yet. Every order you send and what becomes of it is listed here.</Empty>
      ) : (
        <>
          <table class={css.table}>
            <thead>
              <tr>
                <th>Time</th>
                <th>Symbol</th>
                <th>Side</th>
                <th>What</th>
                <th class={css.number}>Price</th>
                <th class={css.number}>Shares</th>
              </tr>
            </thead>
            <tbody>
              {rows.map((row) => (
                <tr key={row.exec_id}>
                  <td>{clock(row.time)}</td>
                  <td>{row.symbol}</td>
                  <td class={row.side === 'buy' ? css.up : css.down}>
                    {row.side === 'buy' ? 'Buy' : 'Sell'}
                  </td>
                  <td>{kKinds[row.exec_type] ?? row.exec_type}</td>
                  <td class={css.number}>
                    {price(row.exec_type === 'trade' ? row.last_price : row.price)}
                  </td>
                  <td class={css.number}>
                    {quantity(row.exec_type === 'trade' ? (row.last_quantity ?? 0) : row.quantity)}
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
          {next !== undefined && (
            <Button kind="quiet" onClick={more}>
              Show older
            </Button>
          )}
        </>
      )}
    </section>
  );
}

/** What the account has made, day by day, as the traders' pages have it of a trader. */
function OverTime({ value }: { value: AccountHistory | undefined }) {
  // An account that has not traded has no line yet.
  return value === undefined || value.history.length === 0 ? null : (
    <Fortune made={value.made} history={value.history} who="you" />
  );
}

/** What it owes, and how far it is from having positions closed for it. */
function Owes({ margin }: { margin: NonNullable<Account['margin']> }) {
  const spare = Number(margin.worth) - Number(margin.needed);
  const close = spare < Number(margin.needed) * 0.2;
  return (
    <p class={close ? `${css.note} ${css.warning}` : css.note} role={close ? 'alert' : undefined}>
      {Number(margin.borrowed) > 0 && <>You have borrowed {money(margin.borrowed)}. </>}
      {Number(margin.owed) > 0 && <>You owe shares worth {money(margin.owed)}. </>}
      Your account is worth {money(margin.worth)} and must stay above {money(margin.needed)}. Below
      that, the exchange sells or buys back for you.
    </p>
  );
}

function Reset() {
  const [asking, setAsking] = useState(false);
  const [busy, setBusy] = useState(false);
  const [fault, setFault] = useState<string>();
  const confirm = () => {
    setBusy(true);
    setFault(undefined);
    reset()
      .then(() => setAsking(false))
      .catch((error: unknown) =>
        setFault(error instanceof Error ? error.message : 'The account was not reset.'),
      )
      .finally(() => setBusy(false));
  };
  return (
    <>
      <Button onClick={() => setAsking(true)}>Reset the account</Button>
      {asking && (
        <Dialog title="Reset the account" onClose={() => setAsking(false)}>
          <div class={css.ask}>
            <h2>Start again with {money(kStart)}?</h2>
            <p>
              Your open orders are cancelled and your shares are gone. Your executions stay in the
              history.
            </p>
            <div class={css.choices}>
              <Button kind="primary" disabled={busy} onClick={confirm}>
                {busy ? 'Resetting…' : 'Reset'}
              </Button>
              <Button kind="quiet" onClick={() => setAsking(false)}>
                Keep the account as it is
              </Button>
            </div>
            {fault !== undefined && <p role="alert">{fault}</p>}
          </div>
        </Dialog>
      )}
    </>
  );
}

export function Portfolio() {
  const who = me.value;
  const account = balances.value;
  const held = account?.positions ?? who?.positions ?? [];
  const symbols = held.map((position) => position.symbol).join(',');
  useEffect(() => {
    document.title = 'DSE - Portfolio';
    return want([
      ...(symbols === '' ? [] : symbols.split(',').map((symbol) => `stats:${symbol}`)),
      'account',
    ]);
  }, [symbols]);

  const { value: past } = usePolled(
    () => (me.value ? api.accountHistory() : Promise.resolve(undefined)),
    who?.account.name,
    60_000,
  );

  if (who === undefined) {
    return <Empty>Loading your account…</Empty>;
  }
  if (who === null) {
    return <Empty>Open an account to see your portfolio.</Empty>;
  }
  const cash = Number(account?.cash ?? who.cash);
  let value = 0;
  let cost = 0;
  let known = true;
  for (const position of held) {
    const figures = stats.value[position.symbol];
    const { price: last } = stand(figures);
    if (last === undefined) {
      known = false;
      continue;
    }
    value += Number(last) * position.quantity;
    cost += Number(position.average_cost ?? last) * position.quantity;
  }
  const equity = cash + value;
  const total = equity - kStart;
  // What it had made when the day began does not change until the next one does.
  const day = total - (Number(past?.made.all ?? 0) - Number(past?.made.day ?? 0));
  const dayKnown = known && past !== undefined;
  return (
    <div class={css.portfolio}>
      <section class={css.summary} aria-label="Account">
        <div class={css.who}>
          <h1>{who.account.name}</h1>
          <span>{who.account.kind === 'github' ? 'Signed in with GitHub' : 'Guest account'}</span>
        </div>
        <dl class={css.figures}>
          <Figure label="Equity" value={known ? money(equity) : '–'} />
          <Figure label="Cash" value={money(cash)} />
          <Figure label="Buying power" value={money(account?.buying_power ?? cash)} />
          <Figure
            label="Today"
            value={dayKnown ? signed(day) : '–'}
            direction={direction(dayKnown ? day : undefined)}
          />
          <Figure
            label="Since the start"
            value={known ? signed(total) : '–'}
            direction={direction(known ? total : undefined)}
          />
          <Figure
            label="Return"
            value={known ? ratio(total / kStart) : '–'}
            direction={direction(known ? total : undefined)}
          />
          <Figure
            label="Unrealized"
            value={known ? signed(value - cost) : '–'}
            direction={direction(known ? value - cost : undefined)}
          />
        </dl>
        {account?.margin !== undefined && <Owes margin={account.margin} />}
      </section>

      <section class={css.part} aria-labelledby="positions">
        <header class={css.partHead}>
          <h2 id="positions">Positions</h2>
        </header>
        {held.length === 0 ? (
          <Empty>No shares held yet.</Empty>
        ) : (
          <table class={css.table}>
            <thead>
              <tr>
                <th>Symbol</th>
                <th class={css.number}>Shares</th>
                <th class={`${css.number} ${css.wide}`}>Average cost</th>
                <th class={`${css.number} ${css.last}`}>Last</th>
                <th class={css.number}>Value</th>
                <th class={css.number}>Gain</th>
              </tr>
            </thead>
            <tbody>
              {held.map((position) => {
                const at = stand(stats.value[position.symbol]);
                const last = at.price;
                const worth = last === undefined ? undefined : Number(last) * position.quantity;
                const paid =
                  position.average_cost === undefined
                    ? undefined
                    : Number(position.average_cost) * position.quantity;
                const gain = worth === undefined || paid === undefined ? undefined : worth - paid;
                return (
                  <tr key={position.symbol}>
                    <th scope="row">
                      <Logo symbol={position.symbol} />{' '}
                      <a
                        href={`/s/${position.symbol}`}
                        onClick={(event) => follow(event, `/s/${position.symbol}`)}
                      >
                        {position.symbol}
                      </a>
                    </th>
                    <td class={css.number}>
                      {position.quantity < 0
                        ? `−${quantity(-position.quantity)} owed`
                        : quantity(position.quantity)}
                    </td>
                    <td class={`${css.number} ${css.wide}`}>{price(position.average_cost)}</td>
                    <td class={`${css.number} ${css.last}`}>
                      <Last at={at} />
                    </td>
                    <td class={css.number}>{money(worth)}</td>
                    <td class={`${css.number} ${tone(direction(gain))}`}>
                      {gain === undefined ? '–' : signed(gain)}
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        )}
      </section>

      <OverTime value={past} />

      <History />

      <section class={css.part} aria-labelledby="settings">
        <header class={css.partHead}>
          <h2 id="settings">Settings</h2>
        </header>
        <div class={css.settings}>
          <Select
            label="When an order meets one of your own"
            chosen={who.self_trade}
            onChoose={(chosen) => void setSelfTrade(chosen)}
            options={kMeets}
          />
          <Reset />
        </div>
      </section>
    </div>
  );
}
