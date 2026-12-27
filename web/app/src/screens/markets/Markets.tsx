// The markets (§ Website): what moved most, and each market with the phase it is in and when the
// next begins, and under it its symbols with where each trades now, against yesterday's close
// and over the last hours.

import { useEffect } from 'preact/hooks';
import { instruments, markets, phases, stats, want } from '../../data/store';
import { change, clock, nextName, phaseName, price, quantity, until } from '../../format';
import { follow } from '../../router';
import { Badge, Empty, Moved, tone } from '../../ui';
import { Logo } from '../../ui/Logo';
import { nowMs } from '../trade/state';
import css from './markets.module.css';
import { closes, followCloses, linePoints, movers, type Move } from './trend';

const kLine = { width: 72, height: 18 };

/** Where a symbol has traded lately: a picture of what its row says in figures. */
function Line({ symbol, direction }: { symbol: string; direction: string | undefined }) {
  const points = linePoints(closes.value[symbol] ?? [], kLine.width, kLine.height);
  return (
    <svg
      class={`${css.line} ${tone(direction as 'up' | 'down' | 'flat' | undefined)}`}
      viewBox={`0 -1 ${kLine.width} ${kLine.height + 2}`}
      width={kLine.width}
      height={kLine.height + 2}
      aria-hidden="true"
      data-testid={`line-${symbol}`}
    >
      {points !== '' && <polyline points={points} />}
    </svg>
  );
}

function Side({ name, moves }: { name: string; moves: readonly Move[] }) {
  return (
    <div class={css.side}>
      <h3>{name}</h3>
      {moves.length === 0 ? (
        <p>None yet today.</p>
      ) : (
        <ol>
          {moves.map((one) => (
            <li key={one.symbol}>
              <a href={`/s/${one.symbol}`} onClick={(event) => follow(event, `/s/${one.symbol}`)}>
                {one.symbol}
              </a>
              <span class={css.number}>{price(one.last)}</span>
              <Moved change={change(one.last, one.previous)} part="percent" />
            </li>
          ))}
        </ol>
      )}
    </div>
  );
}

/** What moved most since yesterday's close, over every market. */
function Movers() {
  const { up, down } = movers(
    instruments.value.flatMap((one) => {
      const last = stats.value[one.symbol]?.last ?? one.last;
      const previous = stats.value[one.symbol]?.previous_close ?? one.previous_close;
      return last === undefined || previous === undefined
        ? []
        : [{ symbol: one.symbol, last, previous }];
    }),
    3,
  );
  return (
    <section class={css.movers} aria-labelledby="movers">
      <h2 id="movers">Biggest movers</h2>
      <Side name="Up" moves={up} />
      <Side name="Down" moves={down} />
    </section>
  );
}

export function Markets() {
  const all = instruments.value;
  const symbols = all.map((one) => one.symbol).join(',');
  const names = markets.value.map((market) => market.name).join(',');

  useEffect(() => {
    document.title = 'Markets on the Distributed Stock Exchange';
    if (symbols === '') {
      return undefined;
    }
    const leave = followCloses(symbols.split(','));
    const stop = want([
      ...symbols.split(',').map((symbol) => `stats:${symbol}`),
      ...names
        .split(',')
        .filter((name) => name !== '')
        .map((name) => `market:${name}`),
    ]);
    return () => {
      leave();
      stop();
    };
  }, [symbols, names]);

  if (all.length === 0) {
    return <Empty>Loading the markets…</Empty>;
  }
  return (
    <div class={css.markets}>
      <h1 class="quiet">Markets</h1>
      <Movers />
      {markets.value.map((market) => {
        const said = phases.value[market.name];
        const now = said?.phase ?? market.phase;
        const next = nextName(now);
        const listed = all.filter((one) => one.market === market.name);
        return (
          <section key={market.name} class={css.market} aria-labelledby={`market-${market.name}`}>
            <header class={css.head}>
              <h2 id={`market-${market.name}`}>{market.name}</h2>
              <Badge tone={now === 'continuous' ? 'live' : now === 'halted' ? 'alarm' : 'plain'}>
                {phaseName(now)}
              </Badge>
              {said?.until !== undefined && next !== undefined && (
                <span class={css.next} data-phase={now}>
                  {next} at <time dateTime={said.until}>{clock(said.until).slice(0, 5)}</time>, in{' '}
                  {until(said.until, nowMs.value)}
                </span>
              )}
              <span class={css.listed}>
                {listed.length === 1 ? '1 symbol' : `${listed.length} symbols`}
              </span>
            </header>
            <table class={css.table}>
              <thead>
                <tr>
                  <th>Symbol</th>
                  <th class={css.wide}>Company</th>
                  <th class={`${css.wide} ${css.sector}`}>Sector</th>
                  <th class={css.hours}>Last hours</th>
                  <th class={css.number}>Last</th>
                  <th class={css.number}>Change</th>
                  <th class={`${css.number} ${css.wide}`}>Volume</th>
                </tr>
              </thead>
              <tbody>
                {listed.map((one) => {
                  const day = stats.value[one.symbol];
                  const last = day?.last ?? one.last;
                  const moved = change(last, day?.previous_close ?? one.previous_close);
                  const own = phases.value[`${market.name}/${one.symbol}`]?.phase;
                  return (
                    <tr key={one.symbol}>
                      <th scope="row">
                        <Logo symbol={one.symbol} />
                        <a
                          href={`/s/${one.symbol}`}
                          onClick={(event) => follow(event, `/s/${one.symbol}`)}
                        >
                          {one.symbol}
                        </a>
                        {(own === 'halted' || own === 'paused') && (
                          <Badge tone="alarm">{phaseName(own)}</Badge>
                        )}
                      </th>
                      <td class={css.wide}>{one.name}</td>
                      <td class={`${css.wide} ${css.sector} ${css.dim}`}>{one.sector}</td>
                      <td class={css.hours}>
                        <Line symbol={one.symbol} direction={moved?.direction} />
                      </td>
                      <td class={`${css.number} ${tone(moved?.direction)}`}>{price(last)}</td>
                      <td class={css.number}>
                        <Moved change={moved} part="percent" />
                      </td>
                      <td class={`${css.number} ${css.wide}`}>
                        {day === undefined ? '–' : quantity(day.volume)}
                      </td>
                    </tr>
                  );
                })}
              </tbody>
            </table>
          </section>
        );
      })}
    </div>
  );
}
