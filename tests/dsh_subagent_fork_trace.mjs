// Run the pinned in-process fork provider over real DSH loop and JSONL persistence.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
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
    if (specifier === '@deepseek-ai/dsh-subagent') return { url: url('packages/subagent/subagent/src/index.ts'), shortCircuit: true };
    if (specifier === '@deepseek-ai/dsh-session-query') return { url: url('packages/session-query/session-query/src/index.ts'), shortCircuit: true };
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
        loader: 'ts', format: 'esm', target: 'es2022', sourcefile: filename,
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

const Subagent = await import('@deepseek-ai/dsh-subagent');
const Persistence = await import('@deepseek-ai/dsh-session-persistence-jsonl');
const Fork = await import(url('packages/subagent/subagent-fork-in-process/src/index.ts'));
const { mountWorkingDirectoryFixture } =
  await import(url('packages/subagent/subagent/tests/working-directory-fixture.ts'));
const { TestSessionQuery } = await import(url('packages/subagent/subagent/tests/test-session-query.ts'));

const text = value => [{ type: 'text', text: value }];
const user = value => createUserMessage({ content: text(value), source: { kind: 'user' } });
const body = message => message?.content?.map(block => block.text ?? '').join('') ?? '';
const users = request => request.messages
  .filter(message => message.role === 'user')
  .map(body)
  .filter(content => !content.startsWith('Current runtime context. This snapshot supersedes earlier runtime-context snapshots.'));
async function until(test) {
  const deadline = Date.now() + 5000;
  while (!test()) {
    assert(Date.now() < deadline, 'expected runtime boundary was not observed');
    await delay(10);
  }
}

async function mount(id) {
  const ctx = new Context();
  try {
    await ctx.plugin(Llm);
    await ctx.plugin(Sessions);
    await ctx.plugin(Projections);
    await ctx.plugin(Prompt, { personaPrefix: 'fixture' });
    await ctx.plugin(Tools);
    await ctx.plugin(Agents);
    await ctx.plugin(Persistence, { root: resolve(process.argv[3], id) });
    await ctx.plugin(Loop, { agents: [] });
    await ctx.plugin(TestSessionQuery);
    await mountWorkingDirectoryFixture(ctx);
    await ctx.plugin(Subagent.default);
    await ctx.plugin(Fork, { providerName: 'fork' });
    return ctx;
  } catch (error) {
    await ctx.fiber.dispose();
    throw error;
  }
}

async function interrupt() {
  const owner = process.argv.includes('--owner-interrupt');
  const id = owner ? 'owner-live-target' : 'live-target';
  const ctx = await mount(id);
  try {
    const adapter = new MockAdapter(['hang', 'hang']);
    ctx.llm.registerAdapter(['mock'], adapter);
    const route = { provider: 'mock', model: 'mock' };
    const parent = await ctx.agentLoop.create(SessionId('parent'), route);
    const unrelated = await ctx.agentLoop.create(SessionId('unrelated'), route);
    const signal = new AbortController().signal;
    const spawn = (owner, prompt) => ctx.subagents.startActivation({
      provider: 'fork', label: 'fork', delivery: 'caller', signal,
      request: { parent: owner, prompt: text(prompt) },
    });
    const target = await spawn(parent, 'held target');
    await until(() => adapter.requests.length === 1);
    const targetAgent = ctx.agents.get(target.childId);
    assert(targetAgent);
    const grandchild = await spawn(targetAgent, 'held grandchild');
    await until(() => adapter.requests.length === 2);
    assert.throws(() => ctx.subagents.interrupt(target.childId, { kind: 'ancestor', agent: unrelated }),
      /not a live descendant/);
    assert.throws(() => ctx.subagents.interrupt(parent.id, { kind: 'ancestor', agent: parent }),
      /cannot interrupt itself/);
    const [targetRequest, grandchildRequest] = adapter.requests;
    if (owner) {
      assert.throws(() => ctx.subagents.interrupt(target.childId,
        { kind: 'user', parentSessionId: unrelated.id }), /another parent session/);
      ctx.subagents.interrupt(target.childId, { kind: 'user', parentSessionId: parent.id });
    } else {
      ctx.subagents.interrupt(target.childId, { kind: 'ancestor', agent: parent });
    }
    await until(() => targetRequest.signal.aborted);
    assert(!grandchildRequest.signal.aborted && ctx.agents.get(grandchild.childId));
    console.log(JSON.stringify({ id, accepted: true, targetStopped: true, grandchildUnaffected: true }));
    ctx.subagents.interrupt(grandchild.childId, { kind: 'ancestor', agent: parent });
    await until(() => grandchildRequest.signal.aborted);
    await grandchild.dispose();
    await target.dispose();
  } finally { await ctx.fiber.dispose(); }
}

async function directMail() {
  const id = 'direct-child';
  const ctx = await mount(id);
  const entered = Promise.withResolvers();
  const release = Promise.withResolvers();
  class GatedAdapter extends MockAdapter {
    first = true;
    async * stream(request) {
      if (this.first) {
        this.first = false;
        entered.resolve();
        await release.promise;
      }
      yield* super.stream(request);
    }
  }
  try {
    const adapter = new GatedAdapter([textResponse('initial reply'), textResponse('live reply'),
      textResponse('cold reply'), textResponse('parent received result')]);
    ctx.llm.registerAdapter(['mock'], adapter);
    const route = { provider: 'mock', model: 'mock' };
    const parent = await ctx.agentLoop.create(SessionId('parent'), route);
    const stranger = await ctx.agentLoop.create(SessionId('stranger'), route);
    const signal = new AbortController().signal;
    const start = await ctx.subagents.startActivation({
      provider: 'fork', label: 'fork', delivery: 'caller', signal,
      request: { parent, prompt: text('child history') },
    });
    await entered.promise;
    const child = ctx.agents.get(start.childId);
    assert(child);
    await assert.rejects(ctx.subagents.sendMessage(stranger, start.childId, text('must not get in'), { signal }));
    await ctx.subagents.sendMessage(parent, start.childId, text('live message'), { signal });
    release.resolve();
    await start.result;
    const events = child.session.snapshotEvents();
    const liveInput = events.findIndex(event => event.type === 'user/message' && body(event.data).includes('live message'));
    assert(liveInput > 0);
    assert.equal(events.slice(0, liveInput).filter(event => event.type === 'turn/end').length, 0);
    await start.dispose();
    await until(() => !ctx.agents.get(start.childId));
    await ctx.subagents.sendMessage(parent, start.childId, text('cold message'), { signal });
    await until(() => adapter.requests.length >= 3 && !ctx.agents.get(start.childId));
    await parent.whenIdle();
    const cold = users(adapter.requests[2]);
    assert.equal(cold[0], 'child history');
    assert(cold.some(text => text.includes('live message')));
    assert(cold.at(-1).includes('cold message'));
    assert(!cold.some(text => text.includes('must not get in')));
    if (process.argv.includes('--automatic-settlement')) {
      assert.equal(adapter.requests.length, 4);
      const report=users(adapter.requests[3]).at(-1);
      assert(report.includes('cold reply'));
      console.log(JSON.stringify({ id:'child-settlement',accepted:true,parentReceived:true,answerIncluded:true }));
    } else {
      console.log(JSON.stringify({ id, accepted: true, activeNextStep: true, coldSameHistory: true }));
    }
    console.error(JSON.stringify({ id, originalColdUsers: cold,
      automaticallyReportedToParent: adapter.requests.length > 3 }));
  } finally {
    release.resolve();
    await ctx.fiber.dispose();
  }
}

async function childUplink() {
  const id = 'child-uplink';
  const ctx = await mount(id);
  const parentEntered = Promise.withResolvers();
  const childEntered = Promise.withResolvers();
  const parentRelease = Promise.withResolvers();
  const childRelease = Promise.withResolvers();
  class GatedAdapter extends MockAdapter {
    count = 0;
    async * stream(request) {
      switch (this.count++) {
        case 0: parentEntered.resolve(); await parentRelease.promise; break;
        case 1: childEntered.resolve(); await childRelease.promise; break;
      }
      yield* super.stream(request);
    }
  }
  try {
    const adapter = new GatedAdapter([textResponse('child done'), textResponse('parent step'), textResponse('parent done')]);
    ctx.llm.registerAdapter(['mock'], adapter);
    const route = { provider: 'mock', model: 'mock' };
    const parent = await ctx.agentLoop.create(SessionId('parent'), route);
    parent.followup(user('parent work'));
    await parentEntered.promise;
    const signal = new AbortController().signal;
    const child = await ctx.subagents.startActivation({
      provider: 'fork', label: 'fork', delivery: 'caller', signal,
      request: { parent, prompt: text('child work') },
    });
    await childEntered.promise;
    const childAgent = ctx.agents.get(child.childId);
    assert(childAgent);
    const messageId = await ctx.subagents.sendMessage(childAgent, parent.id, text('child uplink'), { signal });
    assert(messageId);
    childRelease.resolve();
    await child.result;
    await child.dispose();
    parentRelease.resolve();
    await parent.whenIdle();
    assert.equal(adapter.requests.length, 3);
    assert(users(adapter.requests[2]).at(-1).includes('child uplink'));
    const events = parent.session.snapshotEvents();
    const index = events.findIndex(event => event.type === 'user/message' && body(event.data).includes('child uplink'));
    assert(index > 0 && events.slice(0, index).every(event => event.type !== 'turn/end'));
    console.log(JSON.stringify({ id, accepted: true, activeParentReceives: true }));
  } finally {
    childRelease.resolve();
    parentRelease.resolve();
    await ctx.fiber.dispose();
  }
}

if (process.argv.includes('--child-uplink')) {
  await childUplink();
} else if (process.argv.includes('--direct-mail') || process.argv.includes('--automatic-settlement')) {
  await directMail();
} else if (process.argv.includes('--interrupt') || process.argv.includes('--owner-interrupt')) {
  await interrupt();
} else for (const priorTurn of [false, true]) {
  const id = priorTurn ? 'later' : 'first';
  const ctx = await mount(id);
  try {
    ctx.tools.register(defineTool({
      name: 'observe', description: 'return an owned fixture observation', parameters: {},
      output: { schema: { type: 'string' }, render: (_, value) => text(value) },
      async execute() { return 'recorded observation'; },
    }));
    const script = priorTurn
      ? [toolCallResponse('prior-observation', 'observe', {}), textResponse('completed parent reply')]
      : [];
    const offset = script.length;
    script.push('hang', textResponse('child reply'), textResponse('new parent reply'),
      textResponse('resumed child reply'), textResponse('parent received child result'));
    const adapter = new MockAdapter(script);
    ctx.llm.registerAdapter(['mock'], adapter);
    const parent = await ctx.agentLoop.create(SessionId('parent'), { provider: 'mock', model: 'mock' });
    if (priorTurn) {
      parent.followup(user('write'));
      await parent.whenIdle();
    }
    const prefix = parent.session.snapshotEvents();
    parent.followup(user('active parent only'));
    await until(() => adapter.requests.length === offset + 1);
    const signal = new AbortController().signal;
    const child = await ctx.subagents.startActivation({
      provider: 'fork', label: 'fork', delivery: 'caller', signal,
      request: { parent, prompt: text('forked child prompt') },
    });
    const childAgent = ctx.agents.get(child.childId);
    assert(childAgent);
    assert.equal(childAgent.session.inheritedEventCount, prefix.length);
    assert.deepEqual(childAgent.session.snapshotEvents().slice(0, prefix.length), prefix);
    assert.equal((await child.result).stopReason, 'completed');
    await child.dispose();
    await until(() => !ctx.agents.get(child.childId));
    parent.cancel({ kind: 'user' });
    await parent.whenIdle();
    parent.followup(user('new parent only'));
    await parent.whenIdle();
    await ctx.subagents.sendMessage(parent, child.childId, text('child cold followup'), { signal, target: 'next-turn' });
    await until(() => adapter.requests.length >= offset + 4 && !ctx.agents.get(child.childId));
    await parent.whenIdle();
    const initial = adapter.requests[offset + 1];
    const cold = adapter.requests[offset + 3];
    const expected = priorTurn ? ['write', 'forked child prompt'] : ['forked child prompt'];
    assert.deepEqual(users(initial), expected);
    const coldUsers = users(cold);
    assert.deepEqual(coldUsers.slice(0, -1), expected);
    assert(coldUsers.at(-1).includes('child cold followup'));
    const toolBeforeFork = initial.messages.some(message => message.role === 'tool');
    assert.equal(toolBeforeFork, priorTurn);
    console.log(JSON.stringify({ id, accepted: true, users: users(initial), toolBeforeFork,
      cold: [...coldUsers.slice(0, -1), 'child cold followup'] }));
    console.error(JSON.stringify({ id, originalColdUsers: users(cold),
      automaticallyReportedToParent: adapter.requests.length > offset + 4 }));
  } finally { await ctx.fiber.dispose(); }
}
