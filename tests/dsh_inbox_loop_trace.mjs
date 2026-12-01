// Run the pinned Agent Loop, Tools and mock provider sources.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = resolve(process.argv[2]);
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

const fixtures = readFileSync(process.argv[3], 'utf8').trim().split('\n').map(line => JSON.parse(line));
const text = value => [{ type: 'text', text: value }];
const user = value => createUserMessage({ content: text(value), source: { kind: 'user' } });
const body = message => message?.content?.map(block => block.text ?? '').join('') ?? '';

for (const fixture of fixtures) {
  const ctx = new Context();
  try {
    await ctx.plugin(Llm);
    await ctx.plugin(Sessions);
    await ctx.plugin(Projections);
    await ctx.plugin(Prompt, { personaPrefix: 'fixture' });
    await ctx.plugin(Tools);
    await ctx.plugin(Agents);
    await ctx.plugin(Loop, { agents: [] });
    ctx.tools.register(defineTool({
      name: 'read', description: 'read fixture', parameters: {},
      output: { schema: { type: 'string' }, render: (_, value) => text(value) },
      async execute() { return 'fixture tool result'; },
    }));
    const timeline = [];
    let agent;
    const next = fixture.tool ? toolCallResponse('owned-read', 'read', {}) : textResponse('first reply');
    const adapter = new MockAdapter([() => {
      timeline.push('model:first');
      agent.inbox.append('next-step', user(fixture.step));
      agent.inbox.append('next-turn', user(fixture.turn));
      return next;
    }, () => { timeline.push('model:second'); return textResponse('second reply'); },
        () => { timeline.push('model:third'); return textResponse('third reply'); }]);
    ctx.llm.registerAdapter(['mock'], adapter);
    agent = await ctx.agentLoop.create(SessionId(fixture.id), { provider: 'mock', model: 'mock' });
    ctx.on('agent/inbox/claimed', ({ agent: from, message }) => {
      if (from === agent) timeline.push('claim:' + body(message));
    });
    ctx.on('session/event', (session, event) => {
      if (session !== agent.session) return;
      if (['turn/start', 'turn/end', 'step/start', 'step/end', 'tool/result'].includes(event.type))
        timeline.push(event.type);
      if (event.type === 'user/message') timeline.push('user:' + body(event.data));
    });
    agent.followup(user(fixture.root));
    await agent.whenIdle();
    const before = adapter.requests.length;
    assert.equal(before, 3);
    const latestUsers = adapter.requests.map(request => body(request.messages.findLast(m => m.role === 'user')));
    assert.deepEqual(latestUsers, [fixture.root, fixture.step, fixture.turn]);
    const toolBeforeSecond = adapter.requests[1].messages.some(message => message.role === 'tool');
    assert.equal(toolBeforeSecond, fixture.tool);
    console.log(JSON.stringify({ id: fixture.id, accepted: true, first: latestUsers[0], second: latestUsers[1],
      nextTurn: latestUsers[2], toolBeforeSecond, startsQueuedTurn: before === 3, timeline }));
  } finally { await ctx.fiber.dispose(); }
}
