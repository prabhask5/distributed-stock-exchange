// Where the tour's card stands beside what it is about.

export interface Box {
  left: number;
  top: number;
  width: number;
  height: number;
}

const kGap = 12;

/**
 * The top left corner of a card of `card`'s size beside `target`, inside `view`: on the side with
 * the most room of those it fits at (right, left, below, above), and level with the target; at the
 * bottom when it fits at none, as over a phone's whole screen, and in the middle without a target.
 */
export function placeBeside(
  target: Box | undefined,
  card: { width: number; height: number },
  view: { width: number; height: number },
): { left: number; top: number } {
  const middle = {
    left: Math.max(kGap, (view.width - card.width) / 2),
    top: Math.max(kGap, (view.height - card.height) / 2),
  };
  if (target === undefined) {
    return middle;
  }
  const within = (at: number, size: number, room: number) =>
    Math.max(kGap, Math.min(at, room - size - kGap));
  const right = target.left + target.width;
  const bottom = target.top + target.height;
  const level = within(target.top, card.height, view.height);
  const along = within(target.left, card.width, view.width);
  const sides = [
    { room: view.width - right - card.width, left: right + kGap, top: level },
    {
      room: target.left - card.width,
      left: target.left - card.width - kGap,
      top: level,
    },
    { room: view.height - bottom - card.height, left: along, top: bottom + kGap },
    { room: target.top - card.height, left: along, top: target.top - card.height - kGap },
  ].filter((side) => side.room >= 2 * kGap);
  const best = sides.sort((a, b) => b.room - a.room)[0];
  return best === undefined
    ? { left: middle.left, top: Math.max(kGap, view.height - card.height - kGap) }
    : { left: best.left, top: best.top };
}
