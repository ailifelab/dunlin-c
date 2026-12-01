// Run the pinned filesystem tools, provider, observation policy and subprocess service.
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const [reference, workspace, input] = process.argv.slice(2).map(path => resolve(path));
const url = path => pathToFileURL(resolve(reference, path)).href;
const parentURL = url('fixture.mjs');
const { transformSync } = createRequire(parentURL)('esbuild');
const sources = {
  '@deepseek-ai/dsh-tools': 'packages/core/tools/src/index.ts',
  '@deepseek-ai/dsh-fs': 'packages/fs/fs/src/index.ts',
  '@deepseek-ai/dsh-output-retention': 'packages/util/output-retention/src/index.ts',
  '@deepseek-ai/dsh-util-code-language': 'packages/util/code-language/src/index.ts',
  '@deepseek-ai/dsh-win32-process': 'packages/subprocess/win32-process/src/index.ts',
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
const { ToolCallId } = await import('@deepseek-ai/dsh-llm');
const { default: Fs } = await import(url('packages/fs/fs-local/src/index.ts'));
const { default: Subprocess } = await import(url('packages/subprocess/subprocess-local/src/index.ts'));
const File = await import(url('packages/fs/tool-fs/src/index.ts'));
const Search = await import(url('packages/fs/tool-fs-search/src/index.ts'));
const Policy = await import(url('packages/fs/fs-observation-policy/src/index.ts'));
const { provideWorkingDirectoryFixture } =
  await import(url('packages/test-support/agent-loop-testkit/src/working-directory-fixture.ts'));
const ctx = new Context();
const agent = { session: { header: { id: 'owned-session', cwd: workspace } } };
const fixtures = JSON.parse(readFileSync(input, 'utf8'));
const compare = (a, b) => a.path < b.path ? -1 : a.path > b.path ? 1 : a.lineNumber - b.lineNumber;
try {
  await ctx.plugin(Prompt, { personaPrefix: 'owned fixture' });
  await ctx.plugin(Tools);
  await ctx.plugin(Fs, { cwd: workspace });
  await ctx.plugin(Subprocess);
  provideWorkingDirectoryFixture(ctx, workspace);
  await ctx.plugin(Policy);
  await ctx.plugin(File, File.Config({ readImage: false }));
  await ctx.plugin(Search, Search.Config({ sampleOverCapGlobResults: true }));
  for (const fixture of fixtures) {
    const args = { ...fixture.args };
    const tool = fixture.tool === 'observe' ? 'read' : fixture.tool;
    if (fixture.external) writeFileSync(join(workspace, args.file_path), fixture.external);
    if (fixture.absolute) args.file_path = join(workspace, args.file_path);
    const result = await ctx.tools.execute({
      name: tool, arguments: args, callId: ToolCallId(fixture.id),
      signal: new AbortController().signal, agent,
    });
    const row = { id: fixture.id, accepted: !result.isError };
    if (row.accepted && tool === 'read' && fixture.tool !== 'observe') {
      const { lines, totalLines } = result.value;
      row.lines = lines.map(({ number, text }) => ({ number, text }));
      row.totalLines = totalLines;
    } else if (row.accepted && tool === 'glob') {
      if (fixture.sample_glob) {
        assert.equal(result.meta.shape, 'paths');
        row.paths = [...result.meta.paths];
        row.truncated = result.meta.truncated;
        if (row.truncated) row.total = result.meta.total;
        const text = result.content.filter(block => block.type === 'text').map(block => block.text).join('\n');
        assert(text.startsWith(row.paths.join('\n')));
        if (row.truncated) assert(text.includes('Showing ' + row.paths.length + ' of ' + row.total + ' paths'));
      } else {
        row.paths = [...result.value.paths];
        if (!fixture.keep_order) row.paths.sort();
      }
    } else if (row.accepted && tool === 'grep') {
      if (fixture.preview) {
        assert.equal(result.meta.shape, 'matches');
        row.matches = result.meta.files.flatMap(({ path, matches }) =>
          matches.map(match => ({ path, ...match }))).sort(compare);
        row.truncated = result.meta.truncated;
        const text = result.content.filter(block => block.type === 'text').map(block => block.text).join('\n');
        for (const match of row.matches) assert(text.includes(`Line ${match.lineNumber}: ${match.line}`));
        if (fixture.count_matches && row.truncated) {
          row.total = result.meta.total;
          assert(text.includes('Found ' + row.matches.length + ' of ' + row.total + ' matches'));
        }
      } else {
        row.matches = [...result.value.matches].sort(compare);
      }
    }
    if (fixture.basis) {
      assert(args.file_path);
      row.content = readFileSync(join(workspace, args.file_path), 'utf8');
    }
    console.log(JSON.stringify(row));
  }
} finally {
  await ctx.fiber.dispose();
}
