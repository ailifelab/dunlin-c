// Observe the fixed upstream session repair on committed event prefixes.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = resolve(process.argv[2]);
const require = createRequire(resolve(root, 'fixture.mjs'));
const { transformSync } = require('esbuild');
const source = pathToFileURL(resolve(root, 'packages/core/session/src')).href + '/';
registerHooks({
  load(url, context, next) {
    if (!url.startsWith(source) || !url.endsWith('.ts')) return next(url, context);
    const filename = fileURLToPath(url);
    const { code } = transformSync(readFileSync(filename, 'utf8'), {
      loader: 'ts', format: 'esm', sourcefile: filename,
    });
    return { format: 'module', source: code, shortCircuit: true };
  },
});

const path = resolve(root, 'packages/core/session/src/repair.ts');
const { openTurnClosers } = await import(pathToFileURL(path));
const cause = { kind: 'interrupted' };
const event = (type, data, rest) => ({ type, data, ...rest });
const start = event('turn/start', { turn: 1 });
const step = number => event('step/start', { turn: 1, step: number });
const assistant = id => event('assistant/message', {
  turn: 1, step: 1, message: { content: [{ type: 'tool-call', id }] },
});
const dispatch = id => event('tool/call', { callId: id, turn: 1, step: 1 });
const receipt = id => event('tool/result', {
  turn: 1, step: 1, message: { source: { kind: 'tool', callId: id } },
}, { surfaceOp: 'append' });

function close(prefix) {
  const events = prefix.map((row, index) => ({ ...row, seq: index + 1, time: 9 }));
  const before = JSON.stringify(events);
  const closers = openTurnClosers(events, cause);
  assert.equal(JSON.stringify(events), before);
  assert.deepEqual(closers.map(row => row.seq), closers.map((_, i) => events.length + i + 1));
  assert(closers.every(row => row.time === 9));
  assert.deepEqual(openTurnClosers([...events, ...closers], cause), []);
  return closers;
}

const settled = [start, step(1), assistant('write-once'), dispatch('write-once'), receipt('write-once'),
  event('step/end', { turn: 1, step: 1 }), step(2)];
const model = close(settled);
assert.deepEqual(model.map(row => row.type), ['step/end', 'turn/end']);
assert.equal(model[0].data.step, 2);
assert.deepEqual(model[1].data.reason, cause);
console.log(JSON.stringify({ case: 'model-in-flight', appended: model.map(row => row.type),
  interrupted: model[1].data.reason.kind, addedToolReceipts: 0 }));

for (const started of [false, true]) {
  const events = [start, step(1), assistant('pending')];
  if (started) events.push(dispatch('pending'));
  const result = close(events);
  assert.deepEqual(result.map(row => row.type), ['tool/result', 'step/end', 'turn/end']);
  assert.equal(result[0].data.message.toolCallId, 'pending');
  assert.equal(result[0].data.error.code, started ? 'TOOL_OUTCOME_UNKNOWN' : 'TOOL_NOT_STARTED');
  console.log(JSON.stringify({ case: started ? 'tool-in-flight' : 'tool-unstarted',
    receipt: result[0].data.error.code }));
}
