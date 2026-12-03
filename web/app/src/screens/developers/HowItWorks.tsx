// How it works (spec 09): the exchange as it runs now (the gateways, the engines with their
// markets, the data services, how each is and how busy), the path an order takes through
// it, step by step, and where to read the code.

import type { Topology } from '@dse/api';
import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { follow } from '../../router';
import { Button, Empty } from '../../ui';
import css from './developers.module.css';

type Node = Topology['nodes'][number];

const kTiers: readonly { kind: string; name: string; does: string }[] = [
  { kind: 'gateway', name: 'Gateways', does: 'FIX, the web API and this page; pre-trade risk' },
  {
    kind: 'engine',
    name: 'Matching engines',
    does: 'Each owns markets: it sequences, journals and matches',
  },
  {
    kind: 'data-service',
    name: 'Data services',
    does: 'Accounts, history and the discovery server',
  },
];

const kSteps: readonly { title: string; text: string }[] = [
  {
    title: 'The ticket sends the order',
    text: 'Over the WebSocket, as a JSON message, to the gateway this page is connected to.',
  },
  {
    title: 'The gateway checks it',
    text: 'It holds the account: it sets aside the cash or the shares the order could take, and refuses it if they are not there. Nothing reaches an engine that the account cannot pay for.',
  },
  {
    title: 'Over DDS to the engine that owns the symbol',
    text: 'Each market is a DDS partition; only the engine that owns it hears its orders. No broker sits between them.',
  },
  {
    title: 'The engine sequences and journals it',
    text: 'Every input is numbered and written to the journal before it is acknowledged. A restarted engine replays the journal to the same state.',
  },
  {
    title: 'It matches',
    text: 'Price, then time: the best price first, and at a price the order that came first. One thread for each set of markets, and no locks, allocations or strings on the way.',
  },
  {
    title: 'Reports and market data go out',
    text: 'The execution reports go back to the gateway that sent the order, numbered so that one missed is asked for again; the book and the prints go to every gateway that follows the market.',
  },
  {
    title: 'The data service records it',
    text: 'Every execution once, with the balances, positions, candles and history that follow from it.',
  },
  {
    title: 'The page is told',
    text: 'The gateway turns the report into an exec message on this connection, and the book changes on every screen that shows it.',
  },
];

function Box({ node }: { node: Node }) {
  const detail =
    node.kind === 'engine'
      ? `markets ${(node.markets ?? []).join(', ') || 'none yet'}`
      : node.kind === 'gateway'
        ? `${node.fix_sessions ?? 0} FIX sessions, ${node.web_connections ?? 0} web connections`
        : '';
  return (
    <div class={css.node} data-health={node.health.split(':')[0]} data-self={node.self === true}>
      <strong>{node.name}</strong>
      <span>
        {node.health}
        {node.self === true ? ', this page’s' : ''}
      </span>
      {detail !== '' && <span>{detail}</span>}
      <span>{node.messages_per_second.toLocaleString('en-US')} messages a second</span>
    </div>
  );
}

function Running() {
  const [nodes, setNodes] = useState<Node[]>();
  const [failed, setFailed] = useState(false);
  useEffect(() => {
    let gone = false;
    const load = () =>
      api
        .topology()
        .then((answer) => !gone && setNodes(answer.nodes))
        .catch(() => !gone && setFailed(true));
    void load();
    const every = setInterval(() => void load(), 2000);
    return () => {
      gone = true;
      clearInterval(every);
    };
  }, []);
  if (nodes === undefined) {
    return (
      <Empty>{failed ? 'What is running could not be asked.' : 'Asking what is running…'}</Empty>
    );
  }
  return (
    <div class={css.topology}>
      {kTiers.map((tier) => (
        <div key={tier.kind} class={css.tier}>
          <h3>
            {tier.name}: {tier.does}
          </h3>
          {nodes
            .filter((node) => node.kind === tier.kind)
            .map((node) => (
              <Box key={node.name} node={node} />
            ))}
        </div>
      ))}
    </div>
  );
}

function Walk() {
  const [at, setAt] = useState(0);
  return (
    <>
      <ol class={css.path}>
        {kSteps.map((step, index) => (
          <li key={step.title} aria-current={index === at ? 'step' : undefined}>
            <span class={css.step}>{index + 1}</span>
            <div>
              <strong>{step.title}</strong>
              {step.text}
            </div>
          </li>
        ))}
      </ol>
      <div class={css.walk}>
        <Button kind="quiet" disabled={at === 0} onClick={() => setAt(at - 1)}>
          Previous step
        </Button>
        <Button kind="quiet" disabled={at === kSteps.length - 1} onClick={() => setAt(at + 1)}>
          Next step
        </Button>
      </div>
    </>
  );
}

export function HowItWorks() {
  useEffect(() => {
    document.title = 'How the Distributed Stock Exchange works';
  }, []);
  return (
    <div class={css.developers}>
      <h1>How it works</h1>
      <p class={css.lead}>
        Three kinds of program, each deployed on its own, find each other over DDS. Any number of
        each can run: this is the exchange as it is now, asked every two seconds.
      </p>
      <section class={css.part} aria-labelledby="running">
        <h2 id="running">What is running</h2>
        <Running />
      </section>
      <section class={css.part} aria-labelledby="path">
        <h2 id="path">The path of an order</h2>
        <Walk />
      </section>
      <section class={css.part} aria-labelledby="more">
        <h2 id="more">Read more</h2>
        <ul>
          <li>
            <a href="/rules" onClick={(event) => follow(event, '/rules')}>
              The market's rules
            </a>
            , in short.
          </li>
          <li>
            <a href="https://github.com/prabhask5/distributed-stock-exchange/blob/main/ARCHITECTURE.md">
              ARCHITECTURE.md
            </a>
            : how each part is built, and why.
          </li>
          <li>
            <a href="https://github.com/prabhask5/distributed-stock-exchange">The code</a>, with its
            tests and its specification.
          </li>
        </ul>
      </section>
    </div>
  );
}
