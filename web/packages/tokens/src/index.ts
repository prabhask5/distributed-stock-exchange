// The tokens by name, for what cannot be styled with CSS (the chart draws on a canvas).
// Their values are in tokens.css and nowhere else: this reads them from the document.

export type Token =
  | 'slate'
  | 'board'
  | 'rule'
  | 'chalk'
  | 'chalk-dim'
  | 'chalk-faint'
  | 'up'
  | 'down'
  | 'brass'
  | 'font';

/** The value of a token as the document has it. */
export function token(name: Token, element: Element = document.documentElement): string {
  return getComputedStyle(element).getPropertyValue(`--${name}`).trim();
}
