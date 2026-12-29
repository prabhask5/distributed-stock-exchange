// The primitives every screen is made of (§ Website): a button, tabs, a choice of one among a
// few, a field with steppers, a badge, a figure that says which way it went, a dialog.

import type { ComponentChildren, JSX } from 'preact';
import { useEffect, useId, useRef } from 'preact/hooks';
import { type Change, price, type Stand } from '../format';
import css from './ui.module.css';

function classes(...names: (string | false | undefined)[]): string {
  return names.filter(Boolean).join(' ');
}

type ButtonProps = Omit<JSX.IntrinsicElements['button'], 'kind'> & {
  kind?: 'plain' | 'primary' | 'buy' | 'sell' | 'quiet';
  wide?: boolean;
};

export function Button({
  kind = 'plain',
  wide = false,
  class: extra,
  type = 'button',
  ...rest
}: ButtonProps) {
  return (
    <button
      type={type}
      class={classes(
        css.button,
        kind !== 'plain' && css[kind],
        wide && css.wide,
        extra as string | undefined,
      )}
      {...rest}
    />
  );
}

interface TabsProps<T extends string> {
  /** What the tabs choose between, for a screen reader. */
  label: string;
  tabs: readonly { id: T; name: string; count?: number }[];
  chosen: T;
  onChoose: (id: T) => void;
}

/** Tabs: left and right move between them, as the pattern asks. */
export function Tabs<T extends string>({ label, tabs, chosen, onChoose }: TabsProps<T>) {
  const onKey = (event: KeyboardEvent) => {
    const at = tabs.findIndex((tab) => tab.id === chosen);
    const step = event.key === 'ArrowRight' ? 1 : event.key === 'ArrowLeft' ? -1 : 0;
    const next = tabs[(at + step + tabs.length) % tabs.length];
    if (step !== 0 && next !== undefined) {
      event.preventDefault();
      onChoose(next.id);
      const buttons = (event.currentTarget as HTMLElement).querySelectorAll('button');
      buttons[tabs.indexOf(next)]?.focus();
    }
  };
  return (
    <div class={css.tabs} role="tablist" aria-label={label} onKeyDown={onKey}>
      {tabs.map((tab) => (
        <button
          key={tab.id}
          type="button"
          role="tab"
          class={css.tab}
          aria-selected={tab.id === chosen}
          tabIndex={tab.id === chosen ? 0 : -1}
          onClick={() => onChoose(tab.id)}
        >
          {tab.name}
          {tab.count !== undefined && tab.count > 0 && <span class={css.count}>{tab.count}</span>}
        </button>
      ))}
    </div>
  );
}

interface ChoiceProps<T extends string> {
  label: string;
  options: readonly { id: T; name: string; tone?: 'up' | 'down' }[];
  chosen: T;
  onChoose: (id: T) => void;
  /** Two to a row, for more than fit side by side. */
  wrap?: boolean;
}

/** One of a few, all of them in sight. */
export function Choice<T extends string>({
  label,
  options,
  chosen,
  onChoose,
  wrap = false,
}: ChoiceProps<T>) {
  return (
    <div class={classes(css.choice, wrap && css.wrap)} role="radiogroup" aria-label={label}>
      {options.map((option) => (
        <button
          key={option.id}
          type="button"
          role="radio"
          class={classes(css.option, option.tone && css[option.tone])}
          aria-checked={option.id === chosen}
          onClick={() => onChoose(option.id)}
        >
          {option.name}
        </button>
      ))}
    </div>
  );
}

interface FieldProps {
  label: string;
  /** Said beside the label: what the field is measured against. */
  hint?: ComponentChildren;
  value: string;
  onInput: (value: string) => void;
  /** With this, the field has a button to either side that moves it a step. */
  onStep?: (steps: 1 | -1) => void;
  inputMode?: 'decimal' | 'numeric' | 'text';
  disabled?: boolean;
}

/** A figure to type, or to step with the buttons or the up and down keys. */
export function Field({
  label,
  hint,
  value,
  onInput,
  onStep,
  inputMode = 'decimal',
  disabled = false,
}: FieldProps) {
  const id = useId();
  const onKey = (event: KeyboardEvent) => {
    if (onStep !== undefined && (event.key === 'ArrowUp' || event.key === 'ArrowDown')) {
      event.preventDefault();
      onStep(event.key === 'ArrowUp' ? 1 : -1);
    }
  };
  return (
    <div class={css.field}>
      <span class={css.label}>
        <label for={id}>{label}</label>
        {hint !== undefined && <span>{hint}</span>}
      </span>
      <span class={css.input}>
        <input
          id={id}
          type="text"
          inputMode={inputMode}
          autocomplete="off"
          value={value}
          disabled={disabled}
          onInput={(event) => onInput(event.currentTarget.value)}
          onKeyDown={onKey}
        />
        {onStep !== undefined && (
          <>
            <button
              type="button"
              class={css.step}
              tabIndex={-1}
              aria-label={`${label} down`}
              onClick={() => onStep(-1)}
            >
              −
            </button>
            <button
              type="button"
              class={css.step}
              tabIndex={-1}
              aria-label={`${label} up`}
              onClick={() => onStep(1)}
            >
              +
            </button>
          </>
        )}
      </span>
    </div>
  );
}

interface SelectProps<T extends string> {
  label: string;
  options: readonly { id: T; name: string; disabled?: boolean }[];
  chosen: T;
  onChoose: (id: T) => void;
  /** The label is for a screen reader alone: what stands around it says it already. */
  bare?: boolean;
}

/** One of several, of which one is in sight: the browser's own list, which every hand knows. */
export function Select<T extends string>({
  label,
  options,
  chosen,
  onChoose,
  bare = false,
}: SelectProps<T>) {
  const id = useId();
  return (
    <div class={css.field}>
      <span class={bare ? 'quiet' : css.label}>
        <label for={id}>{label}</label>
      </span>
      <select
        id={id}
        class={css.select}
        value={chosen}
        onChange={(event) => onChoose(event.currentTarget.value as T)}
      >
        {options.map((option) => (
          <option key={option.id} value={option.id} disabled={option.disabled === true}>
            {option.name}
          </option>
        ))}
      </select>
    </div>
  );
}

export function Badge({
  tone = 'plain',
  children,
}: {
  tone?: 'plain' | 'live' | 'alarm';
  children: ComponentChildren;
}) {
  return <span class={classes(css.badge, tone !== 'plain' && css[tone])}>{children}</span>;
}

/** What a symbol trades at; quieter where it is yesterday's close, because today has no trade yet. */
export function Last({ at }: { at: Stand }) {
  return at.closed ? (
    <span class={css.flat} title="Last close">
      {price(at.price)}
    </span>
  ) : (
    <>{price(at.price)}</>
  );
}

/** A change with its arrow: the direction is never said by colour alone. */
export function Moved({
  change,
  part = 'both',
}: {
  change: Change | undefined;
  part?: 'both' | 'percent' | 'amount';
}) {
  if (change === undefined) {
    return <span class={css.flat}>–</span>;
  }
  const arrow = change.direction === 'up' ? '▲' : change.direction === 'down' ? '▼' : '';
  return (
    <span class={css[change.direction]}>
      {arrow !== '' && <span aria-hidden="true">{arrow} </span>}
      {part !== 'percent' && change.amount}
      {part === 'both' && ' '}
      {part !== 'amount' && change.percent}
    </span>
  );
}

export function tone(direction: 'up' | 'down' | 'flat' | undefined): string {
  return direction === undefined ? '' : (css[direction] ?? '');
}

/** A dialog over the screen. Focus goes into it; with `onClose`, Escape closes it. */
export function Dialog({
  title,
  onClose,
  children,
}: {
  title: string;
  onClose?: () => void;
  children: ComponentChildren;
}) {
  const box = useRef<HTMLDivElement>(null);
  useEffect(() => {
    box.current?.querySelector<HTMLElement>('button, input')?.focus();
  }, []);
  const onKey = (event: KeyboardEvent) => {
    if (event.key === 'Escape' && onClose !== undefined) {
      onClose();
    }
  };
  return (
    <div class={css.veil} onKeyDown={onKey}>
      <div ref={box} class={css.dialog} role="dialog" aria-modal="true" aria-label={title}>
        {children}
      </div>
    </div>
  );
}

export function Empty({ children }: { children: ComponentChildren }) {
  return <p class={css.empty}>{children}</p>;
}

export function Notice({ children }: { children: ComponentChildren }) {
  return (
    <p class={css.notice} role="status">
      {children}
    </p>
  );
}
