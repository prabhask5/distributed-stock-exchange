// What was made or lost, with its sign and its arrow: never by colour alone.

import { money } from '../../format';
import { Moved } from '../../ui';

/** `▲ +$18,220`, `▼ −$84.00`: with `cents` to the cent, without in whole dollars. */
export function Made({ value, cents = false }: { value: string | undefined; cents?: boolean }) {
  if (value === undefined) {
    return <Moved change={undefined} />;
  }
  const amount = cents ? Number(value) : Math.trunc(Number(value));
  const text = money(Math.abs(amount));
  const direction = amount > 0 ? 'up' : amount < 0 ? 'down' : 'flat';
  const sign = direction === 'up' ? '+' : direction === 'down' ? '−' : '';
  return (
    <Moved
      part="amount"
      change={{ amount: `${sign}${cents ? text : text.slice(0, -3)}`, percent: '', direction }}
    />
  );
}
