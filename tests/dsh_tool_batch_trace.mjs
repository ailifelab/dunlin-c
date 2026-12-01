// Run the pinned original Agent Loop scheduler. Its host injects controllable
// bodies and observes the original ordered Session append calls.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

const root = resolve(process.argv[2]);
const require = createRequire(resolve(root, 'fixture.mjs'));
const { TOOL_RUNTIME_SCHEDULER, TOOL_ABORTED_BEFORE_DISPATCH } =
  await import(pathToFileURL(require.resolve('@deepseek-ai/dsh-tools')));
const { executeToolCalls } = await import(pathToFileURL(resolve(root, 'tool-calls.ts')));
const fixtures = readFileSync(process.argv[3], 'utf8').trim().split('\n').map(line => JSON.parse(line));

function gate() {
  let release;
  const wait = new Promise(resolve => { release = resolve; });
  return { wait, release };
}

for (const f of fixtures) {
  assert(['rolling', 'cancel'].includes(f.id));
  const stop = new AbortController();
  const third = gate();
  const barrier = gate();
  const started = [], finished = [], committed = [], skipped = [];
  let active = 0, peak = 0, sequence = 0;
  const session = {
    append(type, data) {
      if (type === 'tool/result') {
        const outcomes = data.error?.code === TOOL_ABORTED_BEFORE_DISPATCH ? skipped : committed;
        outcomes.push(Number(data.message.toolCallId));
      }
      return { seq: sequence++ };
    },
  };
  const tools = {
    executionMode(exec) {
      if (f.id === 'rolling' && Number(exec.callId) === 3 && started.includes(2)) {
        barrier.release();
        return { kind: 'exclusive' };
      }
      return { kind: 'parallel' };
    },
    [TOOL_RUNTIME_SCHEDULER]: {
      async prepare(exec) { return { kind: 'dispatch', exec }; },
      async dispatch(exec) {
        const index = Number(exec.callId);
        if (f.id === 'rolling') {
          if (index === 2) assert.deepEqual(finished, [1]);
          if (index === 3) assert.deepEqual(committed, [0, 1, 2]);
          if (index === 4) assert.deepEqual(committed, [0, 1, 2, 3]);
        }
        started.push(index);
        peak = Math.max(peak, ++active);
        if (f.id === 'rolling' && index === 0) {
          await third.wait;
          await barrier.wait;
        }
        if (f.id === 'cancel' && index === 0) await third.wait;
        if (f.id === 'cancel' && index === 1) {
          stop.abort();
          third.release();
        }
        finished.push(index);
        if (f.id === 'rolling' && index === 2) third.release();
        --active;
        return { kind: 'post-result', result: { isError: false, content: [{ type: 'text', text: String(index) }] } };
      },
      async finalize(_, result) { return result; },
    },
  };
  const ctx = {
    agents: { requireInitiator: () => ({ session }) },
    agentLoop: { config: { maxParallelToolCalls: { get: () => f.capacity } } },
    tools,
  };
  const calls = Array.from({ length: f.count }, (_, index) => ({
    type: 'tool-call', id: String(index), name: 'fixture', arguments: '{}',
  }));
  await executeToolCalls(ctx, 1, 1, calls, stop.signal, () => {});
  assert.equal(active, 0);
  assert.equal(started.length, f.id === 'rolling' ? 5 : 2);
  assert.deepEqual(skipped, f.id === 'rolling' ? [] : [2, 3, 4]);
  console.log(JSON.stringify({ id: f.id, accepted: true, peak, started: started.length, finished, committed }));
}
