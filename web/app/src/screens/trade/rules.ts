// What the ticket knows of the market's rules (§ Market rules), so that it can say why a choice is
// not to be had before the exchange refuses it. The exchange decides; this only saves the
// round trip, and where it says nothing the exchange is asked.

import type { OrderNew } from '@dse/api';

export type Kind = OrderNew['order_type'];
/** How long an order stands. `gtd` needs a time and is left to the API. */
export type Stands = Exclude<OrderNew['time_in_force'], 'gtd'>;

/** Why an order of this kind cannot stand this way in this phase, or nothing if it can. */
export function whyNot(stands: Stands, kind: Kind, phase: string | undefined): string | undefined {
  const stop = kind === 'stop' || kind === 'stop_limit';
  switch (stands) {
    case 'ioc':
    case 'fok':
      if (stop) {
        return 'not for a stop order';
      }
      return phase === 'continuous' ? undefined : 'only while the market is open';
    case 'at_the_open':
      if (stop) {
        return 'not for a stop order';
      }
      return phase === 'pre_open' || phase === 'paused'
        ? undefined
        : 'only before an auction opens trading';
    case 'at_the_close':
      if (stop) {
        return 'not for a stop order';
      }
      return phase === 'closed' ? 'only on a trading day' : undefined;
    case 'day':
    case 'gtc':
      return undefined;
  }
}

/** What a replacement does to the order's place in the queue at its price (§ Market rules). */
export function placeAfter(
  was: { price?: string | undefined; quantity: number },
  becomes: { price?: string | undefined; quantity: number },
): 'kept' | 'lost' {
  const samePrice = Number(was.price ?? 0) === Number(becomes.price ?? 0);
  return samePrice && becomes.quantity <= was.quantity ? 'kept' : 'lost';
}
