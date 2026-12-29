// The owner's button (§ News): whoever's exchange it is may let something happen. Nobody else is
// shown it, and the exchange would not listen to them.

import type { Stories } from '@dse/api';
import { useEffect, useState } from 'preact/hooks';
import { api } from '../data/http';
import { instruments, me } from '../data/store';
import { Button, Dialog, Empty, Select } from '../ui';
import { kHeadlineKinds } from '../screens/world/words';
import css from './shell.module.css';

const kAny = '';

function Choose({ onClose }: { onClose: () => void }) {
  const [stories, setStories] = useState<Stories['stories']>();
  const [symbol, setSymbol] = useState(kAny);
  const [said, setSaid] = useState<string>();
  useEffect(() => {
    api
      .stories()
      .then((answer) => setStories(answer.stories))
      .catch(() => setSaid('The stories could not be loaded.'));
  }, []);
  const let_ = (story: Stories['stories'][number]) => {
    setSaid('Letting it out…');
    api
      .letOut(story.id, story.of_company && symbol !== kAny ? symbol : undefined)
      .then(onClose)
      .catch((error: unknown) =>
        setSaid(error instanceof Error ? error.message : 'It was not let out.'),
      );
  };
  const company = symbol === kAny ? 'a company' : symbol;
  const kinds = [...new Set((stories ?? []).map((story) => story.kind))];
  return (
    <Dialog title="Let something happen" onClose={onClose}>
      <div class={css.stories}>
        <header>
          <h2>Let something happen</h2>
          <Button kind="quiet" onClick={onClose}>
            Close
          </Button>
        </header>
        <p>
          The headline goes to everybody at once. It sets no price: it changes what the traders
          want, and they do the rest.
        </p>
        <Select
          label="Company, for news about one"
          chosen={symbol}
          onChoose={setSymbol}
          options={[
            { id: kAny, name: 'Any' },
            ...instruments.value
              .filter((one) => one.fund !== true)
              .map((one) => ({ id: one.symbol, name: `${one.symbol}, ${one.name}` })),
          ]}
        />
        {said !== undefined && <p role="status">{said}</p>}
        {stories === undefined && said === undefined && <Empty>Loading…</Empty>}
        {kinds.map((kind) => (
          <section key={kind}>
            <h3>{kHeadlineKinds[kind]}</h3>
            {stories
              ?.filter((story) => story.kind === kind)
              .map((story) => (
                <button key={story.id} type="button" onClick={() => let_(story)}>
                  {story.title.replaceAll('{company}', company).replaceAll('{other}', 'another')}
                </button>
              ))}
          </section>
        ))}
      </div>
    </Dialog>
  );
}

export function Owner() {
  const [open, setOpen] = useState(false);
  if (me.value?.owner !== true) {
    return null;
  }
  return (
    <>
      <button type="button" class={css.owner} onClick={() => setOpen(true)}>
        Drop news
      </button>
      {open && <Choose onClose={() => setOpen(false)} />}
    </>
  );
}
