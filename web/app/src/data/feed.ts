// The worker's part that is not a worker: the exchange's messages in, frames out. It knows
// nothing of sockets or timers, so that it can be tested by handing it messages.

import type {
  BookSnapshot,
  BookUpdate,
  ClientMessage,
  FloorSnapshot,
  FloorUpdate,
  ServerMessage,
} from '@dse/api';
import type { Book, FloorView, Frame, Level, Request } from './protocol';

/** Levels of a side the page is shown at most (the deepest a subscription can ask for). */
const kDepth = 50;

/** Seconds of the floor that are shown. */
const kFloorSeconds = 300;

interface Sides {
  bids: Map<string, Level>;
  asks: Map<string, Level>;
  /** The number of the last update applied. */
  seq: number;
  dirty: boolean;
}

function apply(side: Map<string, Level>, levels: Level[]): void {
  for (const level of levels) {
    if (level.quantity > 0) {
      side.set(level.price, level);
    } else {
      side.delete(level.price);
    }
  }
}

function sorted(side: Map<string, Level>, best: 'highest' | 'lowest'): Level[] {
  const sign = best === 'highest' ? -1 : 1;
  return [...side.values()]
    .sort((a, b) => sign * (Number(a.price) - Number(b.price)))
    .slice(0, kDepth);
}

/** The channel that brings a symbol's book, among those wanted. */
function bookChannel(channels: Iterable<string>, symbol: string): string | undefined {
  for (const channel of channels) {
    const [kind, of] = channel.split(':');
    if (kind === 'book' && of === symbol) {
      return channel;
    }
  }
  return undefined;
}

/** `values` with one more, and the first gone when there are too many. */
function pushed<T>(values: readonly T[], next: T): T[] {
  return [...values, next].slice(-kFloorSeconds);
}

export class Feed {
  private readonly floors = new Map<string, FloorView>();
  private readonly books = new Map<string, Sides>();
  private wanted = new Set<string>();
  private subscribed = new Set<string>();
  private pending: Frame = {};
  private connected = false;
  private next = 0;
  /** The request that a new connection began with, until it is answered. */
  private first: string | undefined;
  /** The one that asked for the account's reports. */
  private account: string | undefined;
  private gateway: string | undefined;

  /** `send` puts a message on the connection; it is only called while there is one. */
  constructor(private readonly send: (message: ClientMessage) => void) {}

  /** The connection is there: everything wanted is asked for from the start. */
  opened(): void {
    this.connected = true;
    this.subscribed = new Set();
    this.books.clear();
    this.floors.clear();
    this.first = this.reconcile();
    if (this.first === undefined) {
      this.pending.link = 'open';
    }
  }

  closed(): void {
    this.connected = false;
    this.first = undefined;
    this.account = undefined;
    this.subscribed = new Set();
    this.pending.link = 'closed';
  }

  connecting(): void {
    this.pending.link = 'connecting';
  }

  want(channels: string[]): void {
    this.wanted = new Set(channels);
    for (const symbol of this.books.keys()) {
      if (bookChannel(this.wanted, symbol) === undefined) {
        this.books.delete(symbol);
      }
    }
    for (const of of this.floors.keys()) {
      if (!this.wanted.has(`floor:${of}`)) {
        this.floors.delete(of);
      }
    }
    this.reconcile();
  }

  /** A request of the page's; false when there is no connection to send it on. */
  request(request: Request): boolean {
    if (!this.connected) {
      return false;
    }
    this.send({ ...request, v: 1 } as ClientMessage);
    return true;
  }

  /** A message of the exchange's. */
  message(message: ServerMessage): void {
    const frame = this.pending;
    switch (message.type) {
      case 'book.snapshot':
        this.snapshot(message);
        break;
      case 'book.update':
        this.update(message);
        break;
      case 'trade':
        (frame.trades ??= []).push(message);
        break;
      case 'stats':
        // Only where a symbol stands now matters.
        frame.stats = [
          ...(frame.stats ?? []).filter((old) => old.symbol !== message.symbol),
          message,
        ];
        break;
      case 'imbalance':
        frame.imbalances = [
          ...(frame.imbalances ?? []).filter((old) => old.symbol !== message.symbol),
          message,
        ];
        break;
      case 'phase':
        (frame.phases ??= []).push(message);
        break;
      case 'candle':
        frame.candles = [
          ...(frame.candles ?? []).filter(
            (old) =>
              old.symbol !== message.symbol ||
              old.interval !== message.interval ||
              old.time !== message.time,
          ),
          message,
        ];
        break;
      case 'floor.snapshot':
        this.floor(message);
        break;
      case 'floor.update':
        this.second(message);
        break;
      case 'floor.news':
        frame.floorNews = message;
        break;
      case 'account':
        frame.account = message;
        break;
      case 'exec':
        (frame.execs ??= []).push(message);
        break;
      case 'ack':
        if (message.id === this.account) {
          this.account = undefined;
          frame.accountFollowed = true;
        }
        this.answered(message.id);
        if (!message.id.startsWith('~')) {
          (frame.answers ??= []).push({ id: message.id });
        }
        break;
      case 'error':
        this.answered(message.id);
        if (message.id !== undefined && !message.id.startsWith('~')) {
          (frame.answers ??= []).push({ id: message.id, error: message });
        }
        break;
      case 'kick':
        frame.kick = message.reason;
        break;
      case 'pong':
        if (message.gateway !== undefined && message.gateway !== this.gateway) {
          this.gateway = message.gateway;
          frame.gateway = message.gateway;
        }
        break;
    }
  }

  /** What changed since the last call, or nothing. */
  take(): Frame | undefined {
    const frame = this.pending;
    for (const [symbol, sides] of this.books) {
      if (sides.dirty) {
        sides.dirty = false;
        (frame.books ??= []).push(this.book(symbol, sides));
      }
    }
    if (Object.keys(frame).length === 0) {
      return undefined;
    }
    this.pending = {};
    return frame;
  }

  /** Says the connection is alive (the exchange closes one that says nothing for two minutes). */
  ping(): void {
    if (this.connected) {
      this.send({ type: 'ping', v: 1, id: this.own() });
    }
  }

  private book(symbol: string, sides: Sides): Book {
    return { symbol, bids: sorted(sides.bids, 'highest'), asks: sorted(sides.asks, 'lowest') };
  }

  private snapshot(message: BookSnapshot): void {
    const sides: Sides = { bids: new Map(), asks: new Map(), seq: message.seq, dirty: true };
    apply(sides.bids, message.bids);
    apply(sides.asks, message.asks);
    this.books.set(message.symbol, sides);
  }

  private update(message: BookUpdate): void {
    const sides = this.books.get(message.symbol);
    if (sides === undefined) {
      // Before its snapshot, or after it was given up: the snapshot to come has it.
      return;
    }
    if (message.seq <= sides.seq) {
      return;
    }
    if (message.seq !== sides.seq + 1) {
      // A hole: the book cannot be trusted. Asked for again, it starts with a snapshot.
      this.books.delete(message.symbol);
      const channel = bookChannel(this.subscribed, message.symbol);
      if (channel !== undefined) {
        this.send({ type: 'unsubscribe', v: 1, id: this.own(), channels: [channel] });
        this.send({ type: 'subscribe', v: 1, id: this.own(), channels: [channel] });
      }
      return;
    }
    sides.seq = message.seq;
    sides.dirty = true;
    apply(sides.bids, message.bids);
    apply(sides.asks, message.asks);
  }

  private show(view: FloorView): void {
    this.floors.set(view.of, view);
    this.pending.floors = [
      ...(this.pending.floors ?? []).filter((old) => old.of !== view.of),
      view,
    ];
  }

  private floor(message: FloorSnapshot): void {
    this.show({
      of: message.symbol ?? '*',
      time: message.time,
      prices: message.prices ?? [],
      sides: message.sides,
    });
  }

  /** The next second: every side moves on by one, those that did not trade with nothing. */
  private second(message: FloorUpdate): void {
    const of = message.symbol ?? '*';
    const view = this.floors.get(of);
    if (view === undefined) {
      return;
    }
    const step = Date.parse(message.time) - Date.parse(view.time);
    if (step <= 0) {
      return;
    }
    if (step !== 1000) {
      // Seconds were lost: asked for again, it starts with all of them.
      this.floors.delete(of);
      const channels = [`floor:${of}`];
      this.send({ type: 'unsubscribe', v: 1, id: this.own(), channels });
      this.send({ type: 'subscribe', v: 1, id: this.own(), channels });
      return;
    }
    this.show({
      of,
      time: message.time,
      prices: message.price === undefined ? view.prices : pushed(view.prices, message.price),
      sides: view.sides.map((side) => {
        const now = message.sides.find((one) => one.firm === side.firm);
        return {
          ...side,
          bought: pushed(side.bought, now?.bought ?? 0),
          sold: pushed(side.sold, now?.sold ?? 0),
          trades: pushed(side.trades, now?.trades ?? 0),
        };
      }),
    });
  }

  /** The first request of a connection has its answer: the stream has begun. */
  private answered(id: string | undefined): void {
    if (id !== undefined && id === this.first) {
      this.first = undefined;
      this.pending.link = 'open';
    }
  }

  /**
   * Subscribes to what is wanted and not had, and leaves what is had and not wanted. The market
   * and the account are asked for apart: the exchange answers a request as one, and who the
   * account is can take it longer. Returns the id of the request for the market, if there is one.
   */
  private reconcile(): string | undefined {
    if (!this.connected) {
      return undefined;
    }
    const leave = [...this.subscribed].filter((channel) => !this.wanted.has(channel));
    const join = [...this.wanted].filter((channel) => !this.subscribed.has(channel));
    if (leave.length > 0) {
      this.send({ type: 'unsubscribe', v: 1, id: this.own(), channels: leave });
    }
    this.subscribed = new Set(this.wanted);
    const market = join.filter((channel) => channel !== 'account');
    const id = market.length > 0 ? this.own() : undefined;
    if (id !== undefined) {
      this.send({ type: 'subscribe', v: 1, id, channels: market });
    }
    if (join.length > market.length) {
      this.account = this.own();
      this.send({ type: 'subscribe', v: 1, id: this.account, channels: ['account'] });
    }
    return id;
  }

  /** An id for a request of the worker's own: its answer is not the page's business. */
  private own(): string {
    this.next += 1;
    return `~${this.next}`;
  }
}
