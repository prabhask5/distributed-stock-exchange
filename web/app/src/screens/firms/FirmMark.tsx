// The traders' marks, drawn for this exchange. A firm's is round and grey, where a company's is a
// coloured tile, and a small trader is a creature: who trades is not mistaken for what is traded.

import { colourOf, pixelsOf } from '../../ui/creature';
import css from '../../ui/ui.module.css';

const kMarks: Readonly<Record<string, string>> = {
  // Scales: it weighs one side against the other.
  'halden-pryce': 'M5 15h22v2H5zM15 6h2v20h-2zM9 9.5h14v2H9z',
  // A boat.
  'orrin-wake': 'M7 17h18l-3 7H10zM15 6h2v10h-2zM18 8l6 7h-6z',
  // Steps down.
  'lowmark-capital': 'M7 7h18v3H7zM10 12h12v3H10zM12.5 17h7v3h-7zM14.5 22h3v3h-3z',
  // Slow water.
  'slowbridge-trust':
    'M5 12c4-4 7 4 11 0s7 4 11 0v3c-4 4-7-4-11 0s-7-4-11 0zM5 19c4-4 7 4 11 0s7 4 11 0v3c-4 4-7-4-11 0s-7-4-11 0z',
  // A bolt.
  'quickfall-trading': 'M18 4 7 18h7l-2 10 13-15h-8z',
  // One arrow after another.
  'trendrow-partners': 'M5 8h4l7 8-7 8H5l7-8zM12 8h4l7 8-7 8h-4l7-8zM19 8h4l5 8-5 8h-4l5-8z',
  // Up against down.
  'counterwick-capital': 'M10 5l6 7h-4v14H8V12H4zM22 27l-6-7h4V6h4v14h4z',
  // A bell.
  'twobell-brothers': 'M16 5c5 0 7 4 7 9v5l3 4H6l3-4v-5c0-5 2-9 7-9zM13 24.5h6a3 3 0 0 1-6 0z',
  // A dotted line.
  'tallowmere-pensions': 'M5 13h4v7H5zM11 13h4v7h-4zM17 13h4v7h-4zM23 13h4v7h-4z',
  // Two of a kind, one high and one low.
  'twinmarsh-research': 'M6 6h8v20H6zM18 6h8v20h-8zM8.5 9v8h3V9zM20.5 15v8h3v-8z',
  // A pulse.
  nanowick: 'M15 4h2v24h-2zM9 9h2v14H9zM21 9h2v14h-2zM4 13h2v6H4zM26 13h2v6h-2z',
  // A newspaper.
  'farrow-gale':
    'M5 8h18v16H5zM25 11h3v13h-3zM8 11v4h5v-4zM15 11v2h6v-2zM15 15v2h6v-2zM8 18v2h13v-2z',
  // One tile for each company.
  'evenhall-index':
    'M6 6h5v5H6zM13.500 6h5v5h-5zM21 6h5v5h-5zM6 13.500h5v5H6zM13.500 13.500h5v5h-5zM21 13.500h5v5h-5zM6 21h5v5H6zM13.500 21h5v5h-5zM21 21h5v5h-5z',
  // Down.
  'bleakmoor-capital': 'M5 6h4l9 11V9h4v15H7v-4h8z',
  // Petals of iron.
  'ironpetal-partners':
    'M14 5h4v9l7-4 2 3.500-7 3.500 7 4-2 3.500-7-4v7h-4v-7l-7 4-2-3.500 7-4-7-3.500 2-3.500 7 4z',
  // The world.
  'marrowgate-macro':
    'M16 4a12 12 0 1 0 .1 0zM15 7v8H7c.5-4 4-7.500 8-8zM17 7c4 .5 7.500 4 8 8h-8zM7 17h8v8c-4-.5-7.500-4-8-8zM17 17h8c-.5 4-4 7.500-8 8z',
  // A house.
  'plumfield-value': 'M16 6 27 14v12H5V14zM13 18v5h6v-5z',
  // Up.
  'highlark-growth': 'M5 24 13 14l5 5 7-9V7h3v12h-3v-4l-7 9-5-5-5 6z',
  // A bank.
  'stonemere-bank': 'M5 11 16 5l11 6v2H5zM7 15h3v8H7zM14.500 15h3v8h-3zM22 15h3v8h-3zM5 25h22v2H5z',
  // An umbrella.
  'umberline-insurance':
    'M16 5C9 5 5 10 5 16h10v7a2 2 0 0 1-4 0H9a4 4 0 0 0 8 0v-7h10c0-6-4-11-11-11z',
  // From one to the other.
  'dovecote-arbitrage': 'M5 12h12v-4l7 6-7 6v-4H5zM8 23h18v3H8z',
  // A flame.
  'cindervane-capital': 'M16 4c2 5 8 8 8 15a8 8 0 0 1-16 0c0-4 2-6 4-8 0 3 1 4 2 5 2-3 1-7 2-12z',
  // A chip.
  'nightwhistle-quant':
    'M8 8h16v16H8zM12 12v8h8v-8zM11 4h2v3h-2zM19 4h2v3h-2zM11 25h2v3h-2zM19 25h2v3h-2zM4 11h3v2H4zM4 19h3v2H4zM25 11h3v2h-3zM25 19h3v2h-3z',
  // Towers.
  'tidewall-state-fund': 'M4 24h24v3H4zM6 16h5v7H6zM13.500 10h5v13h-5zM21 5h5v18h-5z',
};
const kPeople = 'M16 7a4.500 4.500 0 1 0 .1 0zM8 25c0-5 3.500-7.500 8-7.500s8 2.500 8 7.500z';

/** The path of a firm's mark, in a box of 32 by 32, for who draws it on a canvas. */
export function markOf(id: string): string {
  return (
    kMarks[id] ??
    // One that came after a firm that went under: a pattern of its own, from its name.
    pixelsOf(`small-${[...id].reduce((sum, letter) => (sum * 31 + letter.charCodeAt(0)) % 997, 7)}`)
      .filter(({ eye }) => !eye)
      .map(({ x, y }) => `M${4 + x * 3} ${4 + y * 3}h3v3h-3z`)
      .join('')
  );
}

function Creature({ id, size }: { id: string; size: number }) {
  return (
    <svg
      class={css.logo}
      viewBox="-1 -1 10 10"
      width={size}
      height={size}
      shape-rendering="crispEdges"
      aria-hidden="true"
      data-firm={id}
    >
      <rect x="-1" y="-1" width="10" height="10" fill="#222" />
      {pixelsOf(id).map(({ x, y, eye }) => (
        <rect
          key={`${x}.${y}`}
          x={x}
          y={y}
          width="1.02"
          height="1.02"
          fill={eye ? '#111' : colourOf(id)}
        />
      ))}
    </svg>
  );
}

/** A trader's mark: a firm's, a small trader's creature, or without an `id` that of people. Its name
 * stands beside it. */
export function FirmMark({ id, size = 32 }: { id?: string | undefined; size?: number }) {
  if (id?.startsWith('small-') === true) {
    return <Creature id={id} size={size} />;
  }
  return (
    <svg
      class={css.logo}
      viewBox="0 0 32 32"
      width={size}
      height={size}
      aria-hidden="true"
      data-firm={id ?? 'people'}
    >
      <circle cx="16" cy="16" r="16" fill="#c9c9c9" />
      {id === undefined || id === 'people' ? (
        <path d={kPeople} fill="#111" />
      ) : (
        <path
          d={markOf(id)}
          fill="#111"
          fill-rule="evenodd"
          transform="translate(3.2 3.2) scale(.8)"
        />
      )}
    </svg>
  );
}
