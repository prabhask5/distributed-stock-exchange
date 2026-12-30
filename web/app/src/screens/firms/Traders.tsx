// The traders (§ Website): the simulated firms and the small traders, what each is like, and what it
// has made: today, over a week, a month, or since it began.

import type { Traders as All } from '@dse/api';
import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { quantity } from '../../format';
import { follow } from '../../router';
import { Badge, Choice, Empty, Select } from '../../ui';
import type { Range } from '../world/line';
import { Ranges } from '../world/Range';
import { since } from '../world/words';
import css from './firms.module.css';
import { FirmMark } from './FirmMark';
import { characterOf, kindName } from './firms';
import { Made } from './Made';
import { kSmall, type TraderKind } from './small';

type TraderOf = All['traders'][number];
type Order = 'made' | 'trades' | 'name';

const kGroups = [
  { id: 'firms', name: 'Firms' },
  { id: 'small', name: 'Small traders' },
] as const;

const kOver: Readonly<Record<Range, string>> = {
  day: 'today',
  week: 'in 7 days',
  month: 'in 30 days',
  all: 'since it began',
};

export function doesWhat(trader: { id: string; kind: TraderKind }): string | undefined {
  return characterOf(trader.id, trader.kind)?.does ?? kSmall[trader.kind]?.does;
}

function Row({ trader, range }: { trader: TraderOf; range: Range }) {
  const to = `/traders/${trader.id}`;
  return (
    <li class={css.row}>
      <FirmMark id={trader.id} size={36} />
      <div>
        <a class={css.firm} href={to} onClick={(event) => follow(event, to)}>
          {trader.name}
        </a>{' '}
        <Badge>{kindName(trader.kind)}</Badge>
        <p>{doesWhat(trader)}</p>
      </div>
      <span class={`${css.more} ${css.number}`}>
        {quantity(trader.trades)}
        <span class="quiet"> trades today,</span>
      </span>
      <span class={css.number}>
        <span class="quiet">made {kOver[range]}: </span>
        <Made value={trader.made[range]} />
      </span>
    </li>
  );
}

/** The firms that lost everything. */
function Gone() {
  const { value } = usePolled(api.firms, undefined, 60_000);
  const now = Date.now();
  if (value === undefined || value.closed.length === 0) {
    return null;
  }
  return (
    <section>
      <h2>Went under</h2>
      <ul class={css.rows}>
        {value.closed.map((firm) => {
          const to = `/traders/${firm.id}`;
          return (
            <li key={`${firm.id}${firm.ended}`} class={css.row}>
              <FirmMark id={firm.id} size={36} />
              <div>
                <a class={css.firm} href={to} onClick={(event) => follow(event, to)}>
                  {firm.name}
                </a>{' '}
                <Badge>{kindName(firm.kind)}</Badge>
                <p>Closed {since(firm.ended, now)}.</p>
              </div>
              <span class={css.more} />
              <span class={css.number}>
                <Made value={firm.made} />
              </span>
            </li>
          );
        })}
      </ul>
    </section>
  );
}

export function Traders() {
  const { value, failed } = usePolled(api.traders);
  const [group, setGroup] = useState<'firms' | 'small'>('firms');
  const [range, setRange] = useState<Range>('day');
  const [order, setOrder] = useState<Order>('made');
  useEffect(() => {
    document.title = 'DSE - Traders';
  }, []);
  const all = value?.traders ?? [];
  const shown = all
    .filter((trader) => trader.small === (group === 'small'))
    .sort((a, b) =>
      order === 'made'
        ? Number(b.made[range]) - Number(a.made[range])
        : order === 'trades'
          ? b.trades - a.trades
          : a.name.localeCompare(b.name),
    );
  const ahead = shown.filter((trader) => Number(trader.made[range]) > 0).length;
  return (
    <div class={css.page}>
      <h1>Traders</h1>
      {value === undefined ? (
        <Empty>{failed ? 'The traders could not be loaded.' : 'Loading the traders…'}</Empty>
      ) : all.length === 0 ? (
        <Empty>Nobody is simulated on this exchange: everyone you trade with is a person.</Empty>
      ) : (
        <>
          <p class={css.note}>
            {all.filter((one) => !one.small).length} firms and{' '}
            {all.filter((one) => one.small).length} small traders keep every company trading, day
            and night. Each has an account like yours and sends its orders the way you do. A firm
            that loses nearly everything is closed, and another begins in its place.
          </p>
          <div class={css.controls}>
            <Choice label="Which" options={kGroups} chosen={group} onChoose={setGroup} />
            <Ranges chosen={range} onChoose={setRange} />
            <Select
              bare
              label="In order of"
              chosen={order}
              onChoose={setOrder}
              options={[
                { id: 'made', name: 'Made the most' },
                { id: 'trades', name: 'Traded the most' },
                { id: 'name', name: 'Name' },
              ]}
            />
          </div>
          <p class={css.note}>
            {ahead} of {shown.length} have made money {kOver[range]}.
          </p>
          <div class={`${css.row} ${css.head}`} aria-hidden="true">
            <span />
            <span>{group === 'firms' ? 'Firm' : 'Small trader'}</span>
            <span class={css.number}>Trades today</span>
            <span class={css.number}>Made {kOver[range]}</span>
          </div>
          <ul class={css.rows}>
            {shown.map((trader) => (
              <Row key={trader.id} trader={trader} range={range} />
            ))}
          </ul>
          {group === 'firms' && <Gone />}
        </>
      )}
    </div>
  );
}
