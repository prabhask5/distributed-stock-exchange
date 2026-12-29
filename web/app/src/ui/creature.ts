// A small trader's face (§ Website): a little creature of eight by eight, drawn from its number,
// so that it is the same on every page and nobody's is quite another's.

export interface Pixel {
  x: number;
  y: number;
  eye: boolean;
}

const kColours = [
  '#e8a87c',
  '#7cc4e8',
  '#c79bf2',
  '#f2d27c',
  '#8fe0c0',
  '#f29bb8',
  '#a9b8ff',
  '#d6e07c',
];

function numberOf(id: string): number {
  return Math.max(0, Number(id.replace('small-', '')) - 1) || 0;
}

export function colourOf(id: string): string {
  const number = numberOf(id);
  return kColours[(number * 5 + Math.floor(number / 12)) % kColours.length] ?? '#a6a6a6';
}

/** Its pixels, the left half mirrored. */
export function pixelsOf(id: string): Pixel[] {
  let at = numberOf(id) * 7919 + 13;
  const next = () => (at = (at * 16807 + 7) % 2147483647) / 2147483647;
  next();
  next();
  const ears = next() < 0.5;
  const arms = next() < 0.5;
  const legs = Math.floor(next() * 3);
  const pixels: Pixel[] = [];
  for (let y = 0; y < 8; y += 1) {
    for (let x = 0; x < 4; x += 1) {
      let on = y >= 1 && y <= 5 && (x > 0 || (arms && (y === 3 || y === 4)));
      if (y === 0) {
        on = ears ? x === 1 : x === 2;
      } else if (y === 1 && x === 1) {
        on = ears || next() < 0.5;
      } else if (y === 6) {
        on = [x === 1 || x === 3, x === 1 || x === 2, x === 2][legs] ?? false;
      } else if (y === 7) {
        on = [x === 1, x === 1, x === 1 || x === 2][legs] ?? false;
      }
      if (on) {
        const eye = x === 2 && (y === 2 || y === 3);
        pixels.push({ x, y, eye }, { x: 7 - x, y, eye });
      }
    }
  }
  return pixels;
}
