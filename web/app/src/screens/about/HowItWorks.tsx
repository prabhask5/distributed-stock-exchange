// How it works (§ Website): the exchange as it runs now (the gateways, the engines with their
// markets, the data services, how each is and how busy), the path an order takes through
// it, step by step, and where to read the code.

import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { gateway } from '../../data/store';
import { follow } from '../../router';
import { Button, Empty } from '../../ui';
import css from './about.module.css';
import { Diagram, type Lit, type Node } from './Diagram';

const kSteps: readonly { title: string; text: string; lit: Lit }[] = [
  {
    title: 'The ticket sends the order',
    text: 'Over the WebSocket, as a JSON message, to the gateway this page is connected to.',
    lit: { from: 'page', to: 'gateway' },
  },
  {
    title: 'The gateway checks it',
    text: 'It holds the account: it sets aside the cash or the shares the order could take, and refuses it if they are not there. Nothing reaches an engine that the account cannot pay for.',
    lit: { from: 'gateway' },
  },
  {
    title: 'Over DDS to the engine that owns the symbol',
    text: 'Each market is a DDS partition; only the engine that owns it hears its orders. No broker sits between them.',
    lit: { from: 'gateway', to: 'engine' },
  },
  {
    title: 'The engine sequences and journals it',
    text: 'Every input is numbered and written to the journal before it is acknowledged. A restarted engine replays the journal to the same state.',
    lit: { from: 'engine' },
  },
  {
    title: 'It matches',
    text: 'Price, then time: the best price first, and at a price the order that came first. One thread for each set of markets, and no locks, allocations or strings on the way.',
    lit: { from: 'engine' },
  },
  {
    title: 'Reports and market data go out',
    text: 'The execution reports go back to the gateway that sent the order, numbered so that one missed is asked for again; the book and the prints go to every gateway that follows the market.',
    lit: { from: 'engine', to: 'gateway' },
  },
  {
    title: 'The data service records it',
    text: 'Every execution once, with the balances, positions, candles and history that follow from it.',
    lit: { from: 'engine', to: 'data-service' },
  },
  {
    title: 'The page is told',
    text: 'The gateway turns the report into an exec message on this connection, and the book changes on every screen that shows it.',
    lit: { from: 'gateway', to: 'page' },
  },
];

/** What is running, asked every two seconds. */
function useNodes(): { nodes: Node[] | undefined; failed: boolean } {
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
  return { nodes, failed };
}

/** How long a step is lit while the walk goes by itself. */
const kStepMs = 2500;

function Walk({ at, onAt }: { at: number; onAt: (at: number) => void }) {
  const [going, setGoing] = useState(false);
  const last = kSteps.length - 1;
  useEffect(() => {
    if (!going) {
      return undefined;
    }
    if (at === last) {
      setGoing(false);
      return undefined;
    }
    const next = setTimeout(() => onAt(at + 1), kStepMs);
    return () => clearTimeout(next);
  }, [going, at, last, onAt]);
  const by = (step: number) => {
    setGoing(false);
    onAt(at + step);
  };
  return (
    <>
      <div class={css.walk}>
        <Button
          onClick={() => {
            if (!going && at === last) {
              onAt(0);
            }
            setGoing(!going);
          }}
        >
          {going ? 'Stop' : 'Follow an order'}
        </Button>
        <Button kind="quiet" disabled={at === 0} onClick={() => by(-1)}>
          Previous step
        </Button>
        <Button kind="quiet" disabled={at === last} onClick={() => by(1)}>
          Next step
        </Button>
      </div>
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
    </>
  );
}

/** The gateway that answers a request is any of them, whichever the load balancer chose this time:
 * the page's own is the one its connection is to. */
function withOwn(nodes: readonly Node[], own: string | undefined): Node[] {
  return nodes.map((node) =>
    node.kind === 'gateway' ? { ...node, self: node.name === own } : node,
  );
}

export function HowItWorks() {
  const { nodes: running, failed } = useNodes();
  const nodes = running && withOwn(running, gateway.value);
  const [at, setAt] = useState(0);
  useEffect(() => {
    document.title = 'DSE - How it works';
  }, []);
  return (
    <div class={css.page}>
      <h1>How it works</h1>
      <p class={css.lead}>
        Three kinds of program, each deployed on its own, find each other over DDS. Any number of
        gateways and engines can run: this is the exchange as it is now, asked every two seconds.
      </p>
      <section class={css.part} aria-labelledby="running">
        <h2 id="running">What is running</h2>
        {nodes === undefined ? (
          <Empty>
            {failed ? 'What is running could not be asked.' : 'Asking what is running…'}
          </Empty>
        ) : (
          <Diagram nodes={nodes} lit={kSteps[at]?.lit} />
        )}
      </section>
      <section class={css.part} aria-labelledby="path">
        <h2 id="path">The path of an order</h2>
        <Walk at={at} onAt={setAt} />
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
            tests and its documentation.
          </li>
        </ul>
      </section>
    </div>
  );
}
