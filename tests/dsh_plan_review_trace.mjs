// Run the pinned plan plugin, real question service and Agent Loop with a scripted model.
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
    if (specifier === '@deepseek-ai/dsh-plan-mode') return { url: url('packages/plan/plan-mode/src/index.ts'), shortCircuit: true };
    if (specifier === '@deepseek-ai/dsh-user-questions') return { url: url('packages/interaction/user-questions/src/index.ts'), shortCircuit: true };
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
const { default: Tools, defineContentToolFixture } = await import('@deepseek-ai/dsh-tools');
const { default: Loop } = await import(url('packages/core/agent-loop/src/index.ts'));
const { MockAdapter, toolCallResponse, textResponse } =
  await import(url('packages/core/agent-loop/tests/mock-adapter.ts'));
const { default: Plan } = await import('@deepseek-ai/dsh-plan-mode');
const { default: Questions, UserQuestionError } = await import('@deepseek-ai/dsh-user-questions');

const guide = 'Fixture Plan Guidance.';
const first = '# First plan\n\nReview the owned fixture.';
const revised = '# Revised plan\n\nChange the owned fixture.';
const feedback = '保留现有审批边界。\n  Revise the workspace step.\n';
const message = value => createUserMessage({ content:[{type:'text', text:value}], source:{kind:'user'} });
const schema = r => r.tools?.map(t => t.name);
const modes = requests => requests.map(r => r.messages.some(
  m => m.role==='system' && m.content.some(c => c.type==='text' && c.text.includes(guide))));

async function run(id, steps, action, enabled=true, questionService=true) {
  const ctx = new Context();
  const scripted = new MockAdapter(steps);
  try {
    for (const service of [Llm, Sessions, Projections, Prompt, Tools, Agents]) await ctx.plugin(service);
    await ctx.plugin(Loop, {agents:[]});
    await ctx.plugin(Plan, {section:guide});
    if (questionService) await ctx.plugin(Questions);
    ctx.llm.registerAdapter(['mock'],scripted);
    ctx.tools.register(defineContentToolFixture({name:'write',description:'Owned fixture effect',
      parameters:{},execute:async () => [{type:'text',text:'Owned fixture effect'}]}));
    const agent = await ctx.agentLoop.create(SessionId(id),{provider:'mock',model:'mock'});
    const asked = [];
    if (action==='retry') ctx.on('agent/request-error', async ({agent:subject},next) => {
      if (subject!==agent) return next();
      assert.equal(ctx.planMode.set(agent,true),'queued');
      return {kind:'retry'};
    });
    if (action && action!=='retry') ctx.on('user-questions/request', async request => {
      const [question] = request.questions;
      const content = question.detail;
      assert.deepEqual(question.options.map(v => v.label), ['Approve','Keep planning']);
      asked.push(content);
      assert.equal(ctx.planMode.get(agent).active,true);
      if (action==='dismiss') throw new UserQuestionError('Fixture dismissal','ASK_CANCELLED');
      const returning = (action==='revise'||action==='feedback') && asked.length===1;
      const selected = returning ? 'Keep planning' : 'Approve';
      const custom = action==='feedback' && returning ? {custom:feedback} : {};
      return {answers:[{id:question.id,selected:[selected],...custom}]};
    });
    if (enabled) assert.equal(ctx.planMode.set(agent,true),'committed');
    const awaitIdle=()=>new Promise((resolve,reject) => {
      const timeout=setTimeout(() => {release(); reject(new Error('Idle deadline'))},6000);
      const release=ctx.on('agent/status', ({agent:subject,status}) => {
        if (subject===agent && status==='idle') {clearTimeout(timeout);release();resolve();}
      });
    });
    const idle=awaitIdle();
    agent.followup(message(id));
    await idle;
    if (action==='retry') {
      assert.deepEqual(ctx.planMode.get(agent),{active:false,pending:true});
      const next=awaitIdle();
      agent.followup(message('fresh request after retry'));
      await next;
    }
    const events=agent.session.snapshotEvents();
    const results=events.filter(e=>e.type==='tool/result').map(e=>({
      error:e.data.message.isError,
      text:e.data.message.content.map(c=>c.text).join('')
    }));
    const names=scripted.requests.map(schema);
    assert(names.every(n=>n.includes('exit_plan_mode')&&JSON.stringify(n)===JSON.stringify(names[0])));
    return {
      id, modes:modes(scripted.requests), asked, results,
      active:ctx.planMode.get(agent).active, outcome:events.findLast(e=>e.type==='turn/end').data.reason.kind,
    };
  } finally { await ctx.fiber.dispose(); }
}

const plan = (call,text) => toolCallResponse(call,'exit_plan_mode',{plan:text});
const final = textResponse('Owned fixture final');
const approved = await run('approved',[plan('one',first),final],'approve');
assert.deepEqual(approved.modes,[true,false]);
assert.deepEqual(approved.asked,[first]);
assert.equal(approved.results[0].error,false);
assert.equal(approved.active,false);
const returned = await run('returned',[plan('one',first),plan('two',revised),final],'revise');
assert.deepEqual(returned.modes,[true,true,false]);
assert.deepEqual(returned.asked,[first,revised]);
assert.equal(returned.results[0].error,true);
assert.equal(returned.results[1].error,false);
const dismissed = await run('dismissed',[plan('one',first),final],'dismiss');
assert.deepEqual(dismissed.modes,[true]);
assert.equal(dismissed.active,true);
assert.equal(dismissed.outcome,'completed');
assert.equal(dismissed.results[0].error,false);
const inactive = await run('inactive',[plan('one',first),final],null,false);
assert.deepEqual(inactive.modes,[false,false]);
assert.match(inactive.results[0].text,/only available in plan mode/);
const noOwner = await run('no-owner',[plan('one',first),final],null,true,false);
assert.deepEqual(noOwner.modes,[true,true]);
assert.match(noOwner.results[0].text,/no user-questions channel/);
const retry=await run('same-step',[[{type:'finish',reason:{kind:'error',
  failure:{message:'Owned transient failure',code:'SERVER',status:503}}}],final,final],'retry',false);
assert.deepEqual(retry.modes,[false,false,true]);
assert.equal(retry.active,true);
for (const result of [approved,returned,dismissed,inactive,noOwner,retry]) console.log(JSON.stringify(result));
if (process.argv.includes('--feedback')) {
  const withFeedback = await run('returned-with-feedback',[plan('one',first),plan('two',revised),final],'feedback');
  assert.deepEqual(withFeedback.modes,[true,true,false]);
  assert.deepEqual(withFeedback.asked,[first,revised]);
  assert.deepEqual(withFeedback.results[0],{
    error:true,text:'Error: The user chose to keep planning; their feedback: '+feedback,
  });
  console.log(JSON.stringify(withFeedback));
}
