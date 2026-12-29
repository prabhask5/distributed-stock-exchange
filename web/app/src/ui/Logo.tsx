// The marks of the seed's invented companies (deploy/seed, § Product), drawn for this exchange. A
// symbol of an exchange with companies of its own has its first letter on a plain tile.

import css from './ui.module.css';

interface Mark {
  tint: string;
  /** What is cut out of the tile, in a box of 32 by 32. */
  path: string;
}

const kMarks: Readonly<Record<string, Mark>> = {
  BRISK: { tint: '#8fb8de', path: 'M5 8h5l7 8-7 8H5l7-8zM15 8h5l7 8-7 8h-5l7-8z' },
  CASKO: {
    tint: '#c9a788',
    path: 'M10 5h12c3 7 3 15 0 22H10c-3-7-3-15 0-22zM8.4 11h15.2v2H8.4zM8.4 19h15.2v2H8.4z',
  },
  DRAXL: {
    tint: '#9aa7f0',
    path: 'M10 10h12v12H10zM12 5h2v4h-2zM18 5h2v4h-2zM12 23h2v4h-2zM18 23h2v4h-2zM5 12h4v2H5zM5 18h4v2H5zM23 12h4v2h-4zM23 18h4v2h-4z',
  },
  DUSKA: { tint: '#d29ac4', path: 'M6 19h20a10 10 0 0 0-20 0zM6 21h20v2H6zM10 25h12v2H10z' },
  FERNO: { tint: '#a9c0b4', path: 'M3 25 13 8l4.5 7.5L20 12l9 13z' },
  GRIVA: {
    tint: '#a8b4c0',
    path: 'M7 10h18v15H7zM15 5h2v4h-2zM11 14h3v3h-3zM18 14h3v3h-3zM12 20h8v2h-8z',
  },
  HOLME: {
    tint: '#cdbb8f',
    path: 'M15 27V17C8 17 5 12 5 7c7 0 10 3 11 8 1-5 4-8 11-8 0 5-3 10-10 10v10z',
  },
  ILEXA: { tint: '#b9a6d9', path: 'M16 5 28 16h-4v10H8V16H4zM13 18h6v8h-6z' },
  JUNOX: {
    tint: '#7fc4cf',
    path: 'M16 5a11 11 0 1 0 0 22 11 11 0 0 0 0-22zm0 5a6 6 0 1 1 0 12 6 6 0 0 1 0-12zM14 14h4v4h-4z',
  },
  KESTL: {
    tint: '#b4bcc6',
    path: 'M11 5h3l-3 22H6zM18 5h3l5 22h-5zM14 9h4v2h-4zM13 15h6v2h-6zM12 22h8v2h-8z',
  },
  KORVI: {
    tint: '#88c5e8',
    path: 'M15.5 8.5a5.7 5.7 0 0 1 8 8L20.3 19.7l-8-8zM10.6 13.4l8 8-2.1 2.1a5.7 5.7 0 0 1-8-8z',
  },
  MIRRW: { tint: '#9fc0ea', path: 'M5 26V13a5 5 0 0 1 10 0v13zM17 26V13a5 5 0 0 1 10 0v13z' },
  NIMBQ: { tint: '#8ecbe0', path: 'M9 24a6 6 0 0 1 0-12 8 8 0 0 1 15 2 5 5 0 0 1 0 10z' },
  OLVAN: {
    tint: '#d8b28c',
    path: 'M16 4c5 6 8 9 8 14a8 8 0 0 1-16 0c0-5 3-8 8-14zM16 14c-2 3-3.5 4-3.5 6a3.5 3.5 0 0 0 7 0c0-2-1.5-3-3.5-6z',
  },
  PEBLQ: {
    tint: '#b8aea0',
    path: 'M4 22a5.5 4 0 1 1 11 0 5.5 4 0 0 1-11 0zM17 22a5.5 4 0 1 1 11 0 5.5 4 0 0 1-11 0zM9.5 12.5a6.5 4.5 0 1 1 13 0 6.5 4.5 0 0 1-13 0z',
  },
  QUBBA: { tint: '#e0a9b4', path: 'M15 5a11 11 0 1 0 12 12 5 5 0 0 1-6-6 5 5 0 0 1-6-6z' },
  QUILO: { tint: '#a5b8f5', path: 'M6 26 21 6h5v5L13.5 23H26v3z' },
  SNARL: { tint: '#d3b77e', path: 'M7 8h14v4h6v10h-6v4H7zM21 15v4h3v-4z' },
  SYLQA: {
    tint: '#86c9c0',
    path: 'M8 5h4c0 7 12 8 12 16v6h-4v-6c0-5-12-7-12-16zM20 5h4c0 4-2 7-5 9l-3-2c2-2 4-4 4-7zM8 27v-6c0-3 2-6 5-7l3 2c-2 1-4 3-4 5v6z',
  },
  THRUM: { tint: '#c2a3e6', path: 'M5 13h3v6H5zM11 8h3v16h-3zM17 4h3v24h-3zM23 10h3v12h-3z' },
  WEFTA: {
    tint: '#c4b5a5',
    path: 'M6 6h8v8H6zM18 6h8v8h-8zM12 12h8v8h-8zM6 18h8v8H6zM18 18h8v8h-8z',
  },
  // The fund: all of them.
  WHOLE: { tint: '#c8c8c8', path: 'M16 4a12 12 0 1 0 .1 0zM16 8v8h8a8 8 0 0 1-8-8z' },
  WYNDL: { tint: '#a0b4d6', path: 'M12 7 4 16l8 9h4l-8-9 8-9zM20 7h-4l8 9-8 9h4l8-9z' },
  YARRO: {
    tint: '#cba0dd',
    path: 'M16 4l5 5-5 5-5-5zM16 18l5 5-5 5-5-5zM9 11l5 5-5 5-5-5zM23 11l5 5-5 5-5-5z',
  },
  ZEPHA: { tint: '#93b9f2', path: 'M16 4 28 27 16 20.5 4 27z' },
};

/** A company's tile, for who draws it on a canvas. */
export function tileOf(symbol: string): Mark {
  return kMarks[symbol] ?? { tint: '#8c8c8c', path: 'M8 14h16v4H8z' };
}

/** A company's mark. Its name stands beside it, so a screen reader is not told of it. */
export function Logo({ symbol, size = 20 }: { symbol: string; size?: number }) {
  const mark = kMarks[symbol];
  return (
    <svg
      class={css.logo}
      viewBox="0 0 32 32"
      width={size}
      height={size}
      aria-hidden="true"
      data-logo={symbol}
    >
      <rect width="32" height="32" fill={mark?.tint ?? '#8c8c8c'} />
      {mark === undefined ? (
        <text x="16" y="23" text-anchor="middle" font-size="20" font-weight="700" fill="#111">
          {symbol.slice(0, 1)}
        </text>
      ) : (
        <path d={mark.path} fill="#111" fill-rule="evenodd" />
      )}
    </svg>
  );
}
