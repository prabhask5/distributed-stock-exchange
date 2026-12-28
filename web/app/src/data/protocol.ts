// What the page and its worker say to each other (§ Website). The worker holds the
// WebSocket, keeps the books and hands the page one frame of what changed, at most once
// per animation frame, however fast the exchange speaks.

import type {
  Account,
  Candle,
  ClientMessage,
  Error,
  Exec,
  FloorNews,
  Imbalance,
  Kick,
  Phase,
  Stats,
  Trade,
} from '@dse/api';

/** One price of a book. */
export interface Level {
  price: string;
  quantity: number;
  orders: number;
}

/** A book as it stands: bids from the best down, asks from the best up. */
export interface Book {
  symbol: string;
  bids: Level[];
  asks: Level[];
}

/** The last five minutes of the floor: of a symbol, or of all of them (`*`). */
export interface FloorView {
  of: string;
  /** The newest second. */
  time: string;
  /** The last price in each second, the newest last. */
  prices: readonly string[];
  sides: readonly {
    /** Absent for people. */
    firm?: string;
    bought: readonly number[];
    sold: readonly number[];
    trades: readonly number[];
  }[];
}

export type Link = 'connecting' | 'open' | 'closed';

/** A client message without what the worker adds (`v`). */
export type Request = ClientMessage extends infer M
  ? M extends { v: number }
    ? Omit<M, 'v'>
    : never
  : never;

export type ToWorker =
  /** Connect to the exchange at this address, and again whenever the connection is lost. */
  | { to: 'open'; url: string }
  /** The channels the page wants now: the worker subscribes to and leaves what differs. */
  | { to: 'want'; channels: string[] }
  /** An order, a cancel or a replace. Its answer comes back in a frame's `answers`. */
  | { to: 'send'; request: Request }
  /** Connect anew: who the page is has changed (it has a session now, or none). */
  | { to: 'again' };

/** What changed since the last frame. A member that is absent did not change. */
export interface Frame {
  /** `open` once the exchange has said that it sends what was asked for: what the page asks of
   * its record from then on leaves no gap. */
  link?: Link;
  /** The same of the account's reports. */
  accountFollowed?: true;
  /** Whole books, each replacing the one the page had. */
  books?: Book[];
  /** Prints since the last frame, oldest first. */
  trades?: Trade[];
  stats?: Stats[];
  imbalances?: Imbalance[];
  phases?: Phase[];
  /** The candle being made, by `symbol:interval`. */
  candles?: Candle[];
  /** The floor as it stands, whole. */
  floors?: FloorView[];
  floorNews?: FloorNews;
  account?: Account;
  execs?: Exec[];
  /** `ack` (no `error`) or `error` for each request answered. */
  answers?: { id: string; error?: Error }[];
  kick?: Kick['reason'];
  /** The gateway the connection is to. */
  gateway?: string;
}
