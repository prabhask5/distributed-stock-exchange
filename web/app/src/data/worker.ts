// The worker (spec 09): the WebSocket and the books live here, off the thread that draws.

import type { ServerMessage } from '@dse/api';
import { Feed } from './feed';
import type { Frame, ToWorker } from './protocol';

/** A frame at most this often: one a screen refresh. */
const kFrameMs = 16;
const kPingMs = 30_000;
const kFirstRetryMs = 500;
const kLastRetryMs = 8_000;

let socket: WebSocket | undefined;
let url: string | undefined;
let retry = kFirstRetryMs;
let stopped = false;
let scheduled = false;

const feed = new Feed((message) => socket?.send(JSON.stringify(message)));

function post(frame: Frame): void {
  (self as unknown as { postMessage(frame: Frame): void }).postMessage(frame);
}

function flush(): void {
  scheduled = false;
  const frame = feed.take();
  if (frame !== undefined) {
    post(frame);
  }
}

function schedule(): void {
  if (!scheduled) {
    scheduled = true;
    setTimeout(flush, kFrameMs);
  }
}

function connect(): void {
  if (url === undefined || stopped) {
    return;
  }
  feed.connecting();
  schedule();
  const made = new WebSocket(url);
  socket = made;
  made.onopen = () => {
    retry = kFirstRetryMs;
    feed.opened();
    schedule();
  };
  made.onmessage = (event: MessageEvent<string>) => {
    const message = JSON.parse(event.data) as ServerMessage;
    if (message.type === 'kick' && message.reason !== 'reconnect') {
      // The account is somewhere else, or gone, or this page sent too much: coming back
      // by itself would only do it again. The page says so and offers the way back.
      stopped = true;
    }
    feed.message(message);
    schedule();
  };
  made.onclose = () => {
    if (socket !== made) {
      return;
    }
    socket = undefined;
    feed.closed();
    schedule();
    if (!stopped) {
      setTimeout(connect, retry);
      retry = Math.min(retry * 2, kLastRetryMs);
    }
  };
}

function again(): void {
  stopped = false;
  retry = kFirstRetryMs;
  const old = socket;
  socket = undefined;
  if (old !== undefined) {
    feed.closed();
    old.close();
  }
  connect();
}

self.onmessage = (event: MessageEvent<ToWorker>) => {
  const message = event.data;
  switch (message.to) {
    case 'open':
      url = message.url;
      again();
      break;
    case 'again':
      again();
      break;
    case 'want':
      feed.want(message.channels);
      break;
    case 'send':
      if (!feed.request(message.request)) {
        post({
          answers: [
            {
              id: message.request.id,
              error: {
                type: 'error',
                v: 1,
                code: 'not_connected',
                text: 'not connected to the exchange',
                id: message.request.id,
              },
            },
          ],
        });
      }
      break;
  }
  schedule();
};

setInterval(() => feed.ping(), kPingMs);
