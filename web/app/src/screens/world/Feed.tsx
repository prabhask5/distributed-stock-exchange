// The feed (§ Website): what is happening on the exchange, the newest first. A headline, what a
// firm does and why, what a small trader has to say.

import { useComputed } from '@preact/signals';
import type { ComponentChildren } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { world } from '../../data/store';
import { follow } from '../../router';
import { FirmMark } from '../firms/FirmMark';
import { kNames } from '../firms/firms';
import { smallKind, type TraderKind } from '../firms/small';
import { linesOf, type Filter } from './lines';
import { saidOf, since, type Headline, type Remark } from './words';
import css from './world.module.css';

/** The time, once a second: what is said to be so long ago goes on being it. */
export function useNow(everyMs = 1000): number {
  const [now, setNow] = useState(Date.now());
  useEffect(() => {
    const every = setInterval(() => setNow(Date.now()), everyMs);
    return () => clearInterval(every);
  }, [everyMs]);
  return now;
}

export function NewsMark({ size = 24 }: { size?: number }) {
  return (
    <svg viewBox="0 0 32 32" width={size} height={size} aria-hidden="true">
      <path d="M16 3 30 28H2z" fill="var(--alarm)" />
      <path d="M14.5 11h3v9h-3zM14.5 22h3v3h-3z" fill="var(--own-ink)" />
    </svg>
  );
}

function kindOf(remark: Remark): TraderKind {
  return remark.small ? smallKind(remark.trader) : (kNames[remark.trader]?.[1] ?? 'impulsive');
}

function Item({
  mark,
  when,
  loud = false,
  children,
}: {
  mark: ComponentChildren;
  when: string;
  loud?: boolean;
  children: ComponentChildren;
}) {
  return (
    <li class={loud ? `${css.item} ${css.loud}` : css.item}>
      {mark}
      <p>
        {children} <span class={css.when}>{when}</span>
      </p>
    </li>
  );
}

export function RemarkLine({ remark, now }: { remark: Remark; now: number }) {
  const { did, quote } = saidOf(remark, kindOf(remark));
  const to = `/traders/${remark.trader}`;
  return (
    <Item mark={<FirmMark id={remark.trader} size={24} />} when={since(remark.time, now)}>
      <a href={to} onClick={(event) => follow(event, to)}>
        {remark.name}
      </a>{' '}
      {did}
      {quote !== undefined && quote !== '' && <span class={css.quote}>“{quote}”</span>}
    </Item>
  );
}

export function HeadlineLine({
  headline,
  now,
  onChoose,
}: {
  headline: Headline;
  now: number;
  onChoose?: ((headline: Headline) => void) | undefined;
}) {
  return (
    <Item mark={<NewsMark />} when={since(headline.time, now)} loud>
      {onChoose === undefined ? (
        <b>{headline.title}</b>
      ) : (
        <button type="button" class={css.choose} onClick={() => onChoose(headline)}>
          {headline.title}
        </button>
      )}{' '}
      {headline.detail}
    </Item>
  );
}

export function Feed({
  filter = 'all',
  most,
  onChoose,
}: {
  filter?: Filter;
  most: number;
  onChoose?: (headline: Headline) => void;
}) {
  const now = useNow();
  const lines = useComputed(() => world.value).value;
  if (lines === undefined) {
    return <p class={css.waiting}>Connecting to the exchange…</p>;
  }
  const shown = linesOf(lines.headlines, lines.remarks, filter, most);
  if (shown.length === 0) {
    return <p class={css.waiting}>Nothing yet. It gets loud when the market opens.</p>;
  }
  return (
    <ul class={css.feed}>
      {shown.map((line) =>
        line.headline !== undefined ? (
          <HeadlineLine key={line.key} headline={line.headline} now={now} onChoose={onChoose} />
        ) : line.remark !== undefined ? (
          <RemarkLine key={line.key} remark={line.remark} now={now} />
        ) : null,
      )}
    </ul>
  );
}
