// The firms' marks, drawn for this exchange. Round and grey, where a company's is a coloured tile:
// who trades is not mistaken for what is traded. People together have a mark of their own.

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
};
const kPeople = 'M10 9h5v14h-5zM17 9h5v14h-5z';

/** A firm's mark, or without an `id` that of people. Its name stands beside it. */
export function FirmMark({ id, size = 32 }: { id?: string | undefined; size?: number }) {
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
      {id === undefined ? (
        <path d={kPeople} fill="#111" />
      ) : (
        <path
          d={kMarks[id] ?? 'M8 14h16v4H8z'}
          fill="#111"
          fill-rule="evenodd"
          transform="translate(3.2 3.2) scale(.8)"
        />
      )}
    </svg>
  );
}
