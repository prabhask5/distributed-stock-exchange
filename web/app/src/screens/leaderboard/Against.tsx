// How people stand against the simulated firms today (§ Website): the visitor's result against
// each, and who does best against all of them.

import { api } from '../../data/http';
import { me } from '../../data/store';
import { usePolled } from '../../data/polled';
import { follow } from '../../router';
import { Empty } from '../../ui';
import { FirmMark } from '../firms/FirmMark';
import { kindName, kNames } from '../firms/firms';
import { Made } from '../firms/Made';
import firmsCss from '../firms/firms.module.css';
import css from '../portfolio/portfolio.module.css';

export function Against() {
  const who = me.value?.account.id;
  const { value, failed } = usePolled(api.firmResults, who);
  if (value === undefined) {
    return <Empty>{failed ? 'The results could not be loaded.' : 'Loading the results…'}</Empty>;
  }
  if (value.firms.length === 0) {
    return <Empty>Nobody is simulated on this exchange, so there are no firms to beat.</Empty>;
  }
  const { own } = value;
  const standing = own?.standing;
  const all = value.firms.length;
  const best = value.best;
  const shown = standing !== undefined && best.some((row) => row.rank === standing.rank);
  const line = (row: NonNullable<typeof standing>, mine: boolean) => (
    <tr key={row.rank} class={mine ? css.own : undefined} aria-current={mine ? 'true' : undefined}>
      <td class={css.number}>{row.rank}</td>
      <td class={css.name}>
        {row.name}
        {mine && <span class={firmsCss.dim}> (you)</span>}
      </td>
      <td class={css.number}>
        {row.ahead} of {all}
      </td>
      <td class={css.number}>
        <Made value={row.made} cents />
      </td>
    </tr>
  );
  return (
    <>
      <p class={css.note}>
        What you made or lost today in trades with each simulated firm, at the price now.
      </p>
      <dl class={firmsCss.figures}>
        <div>
          <dt>You are ahead of</dt>
          <dd>{standing === undefined ? '–' : `${standing.ahead} of ${all}`}</dd>
        </div>
        <div>
          <dt>Your total against them</dt>
          <dd>
            <Made value={standing?.made} cents />
          </dd>
        </div>
        <div>
          <dt>Your trades with them</dt>
          <dd>{(own?.firms ?? []).reduce((sum, firm) => sum + firm.trades, 0)}</dd>
        </div>
        <div>
          <dt>People ahead of all of them</dt>
          <dd>{value.ahead_of_all}</dd>
        </div>
      </dl>
      <table class={css.table}>
        <thead>
          <tr>
            <th>Firm</th>
            <th class={css.wide}>What it is</th>
            <th class={`${css.number} ${css.wide}`}>Your trades</th>
            <th class={css.number}>You against it</th>
            <th class={`${css.number} ${css.wide}`}>People ahead of it</th>
          </tr>
        </thead>
        <tbody>
          {value.firms.map(({ firm, people_ahead_percent: ahead }) => {
            const known = kNames[firm];
            const mine = own?.firms.find((one) => one.firm === firm);
            const to = `/traders/${firm}`;
            return (
              <tr key={firm} class={css.tall}>
                <th scope="row">
                  <FirmMark id={firm} size={24} />{' '}
                  <a href={to} onClick={(event) => follow(event, to)}>
                    {known?.[0] ?? firm}
                  </a>
                </th>
                <td class={css.wide}>{known === undefined ? '' : kindName(known[1])}</td>
                <td class={`${css.number} ${css.wide}`}>{mine?.trades ?? 0}</td>
                <td class={css.number}>
                  <Made value={mine?.made} cents />
                </td>
                <td class={`${css.number} ${css.wide}`}>
                  {ahead === undefined ? '–' : `${ahead}%`}
                </td>
              </tr>
            );
          })}
        </tbody>
      </table>
      <section class={firmsCss.best} aria-labelledby="best">
        <h2 id="best">Best against the firms today</h2>
        {best.length === 0 ? (
          <p class={css.note}>Nobody is ahead of a firm yet today.</p>
        ) : (
          <table class={css.table}>
            <thead>
              <tr>
                <th class={css.number}>Rank</th>
                <th>Name</th>
                <th class={css.number}>Ahead of</th>
                <th class={css.number}>Made</th>
              </tr>
            </thead>
            <tbody>
              {best.map((row) => line(row, row.rank === standing?.rank))}
              {standing !== undefined && !shown && line(standing, true)}
            </tbody>
          </table>
        )}
      </section>
    </>
  );
}
