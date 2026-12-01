// Run the pinned MCP client and resource plugins against the shared HTTP fixture.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { setTimeout as delay } from 'node:timers/promises';

const root = resolve(process.argv[2]);
const endpoint = process.argv[3];
const url = name => pathToFileURL(resolve(root, name)).href;
const parentURL = url('fixture.mjs');
const { transformSync } = createRequire(parentURL)('esbuild');
registerHooks({
  resolve(name, context, next) {
    if (name === '@deepseek-ai/dsh-tools')
      return { url: url('packages/core/tools/src/index.ts'), shortCircuit: true };
    if (context.parentURL === import.meta.url && name.startsWith('@deepseek-ai/'))
      return next(name, { ...context, parentURL });
    return next(name, context);
  },
  load(location, context, next) {
    if (!location.startsWith(url('packages/')) || !location.endsWith('.ts'))
      return next(location, context);
    const filename = fileURLToPath(location);
    const { code } = transformSync(readFileSync(filename, 'utf8'), {
      loader: 'ts', format: 'esm', target: 'es2022', sourcefile: filename,
    });
    return { format: 'module', source: code, shortCircuit: true };
  },
});

const { Context } = await import('@deepseek-ai/cordis');
const { default: Tools } = await import('@deepseek-ai/dsh-tools');
const { default: Prompt } = await import('@deepseek-ai/dsh-system-prompt');
const { ToolCallId } = await import('@deepseek-ai/dsh-llm');
const { default: Resources } = await import(url('packages/mcp/mcp-resources/src/index.ts'));
const Client = await import(url('packages/mcp/mcp-client/src/index.ts'));
const ctx = new Context();
const trace = (id, accepted, fields = {}) => console.log(JSON.stringify({ id, accepted, ...fields }));
const execute = (name, args, signal = new AbortController().signal) => ctx.tools.execute({
  name, arguments: args, callId: ToolCallId('resource-fixture'),
  signal,
});
const faultCases = ['cycle', 'budget', 'cancel', 'auth', 'disconnect'];
const faultProbe = process.argv[4] === '--faults';

async function runFault(server) {
  const controller = new AbortController();
  const pending = server === 'cycle'
    ? execute('list_mcp_resources', { server }, controller.signal)
    : execute('read_mcp_resource', { server, uri: 'fixture://owned/doc' }, controller.signal);
  if (server === 'cancel') {
    const deadline = Date.now() + 2000;
    while ((await fetch(`${endpoint}/cancel-arrived`, { signal: AbortSignal.timeout(500) })).status !== 204) {
      assert(Date.now() < deadline, 'cancellation request did not reach the server');
      await delay(10);
    }
    controller.abort();
  }
  const result = await pending;
  const error = result.error?.message ?? result.content.map(block => block.text ?? '').join('');
  trace(server, !result.isError, result.isError
    ? { error: error.slice(0, 500), code: result.error?.info?.code ?? null }
    : { textBytes: Buffer.byteLength(result.value.contents[0].text) });
}

try {
  await ctx.plugin(Prompt, { personaPrefix: 'fixture' });
  await ctx.plugin(Tools);
  await ctx.plugin(Resources);
  for (const server of faultProbe ? faultCases : ['docs', 'mixed']) {
    await ctx.plugin(Client, {
      serverName: server, transport: 'streamable-http',
      url: `${endpoint}/${server}`, headers: {}, toolCallTimeoutMs: 3000,
      failOnStartupError: true, reconnect: { enabled: false, initialDelayMs: 10, maxDelayMs: 100, maxAttempts: 1 },
    });
    if (faultProbe) {
      await runFault(server);
      continue;
    }
    for (const [tool, key, id, uriKey] of [
      ['list_mcp_resources', 'resources', 'catalog', 'uri'],
      ['list_mcp_resource_templates', 'resourceTemplates', 'templates', 'uriTemplate'],
    ]) {
      const result = await execute(tool, { server });
      assert.equal(result.isError, false, JSON.stringify(result));
      assert.equal(result.value.nextCursor, undefined);
      trace(`${server}-${id}`, true, {
        uris: result.value[key].map(row => row[uriKey]),
      });
    }
    const read = uri => execute('read_mcp_resource', { server, uri });
    const result = await read('fixture://owned/doc');
    assert.equal(result.isError, false, JSON.stringify(result));
    const [text, binary] = result.value.contents;
    const projection = result.content.map(block => block.text).join('');
    assert(projection.includes(`MCP server: ${server}`) && !projection.includes(binary.blob));
    trace(`${server}-read`, true, { text: text.text, blob: binary.blob, mime: binary.mimeType });
    const rejected = await read('fixture://owned/missing');
    assert.equal(rejected.isError, true, JSON.stringify(rejected));
    trace(`${server}-missing`, false);
    const callable = ctx.tools.schemas().some(tool => tool.name === 'mcp__mixed__echo');
    assert.equal(callable, server === 'mixed');
    trace(`${server}-tools`, callable);
  }
} finally {
  await ctx.fiber.dispose();
}
