// The trading hall as a drawing (§ Website): seen from above at an angle, the firms at desks along
// two walls, a post for each industry in the middle, and the small traders on foot. A line is a
// trade that was made. Everything in it is what the exchange said; only the walking is made up.

import type { WorldTrades } from '@dse/api';
import { markOf } from '../firms/FirmMark';
import { firmNames } from '../firms/firms';
import { colourOf, pixelsOf } from '../../ui/creature';
import { heat } from '../board/treemap';

export interface HallCompany {
  symbol: string;
  sector: string;
  tint: string;
  path: string;
  last: string;
  /** In percent since the last close. */
  change: number;
}

interface Walker {
  id: string;
  number: number;
  x: number;
  y: number;
  toX: number;
  toY: number;
  speed: number;
  /** Above nothing just after it bought, below just after it sold. */
  just: number;
  sprite: HTMLCanvasElement;
}

interface Post {
  sector: string;
  short: string;
  x: number;
  y: number;
  symbols: string[];
}

interface Desk {
  id: string;
  mark: Path2D;
  x: number;
  y: number;
  just: number;
}

interface Shot {
  from: () => readonly [number, number];
  post: Post;
  buys: boolean;
  firm: boolean;
  at: number;
}

type At = readonly [number, number];

const kSmallTraders = 120;
const kSide = 20.5;
const kMostShots = 110;
const kShotSeconds = 0.5;
const kColours = { up: '#6ccf7f', down: '#ff6b5e' };

function spriteOf(id: string): HTMLCanvasElement {
  const canvas = document.createElement('canvas');
  canvas.width = 8;
  canvas.height = 8;
  const pen = canvas.getContext('2d');
  for (const { x, y, eye } of pixelsOf(id)) {
    if (pen !== null) {
      pen.fillStyle = eye ? '#111' : colourOf(id);
      pen.fillRect(x, y, 1, 1);
    }
  }
  return canvas;
}

export class Hall {
  private readonly desks: Desk[];
  private readonly walkers: Walker[];
  private readonly shots: Shot[] = [];
  /** Trades that are yet to be shown: a second's are spread over the next one. */
  private readonly due: { at: number; trader: string; symbol: string; buys: boolean }[] = [];
  private posts: Post[] = [];
  private companies: HallCompany[] = [];
  private readonly paths = new Map<string, Path2D>();
  private heatOf = new Map<string, number>();
  private shown = '';
  private now = 0;
  private unit = 1;
  private centre: At = [0, 0];

  constructor() {
    const ids = Object.keys(firmNames.value);
    const half = Math.ceil(ids.length / 2);
    this.desks = ids.map((id, i) => ({
      id,
      mark: new Path2D(markOf(id)),
      x: i < half ? 0.6 : 1.2 + (i - half) * 1.58,
      y: i < half ? 1.2 + i * 1.58 : 0.6,
      just: 0,
    }));
    this.walkers = Array.from({ length: kSmallTraders }, (_, number) => {
      const id = `small-${String(number + 1).padStart(3, '0')}`;
      const place = () => 2 + Math.random() * 18;
      return {
        id,
        number,
        x: place(),
        y: place(),
        toX: place(),
        toY: place(),
        speed: 1,
        just: 0,
        sprite: spriteOf(id),
      };
    });
  }

  /** What is listed and how each stands now; the posts are made of the industries. */
  list(companies: HallCompany[], shorten: (sector: string) => string): void {
    this.companies = companies;
    for (const one of companies) {
      if (!this.paths.has(one.symbol)) {
        this.paths.set(one.symbol, new Path2D(one.path));
      }
    }
    const sectors = [...new Set(companies.map((one) => one.sector))];
    if (sectors.join() !== this.shown) {
      this.shown = sectors.join();
      this.posts = sectors.slice(0, 9).map((sector, i) => ({
        sector,
        short: shorten(sector),
        x: 4.6 + (i % 3) * 5.9,
        y: 4.6 + Math.floor(i / 3) * 5.9,
        symbols: companies.filter((one) => one.sector === sector).map((one) => one.symbol),
      }));
    }
  }

  /** Companies a headline is about: their posts glow for a while. */
  shake(symbols: readonly string[]): void {
    symbols.forEach((symbol) => this.heatOf.set(symbol, 1));
  }

  /** A second of trades, shown over the next second. */
  traded(second: WorldTrades): void {
    if (this.due.length > 2 * kMostShots) {
      return;
    }
    for (const move of second.moves) {
      if (move.net !== 0 && move.trader !== 'people') {
        this.due.push({
          at: this.now + Math.random(),
          trader: move.trader,
          symbol: move.symbol,
          buys: move.net > 0,
        });
      }
    }
  }

  private show(trader: string, symbol: string, buys: boolean): void {
    const post = this.posts.find((one) => one.symbols.includes(symbol));
    if (post === undefined || this.shots.length >= kMostShots) {
      return;
    }
    const desk = this.desks.find((one) => one.id === trader);
    if (desk !== undefined) {
      desk.just = buys ? 1 : -1;
      const from = () => this.on(desk.x + 0.55, desk.y + 0.55, 1.35);
      this.shots.push({ from, post, buys, firm: true, at: this.now });
      return;
    }
    const walker = this.walkers.find((one) => one.id === trader);
    if (walker !== undefined) {
      walker.just = buys ? 1 : -1;
      // It goes to where it trades, and stays about for the next one.
      const angle = Math.random() * 2 * Math.PI;
      const far = 1.9 + Math.random() * 1.2;
      walker.toX = Math.min(20, Math.max(1.9, post.x + 1 + Math.cos(angle) * far));
      walker.toY = Math.min(20, Math.max(1.9, post.y + 1 + Math.sin(angle) * far));
      walker.speed = 3 + Math.random() * 2;
      const from = () => this.on(walker.x, walker.y, 0.8);
      this.shots.push({ from, post, buys, firm: false, at: this.now });
    }
  }

  /** Where a place on the floor is in the picture, `z` above it. */
  private on(x: number, y: number, z = 0): At {
    return [
      this.centre[0] + (x - y) * this.unit,
      this.centre[1] + (x + y) * this.unit * 0.5 - z * this.unit,
    ];
  }

  private walk(seconds: number): void {
    for (const walker of this.walkers) {
      let far = Math.hypot(walker.toX - walker.x, walker.toY - walker.y);
      if (far < 0.15 && Math.random() < seconds * 0.12) {
        walker.toX = 2 + Math.random() * 18;
        walker.toY = 2 + Math.random() * 18;
        walker.speed = 0.7 + Math.random();
        far = Math.hypot(walker.toX - walker.x, walker.toY - walker.y);
      }
      if (far > 0.1) {
        const step = Math.min(far, walker.speed * seconds);
        walker.x += ((walker.toX - walker.x) / far) * step;
        walker.y += ((walker.toY - walker.y) / far) * step;
      }
      // Around the posts, not through them.
      for (const { x, y } of this.posts) {
        const [left, right] = [walker.x - x + 0.35, x + 2.35 - walker.x];
        const [above, below] = [walker.y - y + 0.35, y + 2.35 - walker.y];
        const least = Math.min(left, right, above, below);
        if (least <= 0) {
          continue;
        }
        if (least === left) {
          walker.x = x - 0.36;
        } else if (least === right) {
          walker.x = x + 2.36;
        } else if (least === above) {
          walker.y = y - 0.36;
        } else {
          walker.y = y + 2.36;
        }
      }
    }
  }

  /** The trader whose place is nearest to a point of the picture, within reach of a finger. */
  at(px: number, py: number): string | undefined {
    let best: string | undefined;
    let nearest = Math.max(14, this.unit * 1.1);
    const look = (id: string, [x, y]: At) => {
      const far = Math.hypot(px - x, py - y);
      if (far < nearest) {
        nearest = far;
        best = id;
      }
    };
    this.desks.forEach((desk) => look(desk.id, this.on(desk.x + 0.55, desk.y + 0.55, 1.2)));
    this.walkers.forEach((walker) => look(walker.id, this.on(walker.x, walker.y, 0.4)));
    return best;
  }

  /** One picture, `seconds` after the last. With `still` nobody hops about. */
  draw(
    pen: CanvasRenderingContext2D,
    width: number,
    height: number,
    seconds: number,
    still: boolean,
    marked: string | undefined,
  ): void {
    this.now += seconds;
    this.unit = Math.min(width / 41, (height - 20) / 24.5);
    this.centre = [width / 2, (height - 24.4 * this.unit) / 2 + 3.7 * this.unit];
    const unit = this.unit;
    const on = this.on.bind(this);
    for (let i = this.due.length - 1; i >= 0; i -= 1) {
      const trade = this.due[i];
      if (trade !== undefined && trade.at <= this.now) {
        this.due.splice(i, 1);
        this.show(trade.trader, trade.symbol, trade.buys);
      }
    }
    if (!still) {
      this.walk(seconds);
    }
    pen.clearRect(0, 0, width, height);
    const shape = (corners: readonly At[], fill: string, line?: string) => {
      pen.beginPath();
      corners.forEach(([x, y]) => pen.lineTo(x, y));
      pen.closePath();
      pen.fillStyle = fill;
      pen.fill();
      if (line !== undefined) {
        pen.strokeStyle = line;
        pen.lineWidth = 1;
        pen.stroke();
      }
    };
    const box = (
      [x, y]: At,
      size: number,
      tall: number,
      [top, left, right]: readonly [string, string, string],
    ) => {
      const [x2, y2] = [x + size, y + size];
      shape([on(x, y2), on(x2, y2), on(x2, y2, tall), on(x, y2, tall)], left);
      shape([on(x2, y), on(x2, y2), on(x2, y2, tall), on(x2, y, tall)], right);
      shape([on(x, y, tall), on(x2, y, tall), on(x2, y2, tall), on(x, y2, tall)], top);
    };
    this.room(pen, shape);
    // From the back to the front, so that what is nearer covers what is behind it.
    const things: { depth: number; draw: () => void }[] = [];
    for (const desk of this.desks) {
      things.push({
        depth: desk.x + desk.y + 1,
        draw: () => {
          const top = desk.just > 0.15 ? '#2f5a38' : desk.just < -0.15 ? '#6b332e' : '#333';
          box([desk.x, desk.y], 1.1, 0.55, [top, '#262626', '#202020']);
          const [x, y] = on(desk.x + 0.55, desk.y + 0.55, 1.35);
          pen.fillStyle = '#c9c9c9';
          pen.beginPath();
          pen.arc(x, y, unit * 0.62, 0, 2 * Math.PI);
          pen.fill();
          if (marked === desk.id) {
            pen.strokeStyle = '#ffb000';
            pen.lineWidth = 2;
            pen.stroke();
          }
          pen.save();
          pen.translate(x - unit * 0.5, y - unit * 0.5);
          pen.scale(unit / 32, unit / 32);
          pen.fillStyle = '#111';
          pen.fill(desk.mark, 'evenodd');
          pen.restore();
          desk.just *= Math.exp(-seconds * 4);
        },
      });
    }
    for (const post of this.posts) {
      things.push({ depth: post.x + post.y + 2, draw: () => this.post(pen, post, box) });
    }
    for (const walker of this.walkers) {
      things.push({
        depth: walker.x + walker.y,
        draw: () => this.walker(pen, walker, seconds, still, marked === walker.id),
      });
    }
    things.sort((a, b) => a.depth - b.depth).forEach((thing) => thing.draw());
    this.fly(pen);
    this.heatOf.forEach((heatNow, symbol) =>
      this.heatOf.set(symbol, heatNow * Math.exp(-seconds / 25)),
    );
  }

  /** The floor, and on its two walls every company's price. */
  private room(
    pen: CanvasRenderingContext2D,
    shape: (corners: readonly At[], fill: string, line?: string) => void,
  ): void {
    const on = this.on.bind(this);
    const unit = this.unit;
    shape([on(0, 0), on(kSide, 0), on(kSide, kSide), on(0, kSide)], '#1b1b1b', '#3a3a3a');
    pen.strokeStyle = '#232323';
    pen.beginPath();
    for (let i = 1; i < kSide; i += 1.5) {
      pen.moveTo(...on(i, 0));
      pen.lineTo(...on(i, kSide));
      pen.moveTo(...on(0, i));
      pen.lineTo(...on(kSide, i));
    }
    pen.stroke();
    const kWall = 3.6;
    shape([on(0, 0), on(kSide, 0), on(kSide, 0, kWall), on(0, 0, kWall)], '#161616', '#333');
    shape([on(0, 0), on(0, kSide), on(0, kSide, kWall), on(0, 0, kWall)], '#141414', '#333');
    this.companies.slice(0, 24).forEach((one, i) => {
      const right = i < 12;
      const from = 0.5 + (i % 12) * 1.65;
      const to = from + 1.45;
      const corners: readonly At[] = right
        ? [on(from, 0, 3.2), on(to, 0, 3.2), on(to, 0, 1.9), on(from, 0, 1.9)]
        : [on(0, to, 3.2), on(0, from, 3.2), on(0, from, 1.9), on(0, to, 1.9)];
      shape(corners, heat(one.change));
      const [corner] = corners;
      pen.save();
      pen.transform(
        unit * 0.045,
        (right ? 1 : -1) * unit * 0.0225,
        0,
        unit * 0.045,
        corner?.[0] ?? 0,
        corner?.[1] ?? 0,
      );
      pen.fillStyle = '#fff';
      pen.textAlign = 'center';
      pen.font = "700 9.5px 'IBM Plex Sans', sans-serif";
      pen.fillText(one.symbol, 16, 12);
      pen.font = "500 8.5px 'IBM Plex Sans', sans-serif";
      pen.fillText(one.last, 16, 23);
      pen.restore();
    });
  }

  private post(
    pen: CanvasRenderingContext2D,
    post: Post,
    box: (at: At, size: number, tall: number, faces: readonly [string, string, string]) => void,
  ): void {
    const unit = this.unit;
    const its = this.companies.filter((one) => post.symbols.includes(one.symbol));
    const hot = Math.max(0, ...its.map((one) => this.heatOf.get(one.symbol) ?? 0));
    if (hot > 0.05) {
      const [x, y] = this.on(post.x + 1, post.y + 1);
      const glow = pen.createRadialGradient(x, y, 0, x, y, unit * 4.6);
      glow.addColorStop(0, `rgb(242 193 78 / ${Math.min(0.5, hot * 0.5).toFixed(3)})`);
      glow.addColorStop(1, 'rgb(242 193 78 / 0)');
      pen.save();
      pen.translate(0, y / 2);
      pen.scale(1, 0.5);
      pen.fillStyle = glow;
      pen.fillRect(x - unit * 5, y - unit * 5, unit * 10, unit * 10);
      pen.restore();
    }
    box([post.x, post.y], 2, 1.9, ['#3a3a3a', '#2a2a2a', '#222']);
    its.slice(0, 4).forEach((one, i) => {
      const left = i % 2 === 0;
      const z = 1.75 - Math.floor(i / 2) * 0.85;
      const [x, y] = left
        ? this.on(post.x + 0.15, post.y + 2, z)
        : this.on(post.x + 2, post.y + 1.9, z);
      pen.save();
      pen.transform(unit * 0.0235, (left ? 1 : -1) * unit * 0.01175, 0, unit * 0.0235, x, y);
      pen.fillStyle = one.tint;
      pen.fillRect(0, 0, 32, 32);
      const path = this.paths.get(one.symbol);
      if (path !== undefined) {
        pen.fillStyle = '#111';
        pen.fill(path, 'evenodd');
      }
      pen.fillStyle = heat(one.change);
      pen.fillRect(35, 0, 38, 32);
      pen.fillStyle = '#fff';
      pen.textAlign = 'left';
      pen.font = "700 14px 'IBM Plex Sans', sans-serif";
      pen.fillText(`${one.change >= 0 ? '+' : '−'}${Math.abs(one.change).toFixed(1)}`, 37, 21);
      pen.restore();
    });
    const [x, y] = this.on(post.x + 1, post.y + 1, 1.9);
    pen.textAlign = 'center';
    pen.fillStyle = '#ececec';
    pen.font = `700 ${Math.max(11, unit * 0.72)}px 'IBM Plex Sans', sans-serif`;
    pen.fillText(post.short, x, y + unit * 0.25);
  }

  private walker(
    pen: CanvasRenderingContext2D,
    walker: Walker,
    seconds: number,
    still: boolean,
    marked: boolean,
  ): void {
    const unit = this.unit;
    const [x, y] = this.on(walker.x, walker.y);
    const size = Math.max(9, unit * 0.82);
    const walks = Math.hypot(walker.toX - walker.x, walker.toY - walker.y) > 0.1 && !still;
    const hop = walks
      ? Math.abs(Math.sin(this.now * walker.speed * 4 + walker.number)) * unit * 0.18
      : 0;
    pen.fillStyle = 'rgb(0 0 0 / 45%)';
    pen.fillRect(x - size * 0.35, y - size * 0.06, size * 0.7, size * 0.14);
    if (marked) {
      pen.strokeStyle = '#ffb000';
      pen.lineWidth = 2;
      pen.strokeRect(x - size * 0.6, y - size * 1.15, size * 1.2, size * 1.3);
    }
    pen.imageSmoothingEnabled = false;
    pen.drawImage(walker.sprite, x - size / 2, y - size - hop, size, size);
    const just = Math.abs(walker.just);
    if (just > 0.08) {
      pen.globalAlpha = just;
      pen.fillStyle = walker.just > 0 ? kColours.up : kColours.down;
      pen.font = `700 ${Math.max(11, unit * 0.7)}px sans-serif`;
      pen.textAlign = 'center';
      pen.fillText(walker.just > 0 ? '▲' : '▼', x, y - size - 2 - unit * (1 - just) * 0.7);
      pen.globalAlpha = 1;
      walker.just *= Math.exp(-seconds * 1.6);
    }
  }

  /** The trades on their way from who made them to the post of the company. */
  private fly(pen: CanvasRenderingContext2D): void {
    for (let i = this.shots.length - 1; i >= 0; i -= 1) {
      const shot = this.shots[i];
      if (shot === undefined) {
        continue;
      }
      const gone = (this.now - shot.at) / kShotSeconds;
      if (gone >= 1) {
        this.shots.splice(i, 1);
        continue;
      }
      const from = shot.from();
      const to = this.on(shot.post.x + 1, shot.post.y + 1, 2.2);
      const high: At = [(from[0] + to[0]) / 2, Math.min(from[1], to[1]) - this.unit * 1.6];
      const along = (part: number): [number, number] => {
        const rest = 1 - part;
        return [0, 1].map(
          (axis) =>
            rest ** 2 * (from[axis] ?? 0) +
            2 * part * rest * (high[axis] ?? 0) +
            part ** 2 * (to[axis] ?? 0),
        ) as [number, number];
      };
      pen.strokeStyle = shot.buys ? kColours.up : kColours.down;
      pen.lineWidth = shot.firm ? 1.6 : 1.2;
      pen.globalAlpha = 0.85 * (1 - gone * 0.5);
      pen.beginPath();
      for (let step = 0; step <= 6; step += 1) {
        pen.lineTo(...along(Math.min(1, Math.max(0, gone - 0.28 + (step * 0.28) / 6))));
      }
      pen.stroke();
      pen.globalAlpha = 1;
    }
  }
}
