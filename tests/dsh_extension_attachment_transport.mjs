// Run the real pinned worker and store with an owned dependency-free tool.
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {randomBytes, createHash} from 'node:crypto';
import {mkdir, writeFile} from 'node:fs/promises';
import path from 'node:path';
import readline from 'node:readline';
import {crc32, deflateSync} from 'node:zlib';

const [worker, compat, toolchain, work] = process.argv.slice(2).map(p => path.resolve(p));
const root = path.join(work, 'plugin');
const home = path.join(work, 'home');
await mkdir(root, {recursive: true, mode: 0o700});
await mkdir(home, {recursive: true, mode: 0o700});
function chunk(type, bytes) {
  const tag = Buffer.from(type);
  const data = Buffer.alloc(12 + bytes.length);
  data.writeUInt32BE(bytes.length);
  tag.copy(data, 4);
  bytes.copy(data, 8);
  data.writeUInt32BE(crc32(Buffer.concat([tag, bytes])), data.length - 4);
  return data;
}
const header = Buffer.from('00000001000000010806000000', 'hex');
const png = Buffer.concat([Buffer.from('89504e470d0a1a0a','hex'), chunk('IHDR', header),
  chunk('IDAT', deflateSync(Buffer.from([0,13,17,31,255]))), chunk('IEND', Buffer.alloc(0))]);
await writeFile(path.join(root, 'owned.ts'), `
import {defineTool} from '@deepseek-ai/dsh-tools';
import {createUserMessage} from '@deepseek-ai/dsh-llm';
import {unlink,writeFile} from 'node:fs/promises';
export const inject=['tools','attachments'];
export function apply(ctx) {
  let previous;
  ctx.on('tools/post-execute', async (execution, result, next)=>{
    const decision=await next();
    if(execution.arguments.mode==='post'){
      return {kind:'accept',additionalContexts:[createUserMessage({
        content:[{type:'file',attachment:result.value[0]}],source:{kind:'fixture'}
      })]};
    }
    if(execution.arguments.mode.startsWith('post-block')){
      return {kind:'block',feedback:[{type:'text',text:'owned blocked'}],additionalContexts:[createUserMessage({
        content:[{type:'file',attachment:result.value[0]}],source:{kind:'fixture'}
      })]};
    }
    return decision;
  });
  ctx.tools.register(defineTool({
    name:'owned_file',
    description:'Owned attachment transport fixture',
    parameters:{mode:{type:'string',required:true}},
    output:{schema:{type:'array',items:{type:'object',additionalProperties:true}},render(args,refs){
      if(args.mode==='post')return [{type:'text',text:'reply'}];
      return [{type:'text',text:'first'},
        ...refs.map(ref=>({type:ref.mediaType?'image':'file',attachment:ref})),
        {type:'text',text:'last'}];
    }},
    async execute({mode}){
      if(mode==='stale'||mode==='post-block-stale')return [previous];
      const data=mode==='oversize'?Buffer.alloc(524289,139):Buffer.from([0,255,128,7,65]);
      previous=await ctx.attachments.saveFile({data,name:mode==='damaged'?'damaged.bin':'owned.bin'});
      if(mode==='altered')return [{...previous,name:'different.bin'}];
      if(mode==='same-bytes')return [previous,await ctx.attachments.saveFile({data,name:'duplicate.bin'})];
      if(mode==='image')return [previous,await ctx.attachments.saveImage({
        data:Buffer.from('${png.toString('base64')}','base64'),mediaType:'image/png',name:'owned.png'
      })];
      if(mode==='damaged'){
        const unique=await ctx.attachments.saveFile({data:Buffer.from([0,46,14]),name:'different.bin'});
        const ownedPath=ctx.attachments.fileHostPath(unique);
        await unlink(ownedPath);
        await writeFile(ownedPath,Buffer.from([0,46,15]));
        return [unique];
      }
      return [previous];
    }
  }));
}`);
const nonce = randomBytes(32).toString('hex');
const child = spawn(process.execPath, [worker, compat, toolchain], {
  cwd: work, env: {PATH: process.env.PATH, HOME: home, DSH_HOME: home, DUNLIN_WORKER_NONCE: nonce},
  stdio: ['pipe', 'pipe', 'inherit'],
});
const exited = new Promise(resolve => child.once('exit', resolve));
const lines = readline.createInterface({input: child.stdout})[Symbol.asyncIterator]();
let id = 0;

async function call(method, params) {
  const request = ++id;
  child.stdin.write(JSON.stringify({jsonrpc: '2.0', id: request, method, params}) + '\n');
  const row = await lines.next();
  assert.equal(row.done, false);
  const response = JSON.parse(row.value);
  assert.equal(response.id, request);
  assert.ok(!response.error, JSON.stringify(response.error));
  return response.result;
}

try {
  const hello = JSON.parse((await lines.next()).value);
  assert.equal(hello.nonce, nonce);
  assert.equal(hello.runtime.commit, '1f81c047fc48fa190a683e469daa699857e9afe8');
  await call('plugins.activate', {id:'owned', root, entry:'owned.ts'});
  const run = (mode, transport = true, correctiveContexts = false) => call('plugins.command', {
    plugin: 'owned', command: 'owned:tool:owned_file', arguments: {mode},
    ...(transport ? {attachmentTransport: 'dunlin.tool-attachments@1'} : {}),
    ...(correctiveContexts ? {correctiveContexts:true} : {}),
  });
  const ordinary = await run('normal', false);
  assert.equal(ordinary.isError, false);
  assert.equal(ordinary.nativeAttachments, undefined);
  const result = await run('normal');
  assert.equal(result.isError, false);
  assert.equal(result.nativeAttachments?.length, 1, 'worker omitted opt-in content');
  const [owned] = result.nativeAttachments;
  const data = Buffer.from([0,255,128,7,65]);
  assert.deepEqual(Buffer.from(owned.base64, 'base64'), data);
  assert.equal(owned.sha256, createHash('sha256').update(data).digest('hex'));
  assert.equal(owned.type, 'file');
  assert.equal(owned.name, 'owned.bin');
  assert.equal(owned.attachmentId, result.content[1].attachment.attachmentId);
  assert.deepEqual(result.content.map(block => block.type), ['text','file','text']);
  assert.ok(!JSON.stringify(owned).includes(work));
  const duplicate = await run('same-bytes');
  assert.deepEqual(duplicate.nativeAttachments.map(item => item.name), ['owned.bin','duplicate.bin']);
  assert.ok(duplicate.nativeAttachments.every(item => item.sha256 === owned.sha256));
  const mixed = await run('image');
  assert.deepEqual(mixed.content.map(block => block.type), ['text','file','image','text']);
  assert.deepEqual(mixed.nativeAttachments.map(item => item.type), ['file','image']);
  const image = mixed.nativeAttachments[1];
  assert.equal(image.mediaType, 'image/png');
  assert.equal(image.width, 1);
  assert.equal(image.height, 1);
  assert.equal(createHash('sha256').update(Buffer.from(image.base64,'base64')).digest('hex'), image.sha256);
  const post = await run('post');
  assert.deepEqual(post.content, [{type:'text',text:'reply'}]);
  assert.equal(post.additionalContexts[0].content[0].type, 'file');
  assert.equal(post.nativeAttachments.length, 1);
  assert.equal(post.nativeAttachments[0].attachmentId, post.additionalContexts[0].content[0].attachment.attachmentId);
  const legacyFailure = await run('post-block');
  assert.equal(legacyFailure.isError, true);
  assert.equal(legacyFailure.nativeAttachments, undefined);
  const corrective = await run('post-block', true, true);
  assert.equal(corrective.isError, true);
  assert.deepEqual(corrective.content, [{type:'text',text:'owned blocked'}]);
  assert.deepEqual(Buffer.from(corrective.nativeAttachments[0].base64, 'base64'), data);
  assert.equal(corrective.nativeAttachments[0].attachmentId, corrective.additionalContexts[0].content[0].attachment.attachmentId);
  const staleCorrection = await run('post-block-stale', true, true);
  assert.equal(staleCorrection.isError, true);
  assert.equal(staleCorrection.attachmentExportError, 'unowned_reference');
  assert.equal(staleCorrection.nativeAttachments, undefined);
  assert.equal(staleCorrection.additionalContexts, undefined);
  for (const [mode, code] of [['stale','unowned_reference'],['altered','unowned_reference'],
    ['oversize','attachment_limit'],['damaged','attachment_unavailable']]) {
    const failed = await run(mode);
    assert.equal(failed.attachmentExportError, code);
    assert.equal(failed.nativeAttachments, undefined);
  }
  assert.equal((await run('normal')).nativeAttachments?.length, 1);
  console.log('PASS pinned DSH tool attachment transport: file and PNG bytes, ordered blocks, exact invocation ownership, integrity and size refusal, ordinary response compatibility');
} finally {
  child.stdin.end();
  assert.equal(await exited, 0);
}
