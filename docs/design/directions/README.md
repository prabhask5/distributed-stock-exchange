# Three directions for the terminal

This branch is not for merging. It holds the three design directions of milestone 8 as the same working screens under three sets of tokens, for comparing. `main` has the one that was chosen (Slate) and the reasons (spec 09).

| | Slate (chosen) | Night desk | Graphite |
|---|---|---|---|
| Idea | A quotation board: slate, chalk, brass for what is yours | A broker's app at night: indigo, periwinkle | A terminal: near-black, one amber accent |
| Type | Archivo, its width as the lever | Instrument Sans | IBM Plex Sans |
| Tokens | `web/packages/tokens/src/tokens.css` | `…/directions/night-desk.css` | `…/directions/graphite.css` |

Each folder here has the trade screen at a desk (`trade-desk.png`, and `trade-with-an-order-desk.png` with an order of the visitor's resting in the book), on a phone (`trade-phone.png`), the markets (`markets-desk.png`) and the welcome (`welcome-desk.png`).

To see one live: copy its tokens file over `web/packages/tokens/src/tokens.css`, import its font in `web/app/src/main.tsx` in place of Archivo (`@fontsource-variable/instrument-sans/standard.css`, or `@fontsource/ibm-plex-sans/400.css`, `500.css`, `600.css` and `700.css`), and `pnpm -C web --filter @dse/app dev`.
