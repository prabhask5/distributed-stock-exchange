// Your place in the queue (§ Website): how many shares wait in front of an order at its price.
// The exchange tells how many wait at a price and not whose, so this is worked out: an order goes
// to the back when it comes; what trades at the best price trades at the front; and of what is
// taken away further back nobody knows whether it stood in front, so a fair part of it did.

export interface Place {
  price: string;
  /** Shares in front of it. */
  ahead: number;
  /** All that waited at its price when it was last looked at. */
  waiting: number;
}

export interface Waits {
  price: string;
  leaves: number;
}

/** Where an order stands now that `waiting` shares wait at its price, which is the best one of its
 * side when `best`. `before` is where it stood; nothing for one that was not seen yet. */
export function placeOf(
  before: Place | undefined,
  order: Waits,
  waiting: number,
  best: boolean,
): Place {
  const others = Math.max(0, waiting - order.leaves);
  if (before === undefined || Number(before.price) !== Number(order.price)) {
    return { price: order.price, ahead: others, waiting };
  }
  const gone = Math.max(0, before.waiting - waiting);
  const held = Math.max(1, before.waiting - order.leaves);
  const passed = best ? gone : (gone * before.ahead) / held;
  return {
    price: order.price,
    ahead: Math.min(others, Math.max(0, Math.round(before.ahead - passed))),
    waiting,
  };
}
