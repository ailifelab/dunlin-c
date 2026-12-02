// Execute the pinned, unmodified Tools and Agent Loop sources. The only model
// is the original scripted MockAdapter, with no network or external effects.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = resolve(process.argv[2]);
const fixtures = new Map(readFileSync(process.argv[3], 'utf8').trim().split('\n')
  .map(line => { const fixture = JSON.parse(line); return [fixture.id, fixture.calls]; }));
const url = name => pathToFileURL(resolve(root, name)).href;
const parentURL = url('fixture.mjs');
const require = createRequire(parentURL);
const { transformSync } = require('esbuild');
const toolsSource = url('packages/core/tools/src/index.ts');
// The published Cordis build inlines its const enum. Expose the declaration
// from the pinned source when transpiling Agent Loop as individual modules.
const fiber = readFileSync(fileURLToPath(url('vendor/cordis/src/fiber.ts')), 'utf8');
const declaration = fiber.match(/export const enum FiberState \{[^}]+\}/u)?.[0];
assert(declaration);
const cordisEntry = pathToFileURL(require.resolve('@deepseek-ai/cordis')).href;
const cordis = 'data:text/javascript,' + encodeURIComponent(
  transformSync(declaration, { loader: 'ts', format: 'esm' }).code + '\n' +
  `export * from ${JSON.stringify(cordisEntry)};\n`);
registerHooks({
  resolve(specifier, context, next) {
    if (specifier === '@deepseek-ai/dsh-tools') return { url: toolsSource, shortCircuit: true };
    if (specifier === '@deepseek-ai/cordis' && context.parentURL?.startsWith(url('packages/')))
      return { url: cordis, shortCircuit: true };
    if (context.parentURL === import.meta.url && specifier.startsWith('@deepseek-ai/'))
      return next(specifier, { ...context, parentURL });
    return next(specifier, context);
  },
  load(location, context, next) {
    if (location.endsWith('.ts') && location.startsWith(url('packages/'))) {
      const filename = fileURLToPath(location);
      const { code } = transformSync(readFileSync(filename, 'utf8'), {
        loader: 'ts', format: 'esm', sourcefile: filename,
      });
      return { format: 'module', source: code, shortCircuit: true };
    }
    return next(location, context);
  },
});

const { Context } = await import('@deepseek-ai/cordis');
const { default: Llm, createUserMessage } = await import('@deepseek-ai/dsh-llm');
const { default: Sessions, SessionId } = await import('@deepseek-ai/dsh-session');
const { default: Projections } = await import('@deepseek-ai/dsh-session-projection');
const { default: Prompt } = await import('@deepseek-ai/dsh-system-prompt');
const { default: Agents } = await import('@deepseek-ai/dsh-agent');
const { default: Tools, defineTool } = await import('@deepseek-ai/dsh-tools');
const { default: Loop } = await import(url('packages/core/agent-loop/src/index.ts'));
const { MockAdapter, toolCallResponse, textResponse } =
  await import(url('packages/core/agent-loop/tests/mock-adapter.ts'));

const text = value => [{ type: 'text', text: value }];
const content = message => message.content.map(block => block.text).join('');
function batchResponse(calls) {
  const blocks = calls.flatMap(([id, name, args], index) =>
    toolCallResponse(id, name, args).slice(0, -2).map(chunk => ({ ...chunk, index })));
  return [...blocks, { type: 'usage', usage: { inputTokens: 10, outputTokens: 5 } },
    { type: 'finish', reason: { kind: 'tool-calls' } }];
}

async function run(name, calls, setup, responses) {
  const ctx = new Context();
  try {
    await ctx.plugin(Llm);
    await ctx.plugin(Sessions);
    await ctx.plugin(Projections);
    await ctx.plugin(Prompt, { personaPrefix: 'fixture' });
    await ctx.plugin(Tools);
    await ctx.plugin(Agents);
    await ctx.plugin(Loop, { agents: [] });
    const adapter = new MockAdapter(responses ?? [batchResponse(calls), textResponse('observed 7')]);
    ctx.llm.registerAdapter(['mock'], adapter);
    const state = setup(ctx);
    const agent = await ctx.agentLoop.create(SessionId(name), { provider: 'mock', model: 'mock' });
    const idle = new Promise(resolve => {
      const dispose = ctx.on('agent/status', ({ agent: subject, status }) => {
        if (subject === agent && status === 'idle') { dispose(); resolve(); }
      });
    });
    agent.followup(createUserMessage({ content: text(name), source: { kind: 'user' } }));
    await idle;
    assert.equal(adapter.requests.length, 2);
    return state(adapter.requests[1].messages, agent.session.snapshotEvents());
  } finally {
    await ctx.fiber.dispose();
  }
}

const projection = await run('result-pipeline', fixtures.get('projection'), ctx => {
  const stages = [];
  ctx.tools.register(defineTool({
    name: 'put', description: 'fixture tool', parameters: { value: { type: 'number' } },
    output: { schema: { type: 'string' }, render: (_, output) => text(output) },
    async execute() { return '7'; },
    projectContent(_, result) { assert.equal(content(result), '7'); stages.push('project'); return text('projected'); },
    finalizeContent(_, result) {
      assert.equal(content(result), 'post-processed'); stages.push('finalize'); return text('frozen');
    },
  }));
  ctx.on('tools/post-execute', async (_, result, next) => {
    await next();
    assert.equal(content(result), 'projected');
    stages.push('post');
    return { kind: 'accept', content: text('post-processed') };
  });
  ctx.on('tools/result', (_, result) => {
    assert(Object.isFrozen(result) && Object.isFrozen(result.content));
    assert.equal(content(result), 'frozen');
    stages.push('observe');
  });
  return (messages, events) => {
    const paired = events.find(event => event.type === 'tool/result').data.message;
    const fromRequest = messages.find(message => message.role === 'tool');
    assert(fromRequest, JSON.stringify(messages.map(({ role, source }) => ({ role, source }))));
    assert.equal(content(fromRequest), content(paired));
    return { id: 'projection', accepted: true, stages, result: content(paired) };
  };
});

const batch = await run('batch-context', fixtures.get('batch'), ctx => {
  for (const [name, output] of [['get', '0'], ['put', '7']]) {
    ctx.tools.register(defineTool({
      name, description: 'fixture tool', parameters: name === 'put' ? { value: { type: 'number' } } : {},
      output: { schema: { type: 'string' }, render: (_, value) => text(value) },
      async execute() { return output; },
    }));
  }
  ctx.on('tools/post-execute', async (execution, _, next) => {
    await next();
    const additions = execution.name === 'get' ? ['first', 'second'] : ['third'];
    return { kind: 'accept', additionalContexts: additions.map(value =>
      createUserMessage({ content: text(value), source: { kind: 'fixture' } })) };
  });
  return messages => {
    const source = messages.filter(message => message.role === 'tool' ||
      (message.role === 'user' && message.source?.kind === 'fixture'));
    return { id: 'batch', accepted: true, request: source.map(message =>
      message.role === 'user' ? 'context:' + content(message) : 'tool:' + message.toolCallId) };
  };
});

console.log(JSON.stringify(projection));
console.log(JSON.stringify(batch));

if (fixtures.has('validation')) {
  const validation = await run('validation-batch', fixtures.get('validation'), ctx => {
    const executions = [];
    ctx.tools.register(defineTool({
      name: 'read_file', description: 'fixture validation tool',
      parameters: { path: { type: 'string', required: true } },
      output: { schema: { type: 'string' }, render: (_, result) => text(result) },
      async execute({ path }) {
        assert.equal(path, 'owned.txt');
        executions.push(path);
        return 'owned content';
      },
    }));
    return (messages, events) => {
      const receipts = events.filter(event => event.type === 'tool/result').map(({ data }) => ({
        call: data.message.toolCallId, error: data.error?.code ?? null,
      }));
      const nextRequest = messages.filter(message => message.role === 'tool').map(message => message.toolCallId);
      assert.deepEqual(executions, ['owned.txt']);
      assert.deepEqual(receipts, [
        { call: 'invalid-first', error: 'INVALID_ARGS' },
        { call: 'invalid-second', error: 'INVALID_ARGS' },
        { call: 'valid-third', error: null },
      ]);
      assert.deepEqual(nextRequest, receipts.map(result => result.call));
      return { id: 'validation', executions, receipts, nextRequest };
    };
  });
  console.log(JSON.stringify(validation));
}

if (fixtures.has('output-limit')) {
  const partial = 'Fixture report draft.';
  const proposal = toolCallResponse('capped-write', 'write_file',
    { path: 'must-not-exist.txt', text: 'owned fixture', expected_sha256: 'new' }, partial);
  proposal[proposal.length - 1] = { type: 'finish', reason: { kind: 'max-tokens' } };
  const cap = await run('Read the fixture and give a complete report.', null, ctx => {
    const executions = [];
    for (const [name, parameters] of [
      ['read_file', { path: { type: 'string' } }],
      ['write_file', { path: { type: 'string' }, text: { type: 'string' }, expected_sha256: { type: 'string' } }],
    ]) {
      ctx.tools.register(defineTool({
        name, description: 'owned output limit fixture', parameters,
        output: { schema: { type: 'string' }, render: (_, result) => text(result) },
        async execute() { executions.push(name); return 'DIRECT_READ_EVIDENCE'; },
      }));
    }
    return (messages, events) => {
      assert.deepEqual(executions, ['read_file']);
      const dispositions = events.filter(event => event.type === 'turn/end').map(event => event.data.reason.kind);
      assert.deepEqual(dispositions, ['max-tokens']);
      assert.equal(events.filter(event => event.type === 'tool/call').length, 1);
      const settled = messages.filter(message => message.role === 'tool').map(message => message.toolCallId);
      assert.deepEqual(settled, ['toolu_read_fixture']);
      assert.deepEqual(events.filter(event => event.type === 'tool/result').map(event => event.data.message.toolCallId),
        settled);
      const assistant = events.filter(event => event.type === 'assistant/message').at(-1).data.message.content;
      assert(!assistant.some(block => block.type === 'tool-call'));
      assert(assistant.some(block => block.type === 'text' && block.text === partial));
      return { id: 'settled-read-output-limit', finish: 'model_output', requests: 2, settled,
        dispatched: executions, cappedToolCommitted: false, partialTextCommitted: true };
    };
  }, [toolCallResponse('toolu_read_fixture', 'read_file', { path: 'evidence.txt' }), proposal]);
  console.log(JSON.stringify(cap));
}
