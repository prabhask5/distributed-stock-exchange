// The lanes of the floor as paths, in a box 1000 wide and 100 high that is stretched to the lane:
// a bar is a second, bought above the middle and sold below.

export const kSeconds = 300;
const kStep = 1000 / kSeconds;
const kBar = 2.5;
const kMiddle = 50;
const kTallest = 48;
/** What the tallest bar is worth at the least: a quiet market is not blown up to look like a busy one. */
const kLeastFull = 20_000;

/** The left edge of the bar `back` seconds before the newest. */
export function across(back: number): number {
  return Number(((kSeconds - 1 - back) * kStep).toFixed(2));
}

/** The most dollars of any bar, which all lanes are drawn against. */
export function fullOf(sides: readonly { bought: readonly number[]; sold: readonly number[] }[]) {
  return sides.reduce((most, side) => Math.max(most, ...side.bought, ...side.sold), kLeastFull);
}

/** By its square root: a trade of a hundredth is still a tenth as high. */
export function heightOf(dollars: number, full: number): number {
  return dollars <= 0
    ? 0
    : Number(Math.max(2, Math.min(kTallest, Math.sqrt(dollars / full) * kTallest)).toFixed(1));
}

export function bar(back: number, height: number, up: boolean, width = kBar): string {
  return `M${across(back)} ${kMiddle}h${width}v${up ? -height : height}h${-width}z`;
}

/** The bars of a lane, all in one path. `values` has the newest second last. */
export function bars(values: readonly number[], full: number, up: boolean): string {
  return values
    .map((dollars, i) =>
      dollars > 0 ? bar(values.length - 1 - i, heightOf(dollars, full), up) : '',
    )
    .join('');
}

/** The price of each second as the points of a line. */
export function line(prices: readonly string[]): string {
  const values = prices.map(Number);
  const low = Math.min(...values);
  const range = Math.max(...values) - low;
  return values
    .map((value, i) => {
      const y = range === 0 ? kMiddle : 90 - ((value - low) / range) * 80;
      return `${across(values.length - 1 - i)},${y.toFixed(1)}`;
    })
    .join(' ');
}
