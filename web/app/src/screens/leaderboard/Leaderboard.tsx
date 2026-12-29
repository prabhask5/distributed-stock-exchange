// The leaderboard (§ Website): the people's accounts by return over a day, a week, a month or since they began; the
// visitor's own row marked, and said beneath when it is not among those shown. Or how people stand
// against the simulated firms.

import type { Leaderboard as Board } from '@dse/api';
import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { me } from '../../data/store';
import { clock, money } from '../../format';
import { Choice, Empty, tone } from '../../ui';
import { go } from '../../router';
import css from '../portfolio/portfolio.module.css';
import type { Range } from '../world/line';
import { Ranges } from '../world/Range';
import { Against } from './Against';

type Row = Board['rows'][number];

function returned(row: Row): 'up' | 'down' | 'flat' {
  const percent = Number(row.return_percent);
  return percent > 0 ? 'up' : percent < 0 ? 'down' : 'flat';
}

function Line({ row, own }: { row: Row; own: boolean }) {
  const percent = Number(row.return_percent);
  return (
    <tr class={own ? css.own : undefined} aria-current={own ? 'true' : undefined}>
      <td class={css.number}>{row.rank}</td>
      <td class={css.name}>
        {row.name}
        {own && <span class="quiet"> (you)</span>}
      </td>
      <td class={css.wide}>{row.kind === 'github' ? 'GitHub' : 'Guest'}</td>
      <td class={css.number}>{money(row.equity)}</td>
      <td class={`${css.number} ${tone(returned(row))}`}>
        {percent > 0 ? '+' : ''}
        {row.return_percent}%
      </td>
    </tr>
  );
}

export function Leaderboard({ of }: { of: 'people' | 'firms' }) {
  useEffect(() => {
    document.title = 'DSE - Leaderboard';
  }, []);
  return (
    <div class={css.portfolio}>
      <header class={css.partHead}>
        <h1>Leaderboard</h1>
        <div class={css.which}>
          <Choice
            label="Who against whom"
            chosen={of}
            onChoose={(to) => go(to === 'firms' ? '/leaderboard/firms' : '/leaderboard')}
            options={[
              { id: 'people', name: 'People' },
              { id: 'firms', name: 'Against the firms' },
            ]}
          />
        </div>
      </header>
      {of === 'firms' ? <Against /> : <People />}
    </div>
  );
}

function People() {
  const [period, setPeriod] = useState<Range>('day');
  const [board, setBoard] = useState<Board>();
  const [failed, setFailed] = useState(false);
  const signedIn = me.value !== null && me.value !== undefined;

  useEffect(() => {
    let gone = false;
    setFailed(false);
    const load = () =>
      api
        .leaderboard(period)
        .then((answer) => !gone && setBoard(answer))
        .catch(() => !gone && setFailed(true));
    void load();
    // The exchange works it out every ten seconds; looked at once more as often.
    const every = setInterval(() => void load(), 10_000);
    return () => {
      gone = true;
      clearInterval(every);
    };
  }, [period, signedIn]);

  const own = board?.own;
  const shown =
    own !== undefined && board?.rows.some((row) => row.rank === own.rank && row.name === own.name);
  return (
    <>
      <div class={css.byPeriod}>
        <div class={css.period}>
          <Ranges chosen={period} onChoose={setPeriod} />
        </div>
      </div>
      <p class={css.note}>
        People only: the simulated traders are not ranked.{' '}
        {period === 'all'
          ? 'Return on the $100,000 each account starts with'
          : 'Return on what each account was worth then, or on the $100,000 it started with if it is younger'}
        {board?.computed_at === undefined ? '.' : `, as of ${clock(board.computed_at)}.`}
      </p>
      {board === undefined ? (
        <Empty>
          {failed ? 'The leaderboard could not be loaded.' : 'Loading the leaderboard…'}
        </Empty>
      ) : board.rows.length === 0 ? (
        <Empty>
          Nobody has traded {period === 'day' ? 'today' : 'yet'}. The first order puts you at the
          top.
        </Empty>
      ) : (
        <table class={css.table}>
          <thead>
            <tr>
              <th class={css.number}>Rank</th>
              <th>Name</th>
              <th class={css.wide}>Account</th>
              <th class={css.number}>Equity</th>
              <th class={css.number}>Return</th>
            </tr>
          </thead>
          <tbody>
            {board.rows.map((row) => (
              <Line
                key={`${row.rank}-${row.name}`}
                row={row}
                own={own !== undefined && row.rank === own.rank && row.name === own.name}
              />
            ))}
            {own !== undefined && !shown && (
              <>
                <tr aria-hidden="true">
                  <td colSpan={5}>…</td>
                </tr>
                <Line row={own} own />
              </>
            )}
          </tbody>
        </table>
      )}
      {board !== undefined && (
        <p class={css.note}>{board.accounts.toLocaleString('en-US')} accounts ranked.</p>
      )}
    </>
  );
}
