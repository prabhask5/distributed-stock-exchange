// The company behind the symbol (§ Website): what it earns and when it says so, what it pays out,
// what it costs to borrow its shares, and which market maker has to stand by it.

import type { ComponentChildren } from 'preact';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { instruments, stats } from '../../data/store';
import { clock, money, quantity, stand } from '../../format';
import { follow } from '../../router';
import { Badge, Empty } from '../../ui';
import { shortMoney } from '../world/words';
import css from './trade.module.css';

/** A moment in the days to come: `Fri 14:30`. */
export function soon(time: string): string {
  const day = new Date(time).toLocaleDateString(undefined, { weekday: 'short' });
  return `${day} ${clock(time).slice(0, 5)}`;
}

function Row({ name, children }: { name: string; children: ComponentChildren }) {
  return (
    <div>
      <dt>{name}</dt>
      <dd>{children}</dd>
    </div>
  );
}

export function Company({ symbol }: { symbol: string }) {
  const { value, failed } = usePolled(api.companies);
  const listed = instruments.value.find((one) => one.symbol === symbol);
  const company = value?.companies.find((one) => one.symbol === symbol);
  if (company === undefined || listed === undefined) {
    return (
      <Empty>
        {failed ? 'What there is to know could not be loaded.' : 'Loading the company…'}
      </Empty>
    );
  }
  const last = Number(stand(stats.value[symbol] ?? listed).price ?? 0);
  const { expected, earned, sales, results_time, dividend, split, borrow, lead } = company;
  // What it earns in a year against what it costs: a year is four quarters.
  const year = Number(expected ?? 0) * 4;
  const profit = Number(earned ?? 0) * (listed.shares ?? 0);
  return (
    <div class={css.about}>
      <p>
        <b>{listed.name}</b>, {listed.sector}
        {company.is_new === true && (
          <>
            {' '}
            <Badge>New</Badge>
          </>
        )}
        {company.last_day !== undefined && (
          <>
            {' '}
            <Badge tone="alarm">Cannot pay its lenders</Badge>
          </>
        )}
      </p>
      {company.last_day !== undefined && (
        <p>
          It trades for the last time on the day that opens {soon(company.last_day)}. After that its
          shares are worth nothing, and whoever owes some owes nothing.
        </p>
      )}
      <dl>
        {listed.shares !== undefined && last > 0 && (
          <Row name="Worth">{shortMoney(listed.shares * last)}</Row>
        )}
        {listed.fund === true && <Row name="Holds">A share of every company</Row>}
        {sales !== undefined && <Row name="Sales in a quarter">{shortMoney(sales)}</Row>}
        {sales !== undefined && earned !== undefined && (
          <Row name="Profit in a quarter">
            {profit < 0 ? '−' : ''}
            {shortMoney(profit)}
          </Row>
        )}
        {earned !== undefined && <Row name="Earned a share">{money(earned)}</Row>}
        {expected !== undefined && <Row name="Expected next">{money(expected)}</Row>}
        {year > 0 && last > 0 && (
          <Row name="Costs">{`${(last / year).toFixed(1)} years of what it earns`}</Row>
        )}
        {results_time !== undefined && <Row name="Says what it earned">{soon(results_time)}</Row>}
        {dividend !== undefined && (
          <Row name="Pays a dividend">
            {money(dividend.amount)} to who has it before {soon(dividend.time)}
          </Row>
        )}
        {split !== undefined && (
          <Row name={split.into > split.from ? 'Will be split' : 'Will be put together'}>
            {split.into} for {split.from}, {soon(split.time)}
          </Row>
        )}
        {borrow !== undefined && (
          <Row name="To borrow">
            {borrow.available === 0
              ? 'None left'
              : `${quantity(borrow.available)} shares, for ${Number(borrow.rate_percent).toFixed(1)}% a year`}
          </Row>
        )}
        {borrow !== undefined && <Row name="Sold short">{quantity(borrow.borrowed)} shares</Row>}
      </dl>
      {lead !== undefined && (
        <p>
          <a href={`/traders/${lead.id}`} onClick={(event) => follow(event, `/traders/${lead.id}`)}>
            {lead.name}
          </a>{' '}
          is its lead market maker: it has to have a bid and an offer here whatever happens. Today
          it had both {Number(lead.present_percent).toFixed(1)}% of the time,{' '}
          {Number(lead.spread_percent).toFixed(2)}% apart, and stood at the best price{' '}
          {Number(lead.at_best_percent).toFixed(0)}% of it.
        </p>
      )}
    </div>
  );
}
