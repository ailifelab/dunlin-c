// Fixed Goal tools over the real registry and open-turn source projection.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = resolve(process.argv[2]);
const url = name => pathToFileURL(resolve(root, name)).href;
const fixture = url('fixture.mjs');
const require = createRequire(fixture);
const { transformSync } = require('esbuild');
const fiber = readFileSync(fileURLToPath(url('vendor/cordis/src/fiber.ts')), 'utf8');
const declaration = fiber.match(/export const enum FiberState \{[^}]+\}/u)?.[0];
assert(declaration);
const cordis = 'data:text/javascript,' + encodeURIComponent(
  transformSync(declaration, { loader: 'ts', format: 'esm' }).code +
  '\nexport * from ' + JSON.stringify(pathToFileURL(require.resolve('@deepseek-ai/cordis')).href));
registerHooks({
  resolve(name, context, next) {
    const sources = {
      '@deepseek-ai/dsh-goal': 'packages/goal/goal/src/index.ts',
      '@deepseek-ai/dsh-tools': 'packages/core/tools/src/index.ts',
    };
    if (sources[name]) return { url: url(sources[name]), shortCircuit: true };
    if (name === '@deepseek-ai/cordis' && context.parentURL?.startsWith(url('packages/')))
      return { url: cordis, shortCircuit: true };
    if (context.parentURL === import.meta.url && name.startsWith('@deepseek-ai/'))
      return next(name, { ...context, parentURL: fixture });
    return next(name, context);
  },
  load(location, context, next) {
    if (location.endsWith('.ts') && location.startsWith(url('packages/'))) {
      const filename = fileURLToPath(location);
      const { code } = transformSync(readFileSync(filename, 'utf8'),
        { loader: 'ts', format: 'esm', target: 'es2022', sourcefile: filename });
      return { format: 'module', source: code, shortCircuit: true };
    }
    return next(location, context);
  },
});

const { Context } = await import('@deepseek-ai/cordis');
const { createUserMessage, ToolCallId } = await import('@deepseek-ai/dsh-llm');
const { default: Sessions, SessionId } = await import('@deepseek-ai/dsh-session');
const { default: Projections } = await import('@deepseek-ai/dsh-session-projection');
const { default: Prompt } = await import('@deepseek-ai/dsh-system-prompt');
const { default: Agents } = await import('@deepseek-ai/dsh-agent');
const { default: Tools } = await import('@deepseek-ai/dsh-tools');
const { default: Goals } = await import('@deepseek-ai/dsh-goal');
const { turnBoundaryProjectionDefinition } = await import(url('packages/core/agent-loop/src/index.ts'));
const toolGoal = await import(url('packages/goal/tool-goal/src/index.ts'));
const ctx = new Context();

function agent(id) {
  const session = ctx.sessions.create(SessionId(id));
  return { id: session.id, session, ctx, options: {}, status: 'running', inbox: { nextStep: [], nextTurn: [] } };
}

async function invoke(subject, id, name, args, source='user') {
  const session = subject.session;
  const turn = session.snapshotEvents().filter(event => event.type === 'turn/start').length + 1;
  session.append('turn/start', { turn });
  session.append('user/message', createUserMessage({
    content: [{ type:'text', text:'Owned fixture input' }], source:{kind:source},
  }), {surfaceOp:'append'});
  const result = await ctx.agents.withInitiator(subject, () => ctx.tools.execute({
    signal: new AbortController().signal, callId: ToolCallId(id), name, arguments: args, agent: subject,
  }));
  session.append('turn/end', { turn, reason:{kind:'completed'} });
  console.log(JSON.stringify({id,accepted:!result.isError}));
  return result;
}

try {
  for (const service of [Sessions,Projections,Prompt,Agents,Tools]) await ctx.plugin(service);
  ctx.sessionProjections.register(turnBoundaryProjectionDefinition);
  await ctx.plugin(Goals);
  await ctx.plugin(toolGoal);
  const owner = agent('owned');
  await ctx.agents.register(owner);
  const start = await invoke(owner,'create','create_goal',{objective:'  本轮目标  ',max_goal_rounds:8});
  assert.equal(start.value?.goal?.objective,'本轮目标');
  const goal = () => ctx.goals.get(owner);
  const update = (action,g,extra={}) => ({action,goal_id:g.id,revision:g.revision,...extra});
  const first = goal();
  await invoke(owner,'edit','update_goal',update('edit',first,{objective:'明确目标'}));
  assert.equal(goal().objective,'明确目标');
  const stale = await invoke(owner,'stale','update_goal',update('complete',first));
  assert.equal(stale.error?.info?.code,'GOAL_STALE_REVISION');
  await invoke(owner,'pause','update_goal',update('pause',goal()));
  assert.equal(goal().phase,'paused');
  const cannotResume = await invoke(owner,'paused-model-resume','update_goal',update('resume',goal()));
  assert(cannotResume.isError);
  ctx.goals.resume(owner,goal());
  await invoke(owner,'blocked','update_goal',update('blocked',goal(),{blocked_reason:'需要输入'}));
  assert.deepEqual(goal().blockedReason,{code:'model-reported',message:'需要输入'});
  await invoke(owner,'resume','update_goal',update('resume',goal()));
  await invoke(owner,'complete','update_goal',update('complete',goal()));
  assert.equal(goal().phase,'complete');

  const nonhuman = agent('nonhuman');
  await ctx.agents.register(nonhuman);
  const scheduled = await invoke(nonhuman,'scheduled','create_goal',{objective:'spoof'},'schedule');
  assert.equal(scheduled.error?.info?.code,'GOAL_TOOL_AUTHORITY_REQUIRED');
  const child = agent('child');
  ctx.agents.enter(child,owner);
  await ctx.agents.announce(child,'startup');
  const rejected = await invoke(child,'child','create_goal',{objective:'spoof'});
  assert.equal(rejected.error?.info?.code,'GOAL_TOOL_AUTHORITY_REQUIRED');
} finally {
  await ctx.fiber.dispose();
}
