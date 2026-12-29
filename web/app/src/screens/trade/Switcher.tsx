// The symbol switcher (§ Website): the symbol the screen is on, and behind it every symbol to
// search by ticker or by company. `/` opens it from anywhere that is not a field.

import { useEffect, useId, useRef, useState } from 'preact/hooks';
import { instruments, stats, want, type Instrument } from '../../data/store';
import { change, price } from '../../format';
import { go } from '../../router';
import { Moved } from '../../ui';
import { Logo } from '../../ui/Logo';
import css from './trade.module.css';

function matches(one: Instrument, typed: string): boolean {
  const wanted = typed.trim().toLowerCase();
  return (
    wanted === '' ||
    one.symbol.toLowerCase().includes(wanted) ||
    one.name.toLowerCase().includes(wanted)
  );
}

export function Switcher({ current }: { current: Instrument }) {
  const [open, setOpen] = useState(false);
  const [typed, setTyped] = useState('');
  const [at, setAt] = useState(0);
  const box = useRef<HTMLDivElement>(null);
  const field = useRef<HTMLInputElement>(null);
  const list = useId();
  const found = instruments.value.filter((one) => matches(one, typed));

  const close = () => {
    setOpen(false);
    setTyped('');
    setAt(0);
  };
  const choose = (symbol: string) => {
    close();
    go(`/s/${symbol}`);
  };

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      const target = event.target as HTMLElement | null;
      const typing = target !== null && /^(INPUT|SELECT|TEXTAREA)$/.test(target.tagName);
      if (event.key === '/' && !typing && !event.metaKey && !event.ctrlKey && !event.altKey) {
        event.preventDefault();
        setOpen(true);
      }
    };
    const onPress = (event: PointerEvent) => {
      if (box.current !== null && !box.current.contains(event.target as Node)) {
        close();
      }
    };
    addEventListener('keydown', onKey);
    addEventListener('pointerdown', onPress);
    return () => {
      removeEventListener('keydown', onKey);
      removeEventListener('pointerdown', onPress);
    };
  }, []);
  useEffect(() => {
    if (open) {
      field.current?.focus();
    }
  }, [open]);
  // Where each of them trades now, for as long as somebody looks: what came with the list of
  // instruments is from when the page was opened, and between two trading days it has no prices.
  const symbols = instruments.value.map((one) => one.symbol).join(',');
  useEffect(
    () =>
      open && symbols !== ''
        ? want(symbols.split(',').map((symbol) => `stats:${symbol}`))
        : undefined,
    [open, symbols],
  );

  const onKey = (event: KeyboardEvent) => {
    if (event.key === 'Escape') {
      event.stopPropagation();
      close();
    } else if (event.key === 'ArrowDown' || event.key === 'ArrowUp') {
      event.preventDefault();
      const step = event.key === 'ArrowDown' ? 1 : -1;
      setAt((was) => (found.length === 0 ? 0 : (was + step + found.length) % found.length));
    } else if (event.key === 'Enter') {
      event.preventDefault();
      const chosen = found[Math.min(at, found.length - 1)];
      if (chosen !== undefined) {
        choose(chosen.symbol);
      }
    }
  };

  return (
    <div class={css.switcher} ref={box}>
      <button
        type="button"
        class={css.switch}
        aria-haspopup="listbox"
        aria-expanded={open}
        aria-label={`Symbol: ${current.symbol}. Change symbol`}
        onClick={() => (open ? close() : setOpen(true))}
      >
        <Logo symbol={current.symbol} size={24} />
        {current.symbol}
      </button>
      {open && (
        <div class={css.found}>
          <input
            ref={field}
            type="text"
            role="combobox"
            aria-label="Search symbols"
            aria-expanded="true"
            aria-controls={list}
            aria-activedescendant={
              found.length === 0 ? undefined : `${list}-${Math.min(at, found.length - 1)}`
            }
            autocomplete="off"
            placeholder="Ticker or company"
            value={typed}
            onInput={(event) => {
              setTyped(event.currentTarget.value);
              setAt(0);
            }}
            onKeyDown={onKey}
          />
          <ul id={list} role="listbox" aria-label="Symbols">
            {found.map((one, index) => {
              const day = stats.value[one.symbol];
              const last = day?.last ?? one.last;
              return (
                <li
                  key={one.symbol}
                  id={`${list}-${index}`}
                  role="option"
                  aria-selected={index === Math.min(at, found.length - 1)}
                  onPointerDown={(event) => {
                    event.preventDefault();
                    choose(one.symbol);
                  }}
                >
                  <Logo symbol={one.symbol} />
                  <strong>{one.symbol}</strong>
                  <span>{one.name}</span>
                  <span>{price(last)}</span>
                  <Moved
                    change={change(last, day?.previous_close ?? one.previous_close)}
                    part="percent"
                  />
                </li>
              );
            })}
            {found.length === 0 && (
              <li class={css.none}>No symbol or company matches “{typed}”.</li>
            )}
          </ul>
        </div>
      )}
    </div>
  );
}
