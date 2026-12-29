// The bells (§ Website): how long until the market opens or closes, and when it does, a bell that
// is seen on every page and heard by who has asked for it.

import { signal } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import { breaking, markets, phases, want } from '../data/store';
import { countdown, nextName, phaseName } from '../format';
import { NewsMark, useNow } from '../screens/world/Feed';
import { follow } from '../router';
import css from './shell.module.css';

const kSound = 'dse:bell';
const kShownMs = 7_000;

function remembered(): boolean {
  try {
    return localStorage.getItem(kSound) === 'on';
  } catch {
    return false; // a browser that keeps nothing
  }
}

const sound = signal(remembered());
let audio: AudioContext | undefined;

/** Three strokes of a bell, made on the spot: a few tones that fade, the higher ones sooner. */
function ring(): void {
  audio ??= new AudioContext();
  const out = audio;
  for (let stroke = 0; stroke < 3; stroke += 1) {
    const at = out.currentTime + 0.05 + stroke * 0.55;
    [1, 2.76, 5.4].forEach((part, i) => {
      const tone = out.createOscillator();
      const loud = out.createGain();
      tone.frequency.value = 620 * part;
      loud.gain.setValueAtTime(0.16 / (i + 1), at);
      loud.gain.exponentialRampToValueAtTime(0.0001, at + 1.6 / (i + 1));
      tone.connect(loud).connect(out.destination);
      tone.start(at);
      tone.stop(at + 1.7);
    });
  }
}

function toggle(): void {
  sound.value = !sound.value;
  try {
    localStorage.setItem(kSound, sound.value ? 'on' : 'off');
  } catch {
    // It lasts as long as the page, then.
  }
  if (sound.value) {
    ring();
  }
}

function Bell({ struck = true }: { struck?: boolean }) {
  return (
    <svg viewBox="0 0 32 32" width={18} height={18} aria-hidden="true">
      <path
        d="M16 4c5 0 8 4 8 10v6l3 4H5l3-4v-6c0-6 3-10 8-10zM12.5 26h7a3.5 3 0 0 1-7 0z"
        fill="currentColor"
      />
      {!struck && <path d="M5 4 27 28" stroke="currentColor" stroke-width="3" />}
    </svg>
  );
}

/** Of the first market, whose bells are everybody's: they ring at one time. */
function useMarket() {
  const market = markets.value[0];
  const name = market?.name;
  useEffect(() => (name === undefined ? undefined : want([`market:${name}`])), [name]);
  return name === undefined ? undefined : phases.value[name];
}

export function Bells() {
  const phase = useMarket();
  const now = useNow();
  if (phase === undefined) {
    return null;
  }
  const next = nextName(phase.phase);
  return (
    <div class={css.bells}>
      <span>
        {phaseName(phase.phase)}
        {phase.until !== undefined && next !== undefined && (
          <small>
            <i>{next} </i>
            {countdown(phase.until, now)}
          </small>
        )}
      </span>
      <button
        type="button"
        aria-pressed={sound.value}
        aria-label="Ring the opening and closing bells"
        title={sound.value ? 'The bells can be heard' : 'The bells are silent'}
        onClick={toggle}
      >
        <Bell struck={sound.value} />
      </button>
    </div>
  );
}

/** The same on a phone, whose top bar has no room for it: under More. */
export function SoundItem() {
  return (
    <button type="button" class={css.soundItem} aria-pressed={sound.value} onClick={toggle}>
      <Bell struck={sound.value} />
      {sound.value ? 'Bells can be heard' : 'Bells are silent'}
    </button>
  );
}

/** What everybody is to notice, wherever they are: a bell, or a headline. */
export function Happens() {
  const phase = useMarket()?.phase;
  const before = useRef(phase);
  const [bell, setBell] = useState<'open' | 'closed'>();
  const headline = breaking.value;
  const first = useRef(headline?.id);
  const [shown, setShown] = useState<string>();
  useEffect(() => {
    const was = before.current;
    before.current = phase;
    // Only what happens while the page looks on: not where it finds the market.
    const rung =
      was === 'pre_open' && phase === 'continuous'
        ? 'open'
        : was !== undefined && was !== 'closed' && phase === 'closed'
          ? 'closed'
          : undefined;
    if (rung === undefined) {
      return undefined;
    }
    setBell(rung);
    if (sound.value) {
      ring();
    }
    const over = setTimeout(() => setBell(undefined), kShownMs);
    return () => clearTimeout(over);
  }, [phase]);
  useEffect(() => {
    if (headline === undefined || headline.id === first.current) {
      return undefined;
    }
    setShown(headline.id);
    const over = setTimeout(() => setShown(undefined), kShownMs);
    return () => clearTimeout(over);
  }, [headline?.id]);
  return (
    <div role="status">
      {bell !== undefined && (
        <p class={`${css.happens} ${css.rings}`}>
          <Bell />
          <b>{bell === 'open' ? 'The market is open.' : 'The market is closed.'}</b>{' '}
          <a href="/wire" onClick={(event) => follow(event, '/wire')}>
            {bell === 'open' ? 'See what is on today' : 'See how the day went'}
          </a>
        </p>
      )}
      {shown !== undefined && headline !== undefined && (
        <p class={css.happens}>
          <NewsMark size={18} />
          <a href="/wire" onClick={(event) => follow(event, '/wire')}>
            {headline.title}
          </a>
          <span>{headline.detail}</span>
        </p>
      )}
    </div>
  );
}
