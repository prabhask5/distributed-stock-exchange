// Where the tour's card stands (§ Website).

import { placeBeside } from '../../web/app/src/shell/place';

const kDesk = { width: 1440, height: 900 };
const kPhone = { width: 412, height: 839 };
const kCard = { width: 336, height: 200 };

describe('the tour', () => {
  it('stands on the side with the most room, level with what it is about', () => {
    // The ticket, at the left edge; the book, at the right.
    expect(placeBeside({ left: 0, top: 100, width: 272, height: 800 }, kCard, kDesk)).toEqual({
      left: 284,
      top: 100,
    });
    expect(placeBeside({ left: 1136, top: 100, width: 304, height: 530 }, kCard, kDesk)).toEqual({
      left: 788,
      top: 100,
    });
  });

  it('stands above or below where a phone has no room beside', () => {
    expect(placeBeside({ left: 0, top: 60, width: 412, height: 50 }, kCard, kPhone)).toEqual({
      left: 12,
      top: 122,
    });
    expect(placeBeside({ left: 0, top: 600, width: 412, height: 200 }, kCard, kPhone)).toEqual({
      left: 12,
      top: 388,
    });
  });

  it('stays inside, is in the middle when nothing is there and at the bottom when there is no room', () => {
    expect(
      placeBeside({ left: 272, top: 800, width: 600, height: 90 }, kCard, kDesk).top,
    ).toBeLessThanOrEqual(688);
    expect(placeBeside(undefined, kCard, kPhone)).toEqual({ left: 38, top: 319.5 });
    expect(placeBeside({ left: 0, top: 100, width: 412, height: 690 }, kCard, kPhone)).toEqual({
      left: 38,
      top: 627,
    });
  });
});
