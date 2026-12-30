// The wire (§ Website): what happened and who did something about it. The feed, and beside it a
// headline with the price it moved and who moved it; and what is to come, the day that is over, and
// the records of the exchange.

import type { News } from '@dse/api';
import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { instruments, stats, want, world } from '../../data/store';
import { clock, money, price, quantity } from '../../format';
import { follow } from '../../router';
import { Choice, Empty, Tabs } from '../../ui';
import { Logo } from '../../ui/Logo';
import { Up } from '../board/Board';
import { FirmMark } from '../firms/FirmMark';
import { Made } from '../firms/Made';
import { Feed, HeadlineLine, useNow } from '../world/Feed';
import { linesOf, type Filter } from '../world/lines';
import {
  kHeadlineKinds,
  recordName,
  recordValue,
  shortMoney,
  signedMoney,
  since,
  type Headline,
} from '../world/words';
import { soon } from '../trade/Company';
import css from './wire.module.css';

const kFilters = [
  { id: 'all', name: 'All' },
  { id: 'news', name: 'News' },
  { id: 'firms', name: 'Firms' },
  { id: 'small', name: 'Small traders' },
] as const;

const kSeconds = [
  { id: '60', name: '1 min' },
  { id: '300', name: '5 min' },
] as const;

/** Who bought a company and who sold it, over the last minute or five. */
function Movers({ symbol }: { symbol: string }) {
  const [seconds, setSeconds] = useState<'60' | '300'>('300');
  const { value } = usePolled(
    () => api.movers(symbol, Number(seconds)),
    `${symbol} ${seconds}`,
    3_000,
  );
  const all =
    value === undefined
      ? []
      : [...value.buyers.slice(0, 6), ...[...value.sellers.slice(0, 6)].reverse()];
  const most = Math.max(1, ...all.map((one) => Math.abs(one.bought - one.sold)));
  return (
    <section class={css.movers} aria-label={`Who moved ${symbol}`}>
      <header>
        <h3>Who moved it</h3>
        <Choice label="Over" options={kSeconds} chosen={seconds} onChoose={setSeconds} />
      </header>
      {all.length === 0 ? (
        <Empty>{value === undefined ? 'Loading…' : `Nobody has traded ${symbol} just now.`}</Empty>
      ) : (
        <ul>
          {all.map((one) => {
            const net = one.bought - one.sold;
            const to = `/traders/${one.trader ?? ''}`;
            return (
              <li key={one.trader ?? 'people'}>
                <FirmMark id={one.trader} size={22} />
                {one.trader === undefined ? (
                  <span>{one.name}</span>
                ) : (
                  <a href={to} onClick={(event) => follow(event, to)}>
                    {one.name}
                  </a>
                )}
                <i aria-hidden="true">
                  <b
                    class={net > 0 ? css.right : css.left}
                    style={{ width: `${(Math.abs(net) / most) * 50}%` }}
                  />
                </i>
                <em class={net > 0 ? css.up : css.down}>
                  <span class="quiet">{net > 0 ? 'bought' : 'sold'} </span>
                  {signedMoney(net)}
                </em>
              </li>
            );
          })}
        </ul>
      )}
    </section>
  );
}

function Story({ headline }: { headline: Headline }) {
  const now = useNow();
  const [chosen, setChosen] = useState<string>();
  const about = headline.about;
  const symbol = chosen ?? about[0]?.symbol;
  useEffect(() => setChosen(undefined), [headline.id]);
  useEffect(() => (symbol === undefined ? undefined : want([`stats:${symbol}`])), [symbol]);
  const figures = symbol === undefined ? undefined : stats.value[symbol];
  const listed = instruments.value.find((one) => one.symbol === symbol);
  const last = figures?.last ?? listed?.last;
  const close = figures?.previous_close ?? listed?.previous_close;
  return (
    <article class={css.story}>
      <p class={css.dim}>
        {kHeadlineKinds[headline.kind]}, {since(headline.time, now)}
        {headline.by_owner === true && ', let out by hand'}
      </p>
      <h2>{headline.title}</h2>
      <p>{headline.detail}</p>
      {symbol !== undefined && (
        <>
          {about.length > 1 && (
            <div class={css.about}>
              {about.slice(0, 12).map((one) => (
                <button
                  key={one.symbol}
                  type="button"
                  aria-pressed={one.symbol === symbol}
                  onClick={() => setChosen(one.symbol)}
                >
                  {one.symbol} <span class="quiet">{one.good ? 'good for it' : 'bad for it'}</span>
                  <span aria-hidden="true" class={one.good ? css.up : css.down}>
                    {one.good ? '▲' : '▼'}
                  </span>
                </button>
              ))}
              {about.length > 12 && <span class={css.dim}>and {about.length - 12} more</span>}
            </div>
          )}
          <p class={css.last}>
            <Logo symbol={symbol} size={28} />
            <a href={`/s/${symbol}`} onClick={(event) => follow(event, `/s/${symbol}`)}>
              {symbol}
            </a>
            <strong>{price(last)}</strong>
            {last !== undefined && close !== undefined && Number(close) > 0 && (
              <Up percent={String((Number(last) / Number(close) - 1) * 100)} />
            )}
          </p>
          <Movers symbol={symbol} />
        </>
      )}
    </article>
  );
}

/** The central bank, and the economy it looks at. */
function Bank({ bank }: { bank: NonNullable<News['bank']> }) {
  const moved = Number(bank.rate) - Number(bank.before);
  return (
    <div class={css.closing}>
      <p>
        The Reserve’s rate is <b>{bank.rate}%</b>
        {moved === 0
          ? ', and it left it there when it last met'
          : `, ${moved > 0 ? 'up' : 'down'} from ${bank.before}% when it last met`}
        . Prices rise by <b>{bank.inflation}%</b> a year, and <b>{bank.unemployment}%</b> are out of
        work.
        {bank.next_time !== undefined && (
          <>
            {' '}
            It decides again <b>{soon(bank.next_time)}</b>. A higher rate makes most companies worth
            less, and banks more.
          </>
        )}
      </p>
    </div>
  );
}

/** Dividends, splits and last days that have been announced. */
function Coming() {
  const { value } = usePolled(api.companies);
  const rows = (value?.companies ?? [])
    .flatMap((one) => [
      ...(one.dividend === undefined
        ? []
        : [
            {
              symbol: one.symbol,
              time: one.dividend.time,
              what: `Pays ${money(one.dividend.amount)} a share to whoever has it before then`,
            },
          ]),
      ...(one.split === undefined
        ? []
        : [
            {
              symbol: one.symbol,
              time: one.split.time,
              what: `${one.split.into} shares for every ${one.split.from}`,
            },
          ]),
      ...(one.last_day === undefined
        ? []
        : [{ symbol: one.symbol, time: one.last_day, what: 'Trades for the last time' }]),
    ])
    .sort((a, b) => a.time.localeCompare(b.time));
  if (rows.length === 0) {
    return null;
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Company</th>
          <th>When</th>
          <th>What</th>
        </tr>
      </thead>
      <tbody>
        {rows.map((row) => (
          <tr key={`${row.symbol}${row.what}`}>
            <th scope="row">
              <Logo symbol={row.symbol} />{' '}
              <a href={`/s/${row.symbol}`} onClick={(event) => follow(event, `/s/${row.symbol}`)}>
                {row.symbol}
              </a>
            </th>
            <td>{soon(row.time)}</td>
            <td>{row.what}</td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

function Calendar({ dates }: { dates: News['calendar'] }) {
  if (dates.length === 0) {
    return <Empty>No company says what it earned in the next days.</Empty>;
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Company</th>
          <th>When</th>
          <th class={css.number}>Expected a share</th>
          <th class={css.number}>Earned</th>
        </tr>
      </thead>
      <tbody>
        {dates.map((date) => {
          const better =
            date.earned === undefined ? 0 : Number(date.earned) - Number(date.expected);
          return (
            <tr key={`${date.symbol}${date.time}`}>
              <th scope="row">
                <Logo symbol={date.symbol} />{' '}
                <a
                  href={`/s/${date.symbol}`}
                  onClick={(event) => follow(event, `/s/${date.symbol}`)}
                >
                  {date.symbol}
                </a>
              </th>
              <td>
                {new Date(date.time).toLocaleDateString(undefined, { weekday: 'short' })}{' '}
                {clock(date.time).slice(0, 5)}
              </td>
              <td class={css.number}>{money(date.expected)}</td>
              <td class={`${css.number} ${better > 0 ? css.up : better < 0 ? css.down : ''}`}>
                {date.earned === undefined
                  ? '–'
                  : `${better > 0 ? '▲ ' : better < 0 ? '▼ ' : ''}${money(date.earned)}`}
              </td>
            </tr>
          );
        })}
      </tbody>
    </table>
  );
}

type Day = News['days'][number];

const kReal: Readonly<Record<string, string>> = {
  tails: 'Most minutes are quiet, and a few move a price a lot',
  memory: 'What a price did a minute ago does not say what it does next',
  nerves: 'A restless hour is followed by another',
  volume: 'More is traded when prices move more',
  together: 'Companies rise and fall together',
  edges: 'The most is traded just after the open and just before the close',
  giants: 'A few large companies have most of the trading',
};

function Ranked({ title, rows }: { title: string; rows: Day['best'] }) {
  return (
    <div>
      <h3>{title}</h3>
      <ul class={css.ranked}>
        {rows.map((row) => (
          <li key={row.id}>
            <FirmMark id={row.id} size={22} />
            <a href={`/traders/${row.id}`} onClick={(event) => follow(event, `/traders/${row.id}`)}>
              {row.name}
            </a>
            <Made value={row.made} />
          </li>
        ))}
      </ul>
    </div>
  );
}

function Moves({ title, rows }: { title: string; rows: Day['up'] }) {
  return (
    <div>
      <h3>{title}</h3>
      <ul class={css.ranked}>
        {rows.map((row) => (
          <li key={row.symbol}>
            <Logo symbol={row.symbol} size={22} />
            <a href={`/s/${row.symbol}`} onClick={(event) => follow(event, `/s/${row.symbol}`)}>
              {row.symbol}
            </a>
            <Up percent={row.change_percent} />
          </li>
        ))}
      </ul>
    </div>
  );
}

/** How much the day was like one of a real exchange (§ News, "How real a day was"). */
function Real({ figures }: { figures: Day['realism'] }) {
  const within = figures.filter((one) => one.value >= one.low && one.value <= one.high).length;
  return (
    <section class={css.real}>
      <h3>How real it was</h3>
      <p>
        {within} of {figures.length} things that are always so on real exchanges were so on this
        one.
      </p>
      <ul>
        {figures.map((one) => {
          const is = one.value >= one.low && one.value <= one.high;
          return (
            <li key={one.id}>
              <span class={is ? css.up : css.down}>{is ? '✓' : '✗'}</span>
              <span>
                <span class="quiet">{is ? 'So: ' : 'Not so: '}</span>
                {kReal[one.id] ?? one.id}
              </span>
              <em>
                {one.value.toFixed(2).replace('-', '−')}{' '}
                <small>
                  real: {String(one.low).replace('-', '−')} to {one.high}
                </small>
              </em>
            </li>
          );
        })}
      </ul>
    </section>
  );
}

/** The report of a trading day that is over. */
function Closing({ day }: { day: Day }) {
  return (
    <div class={css.closing}>
      <p>
        The day that closed{' '}
        {new Date(day.time).toLocaleString(undefined, {
          weekday: 'long',
          hour: '2-digit',
          minute: '2-digit',
        })}
        : <b>{quantity(day.trades)}</b> trades worth <b>{shortMoney(day.dollars)}</b>.
        {day.headline !== undefined && (
          <>
            {' '}
            The news of the day: <b>{day.headline}</b>.
          </>
        )}
        {day.largest !== undefined && (
          <>
            {' '}
            The largest order: <b>{day.largest.trader}</b>{' '}
            {day.largest.side === 'buy' ? 'bought' : 'sold'} {quantity(day.largest.quantity)}{' '}
            {day.largest.symbol} for {shortMoney(day.largest.dollars)}.
          </>
        )}
      </p>
      <div class={css.columns}>
        <Moves title="Rose the most" rows={day.up} />
        <Moves title="Fell the most" rows={day.down} />
        <Ranked title="Best firms" rows={day.best} />
        <Ranked title="Worst firms" rows={day.worst} />
        <Ranked title="Best small traders" rows={day.small_best} />
        <Ranked title="Worst small traders" rows={day.small_worst} />
      </div>
      {day.realism.length > 0 && <Real figures={day.realism} />}
    </div>
  );
}

function Records({ records }: { records: News['records'] }) {
  if (records.length === 0) {
    return <Empty>No records yet.</Empty>;
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Record</th>
          <th class={css.number}>Now</th>
          <th class={css.number}>Before</th>
          <th>Who or what</th>
          <th class={css.number}>Since</th>
        </tr>
      </thead>
      <tbody>
        {records.map((record) => (
          <tr key={record.record}>
            <th scope="row">{recordName(record)}</th>
            <td class={css.number}>{recordValue(record)}</td>
            <td class={css.number}>
              {record.before === undefined ? '–' : recordValue(record, record.before)}
            </td>
            <td>{record.trader ?? record.symbol ?? '–'}</td>
            <td class={css.number}>{since(record.time, Date.now())}</td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

type Part = 'story' | 'calendar' | 'closing' | 'records';
const kParts = [
  { id: 'story', name: 'Story' },
  { id: 'calendar', name: 'What is to come' },
  { id: 'closing', name: 'Last day' },
  { id: 'records', name: 'Records' },
] as const;

export function Wire() {
  const [filter, setFilter] = useState<Filter>('all');
  const [part, setPart] = useState<Part>('story');
  const [chosen, setChosen] = useState<Headline>();
  const { value: news } = usePolled(api.news, undefined, 5_000);
  const now = useNow();
  useEffect(() => {
    document.title = 'DSE - Wire';
  }, []);
  useEffect(() => want(['world']), []);
  // The newest that is about somebody, until another is chosen.
  const live = world.value?.headlines ?? [];
  const headline = chosen ?? live.find((one) => one.about.length > 0) ?? live[0];
  const choose = (one: Headline) => {
    setChosen(one);
    setPart('story');
  };
  const day = news?.days[0];
  return (
    <div class={css.wire}>
      <div class={css.side}>
        <header class={css.head}>
          <h1>Wire</h1>
          <Choice label="Show" options={kFilters} chosen={filter} onChoose={setFilter} />
        </header>
        {filter === 'news' && news !== undefined ? (
          // All that are kept, and not only the last few.
          <ul class={css.news}>
            {linesOf(news.headlines, [], 'news', 120).map((line) =>
              line.headline === undefined ? null : (
                <HeadlineLine key={line.key} headline={line.headline} now={now} onChoose={choose} />
              ),
            )}
          </ul>
        ) : (
          <Feed filter={filter} most={60} onChoose={choose} />
        )}
      </div>
      <div class={css.main}>
        <Tabs label="About" tabs={kParts} chosen={part} onChoose={setPart} />
        {part === 'story' &&
          (headline === undefined ? (
            <Empty>No headline yet. One comes every few minutes while the market is open.</Empty>
          ) : (
            <Story headline={headline} />
          ))}
        {part === 'calendar' &&
          (news === undefined ? (
            <Empty>Loading…</Empty>
          ) : (
            <>
              {news.bank !== undefined && <Bank bank={news.bank} />}
              <Calendar dates={news.calendar} />
              <Coming />
            </>
          ))}
        {part === 'closing' &&
          (day === undefined ? (
            <Empty>The report of a trading day is here once one is over.</Empty>
          ) : (
            <Closing day={day} />
          ))}
        {part === 'records' &&
          (news === undefined ? <Empty>Loading…</Empty> : <Records records={news.records} />)}
      </div>
    </div>
  );
}
