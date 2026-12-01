// Run the pinned DSH estimator and original pre-step handler on the C replay.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import { pathToFileURL } from 'node:url';

const [estimatePath, compactionPath, fixedPath, baselinePath, softPath, measuredPath] = process.argv.slice(2);
const { estimateMessage, estimateToolsTokens } = await import(pathToFileURL(estimatePath));
const read = path => JSON.parse(readFileSync(path, 'utf8'));
const fixed = read(fixedPath);
const price = request => {
  const messages = request.messages.map(message => {
    const blocks = [];
    if (typeof message.content === 'string' && (message.role !== 'system' || message.content.length))
      blocks.push({ type: 'text', text: message.content });
    if (typeof message.reasoning_content === 'string')
      blocks.push({ type: 'reasoning', text: message.reasoning_content });
    for (const { function: call } of message.tool_calls ?? [])
      blocks.push({ type: 'tool-call', name: call.name,
        arguments: typeof call.arguments === 'string' ? call.arguments : JSON.stringify(call.arguments) });
    return { role: message.role, content: blocks };
  });
  return [messages.reduce((n, message) => n + estimateMessage(message), 0),
    estimateToolsTokens({ tools: request.tools })];
};
const prices = fixed.requests.map(price);
console.log(JSON.stringify({ prices, total: prices.map(r => r[0] + r[1]) }));
if (baselinePath === undefined) process.exit();

const baseline = read(baselinePath);
const soft = read(softPath);
assert.equal(baseline.requests.length, 6);
assert.equal(fixed.requests.length, 7);
assert.deepEqual(fixed.requests.slice(0, 6), baseline.requests);
assert.deepEqual(soft.requests, fixed.requests);
assert.equal(soft.requests.at(-1).messages.filter(row => row.role === 'tool').length, 6);
const observed = readFileSync(measuredPath, 'utf8').trim().split('\n').map(row => row.split(' ').map(Number));
assert.deepEqual(observed, prices);

// The actual upstream handler body. Inject only its Cordis registration and
// the failed compactIfNeeded operation; no upstream tokenizer or loop rewrite.
const upstream = readFileSync(compactionPath, 'utf8');
const begin = upstream.indexOf("ctx.on('agent/pre-step', async (");
const end = upstream.indexOf("ctx.on('agent/status'", begin);
assert(begin >= 0 && end > begin);
const code = stripTypeScriptTypes(upstream.slice(begin, end), { mode: 'strip' });
let handler;
const ctx = { on(name, callback) { assert.equal(name, 'agent/pre-step'); handler = callback; },
  logger: { warn(message) { assert.match(message, /continuing the turn/); } } };
class TargetPressureConfigError extends Error {}
const receiver = { warnedPressureConfigTargets: new Set(),
  async compactIfNeeded(agent, trigger) {
    assert.equal(trigger, 'pressure');
    assert.equal(agent.request.messages.filter(row => row.role === 'tool').length, 6);
    throw new Error('no useful safe reduction');
  } };
new Function('ctx', 'logResult', 'TargetPressureConfigError', code)
  .call(receiver, ctx, () => assert.fail('failed compaction must not be logged as success'), TargetPressureConfigError);
let continued = 0;
await handler({ agent: { request: soft.requests.at(-1) }, signal: new AbortController().signal },
  async () => { continued++; });
assert.equal(continued, 1);
console.log('PASS pinned DSH pricing matches C on all seven identical requests; DSH pre-step and fixed C both continue after failed proactive compaction.');
