// Run the fixed Goal Service, session projection and real registry with inert agents.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = resolve(process.argv[2]);
const source = pathToFileURL(resolve(root, 'packages/goal/goal/src/')).href + '/';
const rootURL = pathToFileURL(resolve(root, 'fixture.mjs')).href;
const { transformSync } = createRequire(rootURL)('esbuild');
registerHooks({
  resolve(specifier, context, next) {
    if (context.parentURL === import.meta.url && specifier.startsWith('@deepseek-ai/'))
      return next(specifier, { ...context, parentURL: rootURL });
    return next(specifier, context);
  },
  load(url, context, next) {
    if (url.startsWith(source) && url.endsWith('.ts')) {
      const file = fileURLToPath(url);
      const { code } = transformSync(readFileSync(file, 'utf8'),
        { loader: 'ts', format: 'esm', target: 'es2022', sourcefile: file });
      return { format: 'module', source: code, shortCircuit: true };
    }
    return next(url, context);
  },
});

const { Context } = await import('@deepseek-ai/cordis');
const { default: Agents } = await import('@deepseek-ai/dsh-agent');
const { createUserMessage } = await import('@deepseek-ai/dsh-llm');
const { default: Sessions, SessionId } = await import('@deepseek-ai/dsh-session');
const { default: Projections } = await import('@deepseek-ai/dsh-session-projection');
const { default: Goals } = await import(source + 'index.ts');
const scope = new Context();

function report(id, goal) {
  const { revision, objective, phase, maxGoalRounds, roundsStarted, activation, blockedReason } = goal;
  const view = { revision, objective, phase, maxGoalRounds, roundsStarted, activation, blockedReason };
  console.log(JSON.stringify({ id, accepted: true, view }));
}

try {
  for (const service of [Sessions, Projections, Agents, Goals]) await scope.plugin(service);
  async function register(session) {
    const agent = { id: session.id, session, ctx: scope, options: {}, status: 'idle', inbox: {
      nextTurn: [], nextStep: [],
    } };
    await scope.agents.register(agent);
    return agent;
  }
  const parent = await register(scope.sessions.create(SessionId('owned-goal')));
  const { goals } = scope;
  let goal = goals.create(parent, { objective: '\u3000\n 核对目标 A \u00a0' });
  report('create', goal);
  assert.throws(() => goals.create(parent, { objective: 'replacement' }), { code: 'GOAL_ALREADY_EXISTS' });
  const original = goal;
  goal = goals.edit(parent, goal, { objective: 'Retained historical objective', maxGoalRounds: 12 });
  assert.throws(() => goals.pause(parent, original), { code: 'GOAL_STALE_REVISION' });
  report('edit', goal);
  parent.session.append('turn/start', { turn: 1 });
  parent.session.append('user/message', createUserMessage({
    content: [{ type: 'text', text: 'fixture' }], source: { kind: 'user' },
  }), { surfaceOp: 'append' });
  parent.session.append('turn/end', { turn: 1, reason: { kind: 'completed' } });
  const child = await register(scope.sessions.fork(parent.session));
  const branch = goals.get(child);
  assert.equal(branch.id, goal.id);
  report('fork', branch);
  goal = goals.edit(parent, goal, { objective: 'Later source objective' });
  goal = goals.pause(parent, goal);
  report('pause', goal);
  goal = goals.resume(parent, goal);
  report('resume', goal);
  goal = goals.block(parent, goal, { code: 'fixture-required', message: '  待测试输入  ' });
  report('block', goal);
  goal = goals.complete(parent, goal);
  report('complete', goal);
  const tombstone = goals.clear(parent, goal);
  assert.equal(tombstone.id, goal.id);
  assert.equal(tombstone.revision, goal.revision + 1);
  assert.equal(goals.get(parent), undefined);
  console.log(JSON.stringify({ id: 'clear', accepted: true, view: null }));
} finally {
  await scope.fiber.dispose();
}
