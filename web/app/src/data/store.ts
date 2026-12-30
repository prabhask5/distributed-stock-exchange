// What the terminal knows, as signals (§ Website). The worker's frames are applied here once
// per animation frame, so a screen redraws at most that often however fast the exchange speaks.

import type {
  Account,
  AccountView,
  Candle,
  Error as ApiFault,
  Exec,
  Imbalance,
  Instruments,
  Kick,
  Markets,
  Phase,
  SiteConfig,
  Stats,
  Trade,
  WorldSnapshot,
  WorldTrades,
} from '@dse/api';
import { batch, signal } from '@preact/signals';
import { learn } from '../screens/firms/firms';
import { api } from './http';
import type { Book, Frame, Link, Request, ToWorker } from './protocol';

export type Instrument = Instruments['instruments'][number];
export type Market = Markets['markets'][number];

/** An order of the account's that is open, as its last report left it. */
export type OpenOrder = Exec;

/** Prints kept of a symbol: what a tape shows and a little more. */
const kTape = 200;
const kFills = 200;

export const link = signal<Link>('connecting');
export const books = signal<Readonly<Record<string, Book>>>({});
export const tapes = signal<Readonly<Record<string, readonly Trade[]>>>({});
export const stats = signal<Readonly<Record<string, Stats>>>({});
/** What an auction would do now, by symbol (during a call). */
export const imbalances = signal<Readonly<Record<string, Imbalance>>>({});
/** A market's phase by its name, and a symbol's own (a pause, a halt) by `market/symbol`. */
export const phases = signal<Readonly<Record<string, Phase>>>({});
/** The candle being made, by `symbol:interval`. */
export const candles = signal<Readonly<Record<string, Candle>>>({});
/** The world of the exchange (§ News): the index, the mood, the last headlines and remarks. */
export interface World {
  index: WorldSnapshot['index'];
  mood: WorldSnapshot['mood'];
  pause: WorldSnapshot['pause'];
  /** Trades in each of the last seconds, the newest last, and the dollars in the last one. */
  trades: readonly number[];
  dollars: number;
  /** The index in each second since the page looked. */
  trail: readonly number[];
  headlines: WorldSnapshot['headlines'];
  remarks: WorldSnapshot['remarks'];
}
export const world = signal<World | undefined>(undefined);
/** Who traded what in the last seconds, the newest last. */
export const moves = signal<readonly WorldTrades[]>([]);
/** The headline that came last while the page was open, for those who are to notice. */
export const breaking = signal<WorldSnapshot['headlines'][number] | undefined>(undefined);
export const balances = signal<Account | undefined>(undefined);
/** Open orders by the exchange's id, newest last. */
export const orders = signal<ReadonlyMap<string, OpenOrder>>(new Map());
/** The account's fills, newest first. */
export const fills = signal<readonly Exec[]>([]);
/** The last thing the exchange refused, for the ticket to show. */
export const refusal = signal<Exec | undefined>(undefined);
export const kicked = signal<Kick['reason'] | undefined>(undefined);

/** Who the browser is: `undefined` until asked, `null` when it has no session. */
export const me = signal<AccountView | null | undefined>(undefined);
export const instruments = signal<readonly Instrument[]>([]);
export const markets = signal<readonly Market[]>([]);
/** What this exchange offers: sign-in with GitHub, Turnstile. */
export const site = signal<SiteConfig | undefined>(undefined);
/**
 * What the sign-in with GitHub came back with (§ Web API sends the browser to `/?auth=…`):
 * signed in, a guest account to decide about, or a sign-in that failed.
 */
export const signIn = signal<'github' | 'merge' | 'failed' | undefined>(undefined);

/** The gateway this page's connection is to, by its name in the topology. */
export const gateway = signal<string | undefined>(undefined);

/** How often the connection has come back: what was missed meanwhile is asked for anew. */
export const returns = signal(0);

/** A hidden page has no animation frames: what came is applied this often all the same. */
const kHiddenMs = 1_000;
const kLostText =
  'The connection was lost before the exchange answered. See whether it is among your orders before you send it again.';

let worker: Worker | undefined;
let queued: Frame[] = [];
/** Ends the wait for the next drawing, when there is one. */
let drawing: (() => void) | undefined;
let wasOpen = false;
/** The orders a report has come for since the connection was made: newer than any list. */
let reported = new Set<string>();
const waiting = new Map<string, (fault: ApiFault | undefined) => void>();
const wants = new Map<number, readonly string[]>();
let nextWant = 0;
let nextRequest = 0;

function tell(message: ToWorker): void {
  worker?.postMessage(message);
}

function isOpen(report: Exec): boolean {
  return report.status === 'open' || report.status === 'partially_filled';
}

function applyExecs(reports: readonly Exec[]): void {
  const open = new Map(orders.value);
  let filled = fills.value;
  for (const report of reports) {
    if (report.exec_type === 'trade') {
      filled = [report, ...filled].slice(0, kFills);
    }
    if (report.exec_type === 'rejected' || report.exec_type === 'cancel_rejected') {
      refusal.value = report;
    }
    if (
      report.order_id === undefined ||
      report.exec_type === 'cancel_rejected' ||
      report.exec_type === 'mass_cancel_done'
    ) {
      continue;
    }
    reported.add(report.order_id);
    if (isOpen(report)) {
      open.set(report.order_id, report);
    } else {
      open.delete(report.order_id);
    }
  }
  orders.value = open;
  fills.value = filled;
}

/** The connection is there, or gone: what that means for what the page had. */
function linked(now: Link): void {
  link.value = now;
  if (now !== 'open') {
    // Nobody answers these any more.
    const unanswered = [...waiting.values()];
    waiting.clear();
    unanswered.forEach((answer) =>
      answer({ type: 'error', v: 1, code: 'connection_lost', text: kLostText }),
    );
  } else {
    reported = new Set();
    // Whoever follows a market is told at once how it stands: what the page had is of before.
    phases.value = {};
    if (wasOpen) {
      returns.value += 1;
      void persist(comeBack);
      // The exchange may have been started anew meanwhile, with more to trade.
      void persist(loadListed);
    }
    wasOpen = true;
  }
}

/** A tape with more prints: each once, the newest first. */
function withPrints(tape: readonly Trade[] | undefined, more: readonly Trade[]): Trade[] {
  const all = new Map([...(tape ?? []), ...more].map((print) => [print.trade_id, print]));
  return [...all.values()].sort((a, b) => Number(b.trade_id) - Number(a.trade_id)).slice(0, kTape);
}

/** The record is this far behind what the page is told at the most: asked again after it, it has
 * all from before the page was told anything. */
export const kRecordedWithinMs = 1_500;

/** What was printed before the page followed the symbol, or while its connection was away. */
export async function loadTape(symbol: string): Promise<void> {
  const { trades } = await api.trades(symbol);
  const prints = trades.map((print): Trade => ({ ...print, type: 'trade', v: 1, symbol }));
  tapes.value = { ...tapes.value, [symbol]: withPrints(tapes.value[symbol], prints) };
}

const kTrail = 300;
const kSecondsShown = 90;
const kHeadlines = 60;
const kRemarks = 80;
const kMoves = 60;

function applyWorld(frame: Frame): void {
  let now = world.value;
  if (frame.world !== undefined) {
    const { index, mood, pause, trades, headlines, remarks } = frame.world;
    now = {
      index,
      mood,
      pause,
      trades,
      dollars: 0,
      trail: now?.trail ?? [Number(index.value)],
      headlines,
      remarks,
    };
  }
  if (now === undefined) {
    return;
  }
  for (const update of frame.worldUpdates ?? []) {
    now = {
      ...now,
      index: update.index,
      mood: update.mood,
      pause: update.pause,
      trades: [...now.trades, update.trades].slice(-kSecondsShown),
      dollars: update.dollars,
      trail: [...now.trail, Number(update.index.value)].slice(-kTrail),
      remarks:
        update.remarks.length === 0
          ? now.remarks
          : [...update.remarks, ...now.remarks].slice(0, kRemarks),
    };
  }
  for (const headline of frame.headlines ?? []) {
    now = { ...now, headlines: [headline, ...now.headlines].slice(0, kHeadlines) };
    breaking.value = headline;
  }
  world.value = now;
  if (frame.moves !== undefined) {
    moves.value = [...moves.value, ...frame.moves].slice(-kMoves);
  }
}

function apply(frame: Frame): void {
  if (frame.link !== undefined) {
    linked(frame.link);
  }
  if (frame.books !== undefined) {
    const next = { ...books.value };
    for (const book of frame.books) {
      next[book.symbol] = book;
    }
    books.value = next;
  }
  if (frame.trades !== undefined) {
    const next: Record<string, readonly Trade[]> = { ...tapes.value };
    for (const symbol of new Set(frame.trades.map((trade) => trade.symbol))) {
      next[symbol] = withPrints(
        next[symbol],
        frame.trades.filter((trade) => trade.symbol === symbol),
      );
    }
    tapes.value = next;
  }
  if (frame.stats !== undefined) {
    stats.value = {
      ...stats.value,
      ...Object.fromEntries(frame.stats.map((one) => [one.symbol, one])),
    };
  }
  if (frame.imbalances !== undefined) {
    imbalances.value = {
      ...imbalances.value,
      ...Object.fromEntries(frame.imbalances.map((one) => [one.symbol, one])),
    };
  }
  if (frame.phases !== undefined) {
    const next = { ...phases.value };
    for (const phase of frame.phases) {
      next[phase.symbol === undefined ? phase.market : `${phase.market}/${phase.symbol}`] = phase;
    }
    phases.value = next;
  }
  if (frame.candles !== undefined) {
    candles.value = {
      ...candles.value,
      ...Object.fromEntries(frame.candles.map((one) => [`${one.symbol}:${one.interval}`, one])),
    };
  }
  applyWorld(frame);
  if (frame.account !== undefined) {
    balances.value = frame.account;
  }
  if (frame.accountFollowed === true) {
    // What is open now, for all that is reported from here on; and what the record did not have yet.
    void persist(refreshOrders);
    setTimeout(() => void persist(refreshOrders), kRecordedWithinMs);
  }
  if (frame.execs !== undefined) {
    applyExecs(frame.execs);
  }
  // Asked to connect again, the worker does (the exchange was replaced by a newer one): that is
  // no more to its visitor than a connection that was lost for a moment.
  if (frame.kick !== undefined && frame.kick !== 'reconnect') {
    kicked.value = frame.kick;
  }
  if (frame.gateway !== undefined) {
    gateway.value = frame.gateway;
  }
  for (const answer of frame.answers ?? []) {
    waiting.get(answer.id)?.(answer.error);
    waiting.delete(answer.id);
  }
}

function draw(): void {
  drawing?.();
  drawing = undefined;
  const frames = queued;
  queued = [];
  batch(() => frames.forEach(apply));
}

function wantNow(): void {
  tell({ to: 'want', channels: [...new Set([...wants.values()].flat())] });
}

/** Asks for channels for as long as the returned function has not been called. */
export function want(channels: readonly string[]): () => void {
  const key = (nextWant += 1);
  wants.set(key, channels);
  wantNow();
  return () => {
    wants.delete(key);
    wantNow();
  };
}

/** Sends a request; resolves when the exchange took it, rejects with what it said if not. */
export function request(
  body: Request extends infer R ? (R extends { id: string } ? Omit<R, 'id'> : never) : never,
): Promise<void> {
  const id = `r${(nextRequest += 1)}`;
  return new Promise((resolve, reject) => {
    waiting.set(id, (fault) => (fault === undefined ? resolve() : reject(new Error(fault.text))));
    tell({ to: 'send', request: { ...body, id } as Request });
  });
}

/**
 * What the account has open, as the exchange's record has it: an order that ended while
 * nobody told the page is gone. What the connection has reported meanwhile is newer.
 */
async function refreshOrders(): Promise<void> {
  if (me.value === null || me.value === undefined) {
    return;
  }
  const known = new Map<string, OpenOrder>();
  for (const order of await api.openOrders()) {
    if (order.order_id !== undefined && !reported.has(order.order_id)) {
      known.set(order.order_id, { ...order, type: 'exec' });
    }
  }
  for (const [id, order] of orders.value) {
    if (reported.has(id)) {
      known.set(id, order);
    }
  }
  orders.value = known;
}

/** Loads who the browser is and what the account has open. */
async function identify(): Promise<void> {
  me.value = (await api.account()) ?? null;
  await refreshOrders();
}

/**
 * The connection is back: who the browser is now. Its session may have ended meanwhile, or
 * another window have signed in as someone else; the exchange then refuses the page what is only
 * an account's, and with it all that was asked for in the same message.
 */
async function comeBack(): Promise<void> {
  const before = me.value;
  if (before === undefined) {
    return; // it is still being asked
  }
  const now = (await api.account()) ?? null;
  if (now?.account.id === before?.account.id) {
    await refreshOrders();
    return;
  }
  forget();
  me.value = now;
  await refreshOrders();
  connectAnew();
}

const kFirstRetryMs = 1_000;
const kLastRetryMs = 15_000;

/** Does `load` until it succeeds: the page may be opened just while the exchange starts. */
async function persist(load: () => Promise<void>): Promise<void> {
  for (let wait = kFirstRetryMs; ; wait = Math.min(wait * 2, kLastRetryMs)) {
    try {
      await load();
      return;
    } catch {
      await new Promise((resolve) => setTimeout(resolve, wait));
    }
  }
}

/** What there is to trade. */
async function loadListed(): Promise<void> {
  const [listed, open] = await Promise.all([api.instruments(), api.markets()]);
  if (listed.instruments.length === 0) {
    throw new Error('nothing is listed yet');
  }
  instruments.value = listed.instruments;
  markets.value = open.markets;
}

/** A new connection of the page's own wish: nothing was missed. */
function connectAnew(): void {
  wasOpen = false;
  tell({ to: 'again' });
}

/** What the page has of an account. */
function forget(): void {
  orders.value = new Map();
  reported = new Set();
  fills.value = [];
  balances.value = undefined;
  kicked.value = undefined;
}

/** Who the browser is has changed: asked anew, and the connection made the new one's. */
async function changed(): Promise<void> {
  forget();
  await identify();
  connectAnew();
}

/** Back to the starting balance (§ Web API): open orders cancelled first, positions gone. */
export async function reset(): Promise<void> {
  await api.reset();
  await changed();
}

export async function setSelfTrade(selfTrade: AccountView['self_trade']): Promise<void> {
  me.value = await api.settings({ self_trade: selfTrade });
}

/** What becomes of the guest account this browser had: kept apart, moved in, or dropped. */
export async function merge(keep: 'both' | 'guest' | 'github'): Promise<void> {
  await api.merge(keep);
  signIn.value = undefined;
  await changed();
}

export async function logout(): Promise<void> {
  await api.logout();
  await changed();
}

/** Makes the browser a guest, and the connection the guest's. */
export async function becomeGuest(turnstile?: string): Promise<void> {
  me.value = await api.guest(turnstile);
  kicked.value = undefined;
  connectAnew();
}

/** Connects again after a kick. */
export function reconnect(): void {
  kicked.value = undefined;
  tell({ to: 'again' });
}

const kMeetMs = 60_000;

/** Starts the terminal's data: the worker, the reference data, who the browser is. */
export function start(): void {
  worker = new Worker(new URL('./worker.ts', import.meta.url), { type: 'module' });
  // Its file is not there: see public/again.js. (An error in it comes with what went wrong.)
  worker.onerror = (event: Event) => {
    if (!(event instanceof ErrorEvent)) {
      dispatchEvent(new Event('dse:missing'));
    }
  };
  worker.onmessage = (event: MessageEvent<Frame>) => {
    queued.push(event.data);
    if (drawing === undefined) {
      const frame = requestAnimationFrame(draw);
      const hidden = setTimeout(draw, kHiddenMs);
      drawing = () => {
        cancelAnimationFrame(frame);
        clearTimeout(hidden);
      };
    }
  };
  const scheme = location.protocol === 'https:' ? 'wss:' : 'ws:';
  tell({ to: 'open', url: `${scheme}//${location.host}/api/v1/ws` });
  wantNow();
  void persist(loadListed);
  void persist(async () => {
    site.value = await api.config();
  });
  // Back from GitHub: what it came to, said once and taken out of the address.
  const said = new URLSearchParams(location.search).get('auth');
  if (said === 'github' || said === 'merge' || said === 'failed') {
    signIn.value = said;
    history.replaceState(null, '', location.pathname);
  }
  void persist(identify);
  // Who the firms are: one that goes under is followed by another.
  const meet = async () => learn(await api.firms());
  void persist(meet);
  setInterval(() => void meet().catch(() => undefined), kMeetMs);
}
