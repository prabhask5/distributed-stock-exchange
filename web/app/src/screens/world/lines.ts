// The lines of the feed (§ Website): headlines and remarks as one list.

import type { Headline, Remark } from './words';

export type Filter = 'all' | 'news' | 'firms' | 'small';

interface Line {
  key: string;
  at: number;
  headline?: Headline;
  remark?: Remark;
}

/** The lines of the feed: the headlines and the remarks as one, the newest first. */
export function linesOf(
  headlines: readonly Headline[],
  remarks: readonly Remark[],
  filter: Filter,
  most: number,
): Line[] {
  const news =
    filter === 'all' || filter === 'news'
      ? headlines.map((headline) => ({
          key: headline.id,
          at: Date.parse(headline.time),
          headline,
        }))
      : [];
  const said =
    filter === 'news'
      ? []
      : remarks
          .filter((remark) => filter === 'all' || remark.small === (filter === 'small'))
          .map((remark) => ({
            key: `${remark.time}${remark.trader}`,
            at: Date.parse(remark.time),
            remark,
          }));
  return [...news, ...said].sort((a, b) => b.at - a.at).slice(0, most);
}
