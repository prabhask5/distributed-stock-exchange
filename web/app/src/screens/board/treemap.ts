// The wall of companies as tiles (§ Website): each as large as the company is worth, together with
// the others of its industry, all of them filling the box.

export interface Sized {
  value: number;
}
export interface Tile<T> {
  item: T;
  x: number;
  y: number;
  width: number;
  height: number;
}

/** Cuts the box in two of about the same worth, along its longer side, until each part is one. */
export function tiles<T extends Sized>(
  items: readonly T[],
  x: number,
  y: number,
  width: number,
  height: number,
): Tile<T>[] {
  const [first] = items;
  if (first === undefined) {
    return [];
  }
  if (items.length === 1) {
    return [{ item: first, x, y, width, height }];
  }
  const all = items.reduce((sum, item) => sum + item.value, 0) || 1;
  let part = 0;
  let cut = 0;
  while (cut < items.length - 1 && part + (items[cut]?.value ?? 0) / 2 < all / 2) {
    part += items[cut]?.value ?? 0;
    cut += 1;
  }
  cut = Math.max(1, cut);
  const share = items.slice(0, cut).reduce((sum, item) => sum + item.value, 0) / all;
  const [before, after] = [items.slice(0, cut), items.slice(cut)];
  if (width > height) {
    const at = width * share;
    return [...tiles(before, x, y, at, height), ...tiles(after, x + at, y, width - at, height)];
  }
  const at = height * share;
  return [...tiles(before, x, y, width, at), ...tiles(after, x, y + at, width, height - at)];
}

/** The colour of a change in percent: green or red, the stronger the farther, dark enough for the
 * white words on it. */
export function heat(percent: number): string {
  // Most days are small: the first percent makes more of a difference than the sixth.
  const strength = 0.08 + Math.sqrt(Math.min(1, Math.abs(percent) / 7)) * 0.52;
  const colour = percent >= 0 ? [108, 207, 127] : [255, 107, 94];
  return `rgb(${colour.map((part) => Math.round(24 + (part * 0.86 - 24) * strength)).join(' ')})`;
}

/** An industry in one word, where there is no room for its name. */
export const kShort: Readonly<Record<string, string>> = {
  Technology: 'Tech',
  Industrials: 'Industry',
  'Consumer Staples': 'Staples',
  'Consumer Discretionary': 'Leisure',
  'Health Care': 'Health',
  Financials: 'Finance',
  'Communication Services': 'Media',
  Materials: 'Materials',
  Energy: 'Energy',
};
