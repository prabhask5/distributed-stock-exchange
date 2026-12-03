// The Developers page (spec 09): what a program needs to trade here. Its FIX credentials and
// API tokens (made, listed, revoked; a secret shown once), where to connect, a working start
// in QuickFIX/J, Python and JavaScript, and every WebSocket message with an example.

import type { Credentials } from '@dse/api';
import { clientExamples, serverExamples } from '@dse/api';
import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { me, site } from '../../data/store';
import { Button, Choice, Empty, Field, Tabs } from '../../ui';
import css from './developers.module.css';

type Kind = 'fix' | 'tokens';
type Row = Credentials['credentials'][number];
type Sample = 'quickfixj' | 'simplefix' | 'javascript' | 'python';

/** Where FIX clients connect, as the gateway says, or the web's host on 9878. */
function fixEndpoint(): { host: string; port: string; tls: boolean; comp: string } {
  const config = site.value;
  const [host = location.hostname, port = '9878'] = (
    config?.fix_address ?? `${location.hostname}:9878`
  ).split(/:(?=\d+$)/);
  return { host, port, tls: config?.fix_tls ?? false, comp: config?.fix_comp_id ?? 'DSE' };
}

function Copy({ text, label }: { text: string; label: string }) {
  const [done, setDone] = useState(false);
  return (
    <Button
      kind="quiet"
      aria-label={label}
      onClick={() =>
        void navigator.clipboard?.writeText(text).then(() => {
          setDone(true);
          setTimeout(() => setDone(false), 1500);
        })
      }
    >
      {done ? 'Copied' : 'Copy'}
    </Button>
  );
}

/** A secret just made: shown here, once. */
function Secret({ name, secret, onDone }: { name: string; secret: string; onDone: () => void }) {
  return (
    <div class={css.secret} role="status">
      <p>
        <strong>Copy the secret of {name} now.</strong> It is not shown again; the exchange keeps
        only its hash.
      </p>
      <div class={css.code}>
        <code data-testid="secret">{secret}</code>
        <Copy text={secret} label="Copy the secret" />
      </div>
      <Button kind="quiet" onClick={onDone}>
        I have copied it
      </Button>
    </div>
  );
}

function List({ kind }: { kind: Kind }) {
  const [rows, setRows] = useState<Row[]>();
  const [label, setLabel] = useState('');
  const [scope, setScope] = useState<'trade' | 'read'>('trade');
  const [made, setMade] = useState<{ name: string; secret: string }>();
  const [fault, setFault] = useState<string>();
  const load = () => {
    api
      .credentials(kind)
      .then((answer) => setRows(answer.credentials))
      .catch(() => setRows([]));
  };
  useEffect(load, [kind]);
  const make = (event: Event) => {
    event.preventDefault();
    setFault(undefined);
    api
      .makeCredential(kind, { label: label.trim(), ...(kind === 'tokens' ? { scope } : {}) })
      .then((answer) => {
        setMade({ name: answer.credential.name, secret: answer.secret });
        setLabel('');
        load();
      })
      .catch((error: unknown) =>
        setFault(error instanceof Error ? error.message : 'Nothing was made.'),
      );
  };
  const revoke = (row: Row) => {
    void api.revoke(kind, row.id).then(load);
  };
  const fix = kind === 'fix';
  return (
    <div class={css.list}>
      <p class={css.lead}>
        {fix
          ? 'A FIX credential is a SenderCompID and a password. Its orders are cancelled when its session ends.'
          : 'An API token is a bearer for the HTTP API and the WebSocket. One that reads cannot trade.'}
      </p>
      {made !== undefined && (
        <Secret name={made.name} secret={made.secret} onDone={() => setMade(undefined)} />
      )}
      <form class={css.make} onSubmit={make}>
        <Field label="Label" value={label} onInput={setLabel} inputMode="text" />
        {!fix && (
          <Choice
            label="Scope"
            chosen={scope}
            onChoose={setScope}
            options={[
              { id: 'trade', name: 'Trade' },
              { id: 'read', name: 'Read only' },
            ]}
          />
        )}
        <Button kind="primary" type="submit">
          {fix ? 'Make a FIX credential' : 'Make a token'}
        </Button>
      </form>
      {fault !== undefined && (
        <p class={css.fault} role="alert">
          {fault}
        </p>
      )}
      {rows === undefined ? (
        <Empty>Loading…</Empty>
      ) : rows.length === 0 ? (
        <Empty>{fix ? 'No FIX credentials yet.' : 'No tokens yet.'}</Empty>
      ) : (
        <table class={css.table}>
          <thead>
            <tr>
              <th>{fix ? 'SenderCompID' : 'Token'}</th>
              <th>Label</th>
              {!fix && <th>Scope</th>}
              <th>Made</th>
              <th>Last used</th>
              <th>
                <span class="quiet">Actions</span>
              </th>
            </tr>
          </thead>
          <tbody>
            {rows.map((row) => (
              <tr key={row.id}>
                <td>
                  <code>{fix ? row.name : `${row.name}…`}</code>
                </td>
                <td>{row.label === '' ? '–' : row.label}</td>
                {!fix && <td>{row.scope === 'read' ? 'Read only' : 'Trade'}</td>}
                <td>{row.created.slice(0, 10)}</td>
                <td>{row.last_used === undefined ? 'Never' : row.last_used.slice(0, 10)}</td>
                <td class={css.end}>
                  <Button
                    kind="quiet"
                    aria-label={`Revoke ${row.name}`}
                    onClick={() => revoke(row)}
                  >
                    Revoke
                  </Button>
                </td>
              </tr>
            ))}
          </tbody>
        </table>
      )}
    </div>
  );
}

function samples(): Record<Sample, { name: string; code: string }> {
  const fix = fixEndpoint();
  const web = `${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/api/v1/ws`;
  return {
    quickfixj: {
      name: 'QuickFIX/J',
      code: `[default]
ConnectionType=initiator
BeginString=FIX.4.4
TargetCompID=${fix.comp}
SenderCompID=DSE-YOURCREDENTIAL
SocketConnectHost=${fix.host}
SocketConnectPort=${fix.port}
SocketUseSSL=${fix.tls ? 'Y' : 'N'}
HeartBtInt=30
StartTime=00:00:00
EndTime=00:00:00
UseDataDictionary=Y
DataDictionary=FIX44.xml

[session]
# The password goes in the Logon (553 Username, 554 Password), set in toAdmin.`,
    },
    simplefix: {
      name: 'Python, simplefix',
      code: `import socket${fix.tls ? ', ssl' : ''}
import simplefix

raw = socket.create_connection(("${fix.host}", ${fix.port}))
${fix.tls ? `link = ssl.create_default_context().wrap_socket(raw, server_hostname="${fix.host}")` : 'link = raw'}

logon = simplefix.FixMessage()
logon.append_pair(8, "FIX.4.4")
logon.append_pair(35, "A")
logon.append_pair(49, "DSE-YOURCREDENTIAL")
logon.append_pair(56, "${fix.comp}")
logon.append_pair(34, 1)
logon.append_utc_timestamp(52)
logon.append_pair(98, 0)
logon.append_pair(108, 30)
logon.append_pair(553, "DSE-YOURCREDENTIAL")
logon.append_pair(554, "YOUR-PASSWORD")
link.sendall(logon.encode())

parser = simplefix.FixParser()
parser.append_buffer(link.recv(4096))
print(parser.get_message())`,
    },
    javascript: {
      name: 'JavaScript',
      code: `// In a browser on this site the session cookie is enough; elsewhere, a token.
const socket = new WebSocket("${web}");
const prints = [];
socket.onopen = () => {
  socket.send(JSON.stringify({ type: "subscribe", v: 1, id: "s1", channels: ["book:QUILO", "trades:QUILO"] }));
};
socket.onmessage = (event) => {
  const message = JSON.parse(event.data);
  if (message.type === "trade") prints.push([message.time, message.price, message.quantity]);
};`,
    },
    python: {
      name: 'Python, websockets',
      code: `import asyncio, json
import websockets

async def main():
    async with websockets.connect(
        "${web}",
        additional_headers={"Authorization": "Bearer dse_YOURTOKEN"},
    ) as socket:
        await socket.send(json.dumps({"type": "subscribe", "v": 1, "id": "s1", "channels": ["account"]}))
        await socket.send(json.dumps({
            "type": "order.new", "v": 1, "id": "o1", "symbol": "QUILO", "side": "buy",
            "order_type": "limit", "time_in_force": "day", "quantity": 100, "price": "48.00",
        }))
        async for text in socket:
            print(json.loads(text))

asyncio.run(main())`,
    },
  };
}

function Samples() {
  const [chosen, setChosen] = useState<Sample>('quickfixj');
  const all = samples();
  const sample = all[chosen];
  return (
    <section class={css.part} aria-labelledby="samples">
      <h2 id="samples">Code to start from</h2>
      <Tabs
        label="Code to start from"
        chosen={chosen}
        onChoose={setChosen}
        tabs={(Object.keys(all) as Sample[]).map((id) => ({ id, name: all[id].name }))}
      />
      <div class={css.sample} role="tabpanel">
        <Copy text={sample.code} label={`Copy the ${sample.name} code`} />
        <pre tabIndex={0} aria-label={`${sample.name} code`}>
          <code>{sample.code}</code>
        </pre>
      </div>
    </section>
  );
}

function Reference() {
  return (
    <section class={css.part} aria-labelledby="reference">
      <h2 id="reference">WebSocket messages</h2>
      <p class={css.lead}>
        Every message is one JSON object with a <code>type</code> and <code>"v": 1</code>. Prices
        are decimal strings, quantities integers, times RFC 3339 in UTC. The full reference, with
        every member, is{' '}
        <a href="https://github.com/prabhask5/distributed-stock-exchange/blob/main/docs/websocket-api.md">
          docs/websocket-api.md
        </a>
        ; the machine-readable one is the JSON Schema beside it.
      </p>
      {[
        { title: 'You send', examples: clientExamples },
        { title: 'The exchange sends', examples: serverExamples },
      ].map((group) => (
        <div key={group.title}>
          <h3>{group.title}</h3>
          <dl class={css.messages}>
            {group.examples.map((example, index) => (
              <div key={`${example.type}-${index}`}>
                <dt>
                  <code>{example.type}</code>
                </dt>
                <dd>
                  <pre>
                    <code>{JSON.stringify(example)}</code>
                  </pre>
                </dd>
              </div>
            ))}
          </dl>
        </div>
      ))}
    </section>
  );
}

export function Developers() {
  const [kind, setKind] = useState<Kind>('fix');
  const fix = fixEndpoint();
  useEffect(() => {
    document.title = 'Developers on the Distributed Stock Exchange';
  }, []);
  const signedIn = me.value !== null && me.value !== undefined;
  return (
    <div class={css.developers}>
      <h1>Trade from a program</h1>
      <section class={css.part} aria-labelledby="connect">
        <h2 id="connect">Where to connect</h2>
        <dl class={css.where}>
          <div>
            <dt>FIX 4.4</dt>
            <dd>
              <code>
                {fix.host}:{fix.port}
              </code>{' '}
              {fix.tls ? 'over TLS' : 'plain TCP'}, TargetCompID <code>{fix.comp}</code>
            </dd>
          </div>
          <div>
            <dt>WebSocket</dt>
            <dd>
              <code>
                {location.protocol === 'https:' ? 'wss' : 'ws'}://{location.host}/api/v1/ws
              </code>
            </dd>
          </div>
          <div>
            <dt>HTTP API</dt>
            <dd>
              <code>{location.origin}/api/v1/</code>, with <code>Authorization: Bearer</code> and a
              token
            </dd>
          </div>
        </dl>
      </section>
      <section class={css.part} aria-labelledby="credentials">
        <h2 id="credentials">Credentials</h2>
        {signedIn ? (
          <>
            <Tabs
              label="Credentials"
              chosen={kind}
              onChoose={setKind}
              tabs={[
                { id: 'fix', name: 'FIX' },
                { id: 'tokens', name: 'API tokens' },
              ]}
            />
            <div role="tabpanel">
              <List key={kind} kind={kind} />
            </div>
          </>
        ) : (
          <Empty>Open an account to make credentials for it.</Empty>
        )}
      </section>
      <Samples />
      <Reference />
    </div>
  );
}
