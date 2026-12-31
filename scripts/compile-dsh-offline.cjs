// Build-time only. Preserve upstream implementations and map published exports to ES modules.
const fs = require('node:fs')
const path = require('node:path')
const lock = require('../compat/dsh/offline-rc3.json')
const [work, host, target] = process.argv.slice(2)
const ts = require(path.join(work, 'typescript/lib/typescript.js'))
const source = path.join(work, 'source')
const write = (file, data) => fs.writeFileSync(file, JSON.stringify(data, null, 2) + '\n', {flag: 'wx'})
const js = spec => spec.replace(/^\.\/lib\/(types\/)?/, './src/').replace(/\.ts$/, '.js')

function emit(from, to) {
  fs.mkdirSync(to, {recursive: true})
  for (const item of fs.readdirSync(from, {withFileTypes: true})) {
    const file = path.join(from, item.name)
    const target = path.join(to, item.name.replace(/\.ts$/, '.js'))
    if (item.isDirectory()) emit(file, target)
    else if (!item.name.endsWith('.ts')) fs.copyFileSync(file, target)
    else if (!item.name.endsWith('.d.ts')) {
      const result = ts.transpileModule(fs.readFileSync(file, 'utf8'), {
        fileName: file, reportDiagnostics: true,
        compilerOptions: {target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext,
                          rewriteRelativeImportExtensions: true}
      })
      if (result.diagnostics.some(d => d.category === ts.DiagnosticCategory.Error))
        throw Error('TypeScript transpile failed ' + file)
      fs.writeFileSync(target, result.outputText, {flag: 'wx'})
    }
  }
}

const dependencies = {}
for (const key of Object.keys(lock.dependencies)) {
  const i = key.lastIndexOf('@')
  const name = key.slice(0, i)
  if (fs.existsSync(path.join(host, 'node_modules', name))) dependencies[name] = key.slice(i + 1)
}
if (target === 'darwin-arm64') {
  const name = 'node-addon-require-builtin-darwin-arm64'
  dependencies[name] = require(path.join(host, 'node_modules', name, 'package.json')).version
}
function compile(dir, plugin) {
  const root = path.join(source, dir)
  const entry = require(path.join(root, 'package.json'))
  const {name, version, license} = entry
  if (license !== 'MIT') throw Error('unexpected license')
  const dest = plugin ? path.join(work, plugin) : path.join(host, 'node_modules', name)
  for (const part of ['src', 'locale']) {
    if (fs.existsSync(path.join(root, part))) emit(path.join(root, part), path.join(dest, part))
  }
  const meta = {name, version, type: 'module', license, exports: {
    '.': './src/index.js', './src/*': './src/*', './package.json': './package.json'
  }}
  for (const [key, value] of Object.entries(entry.exports ?? {})) {
    const ref = typeof value === 'string' ? value : value.default
    if (ref && (fs.existsSync(path.join(dest, js(ref))) || key === './locale/*.json'))
      meta.exports[key] = js(ref)
  }
  if (entry.imports) meta.imports = Object.fromEntries(
    Object.entries(entry.imports).map(([key, ref]) => [key, js(ref)]))
  if (plugin) {
    // Dependencies are supplied by the pinned host. pnpm installs only the two local archives.
    for (const dep of Object.keys({...entry.dependencies, ...entry.peerDependencies})) {
      if (!Object.hasOwn(dependencies, dep)) throw Error('missing host dependency ' + dep)
    }
    meta.dsh = {bundle: {patch: './cordis.patch.yml'}}
    const config = plugin === 'todo' ? {allowParallelInProgress: false} : {}
    write(path.join(dest, 'cordis.patch.yml'), [{insert: [{id: plugin, name, config}]}])
  } else {
    dependencies[name] = version
    meta.dependencies = entry.dependencies
    meta.peerDependencies = entry.peerDependencies
  }
  fs.copyFileSync(path.join(root, 'package.json'), path.join(dest, 'upstream-package.json'))
  fs.copyFileSync(path.join(source, 'LICENSE'), path.join(dest, 'LICENSE'))
  write(path.join(dest, 'package.json'), meta)
}
for (const dir of lock.host) compile(dir)
for (const [key, dir] of Object.entries(lock.plugins)) compile(dir, key)
write(path.join(host, 'package.json'), {name: 'dunlin-profile-host', type: 'module', private: true, dependencies})
