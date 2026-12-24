// The worker's hold on its connection (spec 09): when it takes it for gone, and when it comes back.

import { afterEach, beforeEach, expect, test, vi } from 'vitest';

class FakeSocket {
  static made: FakeSocket[] = [];
  onopen: (() => void) | undefined;
  onmessage: ((event: { data: string }) => void) | undefined;
  onclose: (() => void) | undefined;
  sent: string[] = [];
  constructor(readonly url: string) {
    FakeSocket.made.push(this);
  }
  send(text: string): void {
    this.sent.push(text);
  }
  close(): void {
    this.onclose?.();
  }
}

interface Scope {
  onmessage?: (event: { data: unknown }) => void;
  online?: () => void;
}
let worker: Scope;

beforeEach(async () => {
  vi.useFakeTimers();
  vi.resetModules();
  FakeSocket.made = [];
  worker = {};
  vi.stubGlobal('WebSocket', FakeSocket);
  vi.stubGlobal(
    'self',
    Object.assign(worker, {
      postMessage: () => undefined,
      addEventListener: (_: string, heard: () => void) => (worker.online = heard),
    }),
  );
  await import('../../web/app/src/data/worker');
  worker.onmessage?.({ data: { to: 'open', url: 'ws://exchange.example.com/api/v1/ws' } });
  FakeSocket.made[0]?.onopen?.();
});

afterEach(() => {
  vi.useRealTimers();
  vi.unstubAllGlobals();
});

const pong = { data: '{"type":"pong","v":1,"id":"~1"}' };

test('a quiet connection that still answers is kept', () => {
  for (let i = 0; i < 10; i += 1) {
    vi.advanceTimersByTime(30_000);
    FakeSocket.made[0]?.onmessage?.(pong);
  }
  expect(FakeSocket.made).toHaveLength(1);
});

test('one that has gone without a word is made anew', () => {
  vi.advanceTimersByTime(70_000);
  expect(FakeSocket.made).toHaveLength(1);
  vi.advanceTimersByTime(15_000);
  expect(FakeSocket.made).toHaveLength(2);
});

test('after the computer slept it is made anew as soon as it wakes', () => {
  vi.setSystemTime(Date.now() + 8 * 3600_000);
  vi.advanceTimersByTime(5_000);
  expect(FakeSocket.made).toHaveLength(2);
});

test('when the network is back it does not wait for its next try', () => {
  for (let tries = 0; tries < 6; tries += 1) {
    FakeSocket.made.at(-1)?.close();
    vi.advanceTimersByTime(8_000);
  }
  const before = FakeSocket.made.length;
  FakeSocket.made.at(-1)?.close();
  worker.online?.();
  expect(FakeSocket.made).toHaveLength(before + 1);
  // The try that was waited for does not make a second one.
  vi.advanceTimersByTime(8_000);
  expect(FakeSocket.made).toHaveLength(before + 1);
});
