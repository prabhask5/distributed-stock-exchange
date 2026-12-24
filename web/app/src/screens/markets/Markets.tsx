// The markets (spec 09): each market with the phase it is in, and under it its symbols with
// where each trades now and against yesterday's close.

import { useEffect } from 'preact/hooks';
import { instruments, markets, phases, stats, want } from '../../data/store';
import { change, phaseName, price, quantity } from '../../format';
import { follow } from '../../router';
import { Badge, Empty, Moved, tone } from '../../ui';
import css from './markets.module.css';

export function Markets() {
  const all = instruments.value;
  const symbols = all.map((one) => one.symbol).join(',');
  const names = markets.value.map((market) => market.name).join(',');

  useEffect(() => {
    document.title = 'Markets on the Distributed Stock Exchange';
    if (symbols === '') {
      return undefined;
    }
    return want([
      ...symbols.split(',').map((symbol) => `stats:${symbol}`),
      ...names
        .split(',')
        .filter((name) => name !== '')
        .map((name) => `market:${name}`),
    ]);
  }, [symbols, names]);

  if (all.length === 0) {
    return <Empty>Loading the markets…</Empty>;
  }
  return (
    <div class={css.markets}>
      <h1 class="quiet">Markets</h1>
      {markets.value.map((market) => {
        const now = phases.value[market.name]?.phase ?? market.phase;
        const listed = all.filter((one) => one.market === market.name);
        return (
          <section key={market.name} class={css.market} aria-labelledby={`market-${market.name}`}>
            <header class={css.head}>
              <h2 id={`market-${market.name}`}>{market.name}</h2>
              <Badge tone={now === 'continuous' ? 'live' : now === 'halted' ? 'alarm' : 'plain'}>
                {phaseName(now)}
              </Badge>
              <span class={css.listed}>
                {listed.length === 1 ? '1 symbol' : `${listed.length} symbols`}
              </span>
            </header>
            <table class={css.table}>
              <thead>
                <tr>
                  <th>Symbol</th>
                  <th class={css.wide}>Company</th>
                  <th class={css.wide}>Sector</th>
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
                      <td class={`${css.wide} ${css.dim}`}>{one.sector}</td>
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
