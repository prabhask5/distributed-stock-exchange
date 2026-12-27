// The exchange as it runs now, drawn (§ Website): this page, the gateways, the engines with their
// markets and the data service, each as it says it is, joined by the ways an order takes; and
// the part of its way that a step of the walk is about, lit.

import type { Topology } from '@dse/api';
import { useLayoutEffect, useRef, useState } from 'preact/hooks';
import { duration } from '../../format';
import css from './about.module.css';

export type Node = Topology['nodes'][number];

/** Where an order is: at a program, or on its way from one to the next. */
export type Place = 'page' | 'gateway' | 'engine' | 'data-service';
export interface Lit {
  from: Place;
  to?: Place;
}

const kTiers: readonly { kind: Node['kind']; name: string; does: string }[] = [
  { kind: 'gateway', name: 'Gateways', does: 'FIX, the web API and this page; pre-trade risk' },
  {
    kind: 'engine',
    name: 'Matching engines',
    does: 'Each owns markets: it sequences, journals and matches',
  },
  {
    kind: 'data-service',
    name: 'Data service',
    does: 'Accounts, history and the discovery server',
  },
];

/** What a program is beside others of its kind: the gateway of this page; the data service that
 * records, or a copy that follows it. */
function part(node: Node, several: boolean): string {
  if (node.self === true) {
    return ', this page’s';
  }
  if (node.leads === undefined || !several) {
    return '';
  }
  return node.leads ? ', leads' : ', a live copy';
}

function details(node: Node): string[] {
  if (node.kind === 'gateway') {
    return [`${node.fix_sessions ?? 0} FIX sessions, ${node.web_connections ?? 0} web connections`];
  }
  if (node.kind === 'engine') {
    const markets = (node.markets ?? []).join(', ');
    return [
      markets === '' ? 'no markets yet' : `markets ${markets}`,
      ...(node.ack_p50_us === undefined || node.ack_p99_us === undefined
        ? []
        : [`answers in ${duration(node.ack_p50_us)}, 99 in 100 in ${duration(node.ack_p99_us)}`]),
    ];
  }
  return [];
}

function Box({ node, lit, several }: { node: Node; lit: boolean; several: boolean }) {
  return (
    <div
      class={css.node}
      data-box={`${node.kind}/${node.name}`}
      data-health={node.health}
      data-self={node.self === true}
      data-lit={lit}
    >
      <strong>{node.name}</strong>
      <span>
        {node.health}
        {part(node, several)}
      </span>
      {details(node).map((line) => (
        <span key={line}>{line}</span>
      ))}
      <span>{node.messages_per_second.toLocaleString('en-US')} messages a second</span>
    </div>
  );
}

interface Way {
  from: string;
  to: string;
}

/** Every way an order may take: this page to its gateway, any gateway to any engine, any engine to the data service. */
function waysOf(nodes: readonly Node[]): Way[] {
  const names = (kind: Node['kind']) =>
    nodes.filter((node) => node.kind === kind).map((node) => `${kind}/${node.name}`);
  const own = nodes.find((node) => node.self === true);
  return [
    ...(own === undefined ? [] : [{ from: 'page', to: `gateway/${own.name}` }]),
    ...names('gateway').flatMap((from) => names('engine').map((to) => ({ from, to }))),
    ...names('engine').flatMap((from) => names('data-service').map((to) => ({ from, to }))),
  ];
}

/** The programs of one order of this page's: its gateway, an engine, the data service. */
function onTheWay(nodes: readonly Node[]): Record<Place, string> {
  const first = (kind: Node['kind']) => {
    const of = nodes.filter((node) => node.kind === kind);
    return `${kind}/${(of.find((node) => node.self === true || node.leads === true) ?? of[0])?.name ?? ''}`;
  };
  return {
    page: 'page',
    gateway: first('gateway'),
    engine: first('engine'),
    'data-service': first('data-service'),
  };
}

/** From the edge of one box to the edge of another: sideways, or down where they are stacked. */
function curve(a: DOMRect, b: DOMRect, origin: DOMRect): string {
  const at = (x: number, y: number) =>
    `${(x - origin.left).toFixed(1)} ${(y - origin.top).toFixed(1)}`;
  if (b.left >= a.right) {
    const [ay, by] = [a.top + a.height / 2, b.top + b.height / 2];
    const middle = (a.right + b.left) / 2;
    return `M${at(a.right, ay)} C${at(middle, ay)} ${at(middle, by)} ${at(b.left, by)}`;
  }
  const [ax, bx] = [a.left + a.width / 2, b.left + b.width / 2];
  const middle = (a.bottom + b.top) / 2;
  return `M${at(ax, a.bottom)} C${at(ax, middle)} ${at(bx, middle)} ${at(bx, b.top)}`;
}

export function Diagram({ nodes, lit }: { nodes: readonly Node[]; lit: Lit | undefined }) {
  const frame = useRef<HTMLDivElement>(null);
  const [paths, setPaths] = useState<Readonly<Record<string, string>>>({});
  const ways = waysOf(nodes);
  const shape = ways.map((way) => `${way.from}>${way.to}`).join('|');
  const way = onTheWay(nodes);
  const isLit = (box: string) =>
    lit !== undefined && (way[lit.from] === box || (lit.to !== undefined && way[lit.to] === box));

  useLayoutEffect(() => {
    const element = frame.current;
    if (element === null) {
      return undefined;
    }
    const draw = () => {
      const origin = element.getBoundingClientRect();
      const boxes = new Map(
        [...element.querySelectorAll<HTMLElement>('[data-box]')].map((box) => [
          box.dataset.box,
          box.getBoundingClientRect(),
        ]),
      );
      const next: Record<string, string> = {};
      for (const { from, to } of ways) {
        const [a, b] = [boxes.get(from), boxes.get(to)];
        if (a !== undefined && b !== undefined) {
          next[`${from}>${to}`] = curve(a, b, origin);
        }
      }
      setPaths(next);
    };
    draw();
    const watcher = new ResizeObserver(draw);
    watcher.observe(element);
    return () => watcher.disconnect();
    // `shape` stands for `ways`: they are the same for as long as their names are.
  }, [shape]);

  return (
    <div class={css.diagram} ref={frame}>
      <svg class={css.ways} aria-hidden="true">
        {Object.entries(paths).map(([name, path]) => {
          const forward = lit?.to !== undefined && name === `${way[lit.from]}>${way[lit.to]}`;
          const back = lit?.to !== undefined && name === `${way[lit.to]}>${way[lit.from]}`;
          return (
            <path
              key={name}
              d={path}
              data-way={name}
              data-lit={forward ? 'forward' : back ? 'back' : undefined}
            />
          );
        })}
      </svg>
      <div class={css.tier}>
        <h3>You</h3>
        <p>The ticket, in a browser</p>
        <div class={css.boxes}>
          <div class={css.node} data-box="page" data-health="ready" data-lit={isLit('page')}>
            <strong>This page</strong>
            <span>one WebSocket</span>
          </div>
        </div>
      </div>
      {kTiers.map((tier) => (
        <div key={tier.kind} class={css.tier}>
          <h3>{tier.name}</h3>
          <p>{tier.does}</p>
          <div class={css.boxes}>
            {nodes
              .filter((node) => node.kind === tier.kind)
              .map((node, _, beside) => (
                <Box
                  key={node.name}
                  node={node}
                  lit={isLit(`${node.kind}/${node.name}`)}
                  several={beside.length > 1}
                />
              ))}
          </div>
        </div>
      ))}
    </div>
  );
}
