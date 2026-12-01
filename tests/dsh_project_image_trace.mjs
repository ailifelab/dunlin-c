// Run the pinned read_image tool with the real local filesystem and attachment store.
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { basename, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const [root, workspace, home, ...files] = process.argv.slice(2);
const url = path => pathToFileURL(resolve(root, path)).href;
const parentURL = url('fixture.mjs');
const { transformSync } = createRequire(parentURL)('esbuild');
const sources = {
  '@deepseek-ai/dsh-tools': 'packages/core/tools/src/index.ts',
  '@deepseek-ai/dsh-fs': 'packages/fs/fs/src/index.ts',
};
registerHooks({
  resolve(name, context, next) {
    if (Object.hasOwn(sources, name)) return { url: url(sources[name]), shortCircuit: true };
    if (context.parentURL === import.meta.url && name.startsWith('@deepseek-ai/'))
      return next(name, { ...context, parentURL });
    return next(name, context);
  },
  load(location, context, next) {
    if (!location.startsWith(url('packages/')) || !location.endsWith('.ts')) return next(location, context);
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
const { default: Attachments } = await import('@deepseek-ai/dsh-attachment-local');
const { LlmAdapter, LlmRuntime, ToolCallId } = await import('@deepseek-ai/dsh-llm');
const { default: Fs } = await import(url('packages/fs/fs-local/src/index.ts'));
const { applyReadImageTool, imageRefFromValue } = await import(url('packages/fs/tool-fs/src/read-image.ts'));
const { provideWorkingDirectoryFixture } =
  await import(url('packages/test-support/agent-loop-testkit/src/working-directory-fixture.ts'));

class FixtureModel extends LlmAdapter {
  async listModels() { return []; }
  async resolveModel(provider, model) {
    return { provider, id: model, name: model, inputModalities: model === 'vision' ? ['text', 'image'] : ['text'] };
  }
  stream() { throw new Error('This fixture only observes exact route declaration and read_image'); }
}
const ctx = new Context();
const digest = bytes => createHash('sha256').update(bytes).digest('hex');
try {
  await ctx.plugin(Prompt, { personaPrefix: 'owned fixture' });
  await ctx.plugin(Tools);
  await ctx.plugin(Fs, { cwd: resolve(workspace) });
  provideWorkingDirectoryFixture(ctx, resolve(workspace));
  await ctx.plugin(Attachments, { dshHome: resolve(home) });
  await ctx.plugin(LlmRuntime);
  ctx.llm.registerAdapter(['owned'], new FixtureModel());
  await ctx.plugin({ inject: ['tools','fs','attachments','workingDirectory','llm'], apply: applyReadImageTool });
  for (const file of files) {
    const plain = file === 'text-only';
    const name = plain ? 'plain' : basename(file);
    assert(name === file || plain);
    const model = plain ? 'text' : 'vision';
    const signal = new AbortController().signal;
    const agent = { options: {}, session: {
      header: { cwd: resolve(workspace) },
      requestHeader: () => ({ config: { provider: 'owned', model } }),
      deriveMessages: () => [],
      append: () => {},
    } };
    const result = await ctx.tools.execute({ name: 'read_image', arguments: { file_path: name },
      callId: ToolCallId(file), signal, agent });
    const row = { id: file, accepted: !result.isError };
    if (!result.isError) {
      const { image } = result.value;
      const content = result.content.find(block => block.type === 'image');
      assert(content?.attachment?.attachmentId === image.attachmentId);
      const stored = await ctx.attachments.readImage(imageRefFromValue(image), signal);
      row.width = image.width;
      row.height = image.height;
      row.mime = image.mediaType;
      row.sha256 = digest(stored.data);
      if (image.originalDimensions) row.originalDimensions = image.originalDimensions;
    }
    console.log(JSON.stringify(row));
  }
} finally {
  await ctx.fiber.dispose();
}
