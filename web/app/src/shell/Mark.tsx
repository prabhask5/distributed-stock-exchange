import css from './shell.module.css';

/**
 * The exchange's mark: three order books, one for each matching engine, each split where its buyers
 * and sellers meet. The same drawing on a tile is public/favicon.svg, and the icons beside it.
 */
export function Mark() {
  return (
    <svg class={css.mark} viewBox="4 5 24 22" aria-hidden="true">
      <path class={css.bids} d="M4 5h15v6H4zM4 13h8v6H4zM4 21h12v6H4z" />
      <path class={css.asks} d="M21 5h7v6h-7zM14 13h14v6H14zM18 21h10v6H18z" />
    </svg>
  );
}
