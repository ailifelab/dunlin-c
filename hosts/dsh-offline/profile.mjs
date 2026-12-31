// Trusted, single-writer host only. Verify the host tree before import. Use a
// private child directory, a clean environment and a fresh process per boot.
// Never expose this management API, raw Context or package input to a model.
import {createHash} from 'node:crypto'
import {closeSync, constants, cpSync, fsyncSync, lstatSync, mkdirSync, openSync,
        readFileSync, readSync, readdirSync, realpathSync, renameSync, rmSync, writeFileSync} from 'node:fs'
import {join, dirname} from 'node:path'
import {fileURLToPath, pathToFileURL} from 'node:url'
import {boot, loadProfileDirectory, readProfilePatches, createRuntimeResolution,
        PluginPackages, composeEntries} from '@deepseek-ai/dsh-app-boot'
import {FiberState} from '@deepseek-ai/cordis'
import SystemPrompt from '@deepseek-ai/dsh-system-prompt'
import ToolRuntime from '@deepseek-ai/dsh-tools'
import {SessionStore} from '@deepseek-ai/dsh-session'
import SessionProjectionRegistry from '@deepseek-ai/dsh-session-projection'

const host = dirname(fileURLToPath(import.meta.url))
const receipt = join(host, 'receipts.json')
const archive = key => join(host, 'bundles', key + '.tgz')
const digest = bytes => createHash('sha256').update(bytes).digest('hex')
const hash = file => digest(readFileSync(file))
// A lockfile is hashed, never parsed by the adapter. Keep its working
// buffer bounded even when pnpm has written a large resolution graph.
function lockDigest(file, size) {
  if (!file) return null
  if (size <= 65536) return hash(file)
  const chunk = Buffer.allocUnsafe(65536)
  const h = createHash('sha256')
  const fd = openSync(file, constants.O_RDONLY | constants.O_NOFOLLOW)
  try {
    for (;;) {
      const n = readSync(fd, chunk, 0, chunk.length, null)
      if (!n) return h.digest('hex')
      h.update(chunk.subarray(0, n))
    }
  } finally { closeSync(fd) }
}
const managers = [
  {id: 'editor', name: '@deepseek-ai/dsh-config-editor'},
  {id: 'manager', name: '@deepseek-ai/dsh-plugin-manager',
   config: {fallbackRegistries: [], registry: 'https://registry.npmjs.org'}}
]
const patch = JSON.stringify([{insert: managers}]) + '\n'
const npmrc = 'offline=true\nignore-scripts=true\n'
const init = (file, data) => writeFileSync(file, data, {flag: 'wx', mode: 0o600})
function check(ok, code) {
  if (!ok) throw Object.assign(new Error(code), {code})
}
function privateDirectory(path) {
  const st = lstatSync(path)
  check(st.isDirectory() && st.uid === process.getuid() && !(st.mode & 0o077) &&
        realpathSync(path) === path, 'unsafe_directory')
}

// Only the two admitted local bundles live in profile. Keep pnpm's cache and
// the host runtime out of the transaction. Never follow package symlinks.
function syncTree(path) {
  const st = lstatSync(path)
  if (st.isSymbolicLink()) return
  if (st.isDirectory()) {
    for (const entry of readdirSync(path)) syncTree(join(path, entry))
  } else check(st.isFile(), 'package_scope')
  syncFile(path)
}
function syncFile(path) {
  const fd = openSync(path, constants.O_RDONLY | constants.O_NOFOLLOW)
  try { fsyncSync(fd) } finally { closeSync(fd) }
}

// The external owner serializes writers and drains the prior process tree.
// A rename publishes the complete pre-change tree. Its presence blocks tool
// execution until a trusted manager rolls it back or commits a verified edit.
function profileTransaction(root, dir, verify, revision) {
  const area = join(root, '.dunlin-profile-v1')
  const pending = join(area, 'previous')
  const stage = join(area, 'scratch')
  const legacy = join(area, 'owner')
  const marker = join(area, 'owner-v2')
  const stamp = join(marker, 'revision')
  function present(path) {
    try { lstatSync(path); return true } catch (e) {
      if (e.code === 'ENOENT') return false
      throw e
    }
  }
  function interrupted() {
    if (!present(area)) return false
    privateDirectory(area)
    if (present(legacy)) {
      privateDirectory(legacy)
      check(!present(marker) && !readdirSync(legacy).length, 'unsafe_directory')
    } else if (present(marker)) {
      privateDirectory(marker)
      check(readdirSync(marker).every(name => name === 'revision'), 'unsafe_directory')
    } else {
      check(!readdirSync(area).length, 'unsafe_directory')
      return false
    }
    return present(pending)
  }
  function discard() {
    if (present(stage)) {
      privateDirectory(stage)
      rmSync(stage, {recursive: true})
    }
    // A settled profile must still open in the previous runtime.
    if (present(marker)) {
      check(!present(pending), 'recovery_required')
      if (present(stamp)) {
        check(lstatSync(stamp).isFile(), 'unsafe_directory')
        rmSync(stamp)
      }
      syncFile(marker)
      renameSync(marker, legacy)
      syncFile(area)
    }
  }
  function begin(approved) {
    check(!interrupted(), 'recovery_required')
    if (!present(area)) mkdirSync(area, {mode: 0o700})
    discard()
    if (!present(legacy)) {
      mkdirSync(legacy, {mode: 0o700})
      syncFile(area)
      syncFile(root)
    }
    cpSync(dir, stage, {recursive: true, verbatimSymlinks: true, mode: constants.COPYFILE_FICLONE})
    check(revision(verify(stage)) === approved, 'configuration_mismatch')
    // The old manager must not consume a pending backup without its stamp.
    renameSync(legacy, marker)
    init(stamp, approved)
    syncFile(stamp)
    syncFile(marker)
    syncFile(area)
    syncTree(stage)
    renameSync(stage, pending)
    syncFile(area)
  }
  function rollback() {
    privateDirectory(pending)
    const backup = verify(pending)
    if (present(marker)) {
      const stat = lstatSync(stamp, {throwIfNoEntry: false})
      check(stat?.isFile() && stat.size === 64 && readFileSync(stamp, 'utf8') === revision(backup),
            'configuration_mismatch')
    }
    if (present(dir)) {
      privateDirectory(dir)
      check(!present(stage), 'recovery_required')
      renameSync(dir, stage)
      syncFile(root)
      syncFile(area)
    }
    renameSync(pending, dir)
    syncFile(root)
    syncFile(area)
    discard()
  }
  function commit() {
    syncTree(dir)
    renameSync(pending, stage)
    syncFile(area)
    discard()
  }
  return {begin, interrupted, rollback, commit, discard}
}

// Only descend into directories needed by the receipt. An extra package.json
// could change module resolution even when every listed digest matches.
function verifyInstalled(location, pkg) {
  const paths = Object.keys(pkg.files)
  const dirs = ['']
  let seen = 0, manifest
  for (const prefix of dirs) {
    for (const entry of readdirSync(join(location, prefix), {withFileTypes: true})) {
      const name = prefix + entry.name
      if (entry.isDirectory() && paths.some(path => path.startsWith(name + '/'))) {
        dirs.push(name + '/')
        continue
      }
      check(entry.isFile() && Object.hasOwn(pkg.files, name), 'installed_digest_mismatch')
      const bytes = readFileSync(join(location, name))
      check(digest(bytes) === pkg.files[name], 'installed_digest_mismatch')
      if (name === 'package.json') manifest = JSON.parse(bytes)
      seen++
    }
  }
  check(seen === paths.length, 'installed_digest_mismatch')
  check(manifest?.name === pkg.name && manifest.version === pkg.version, 'installed_version_mismatch')
}

// expected is the independently authenticated receipt SHA-256. Configuration
// revision identifies exact disk contents, never a grant or a policy epoch.
export async function openProfile(root, expected, mode) {
  check(['create', 'manage', 'execute'].includes(mode), 'unsupported')
  check(dirname(root) === host, 'unsafe_directory')
  privateDirectory(root)
  const bytes = readFileSync(receipt)
  check(digest(bytes) === expected, 'receipt_mismatch')
  const packages = new Map(Object.entries(JSON.parse(bytes)))
  check(packages.size === 2 && packages.has('todo') && packages.has('timeout-policy'), 'package_scope')
  const dir = join(root, 'profile')
  const patchPath = join(dir, 'cordis.patch.yml')
  const config = join(dir, 'cordis.yml')
  const manifest = join(dir, 'package.json')
  const userConfig = join(root, 'npmrc')
  const installAnchor = join(host, 'package.json')
  // The private, single-writer root is shared by live and recovery checks.
  // Only the lock may be absent. A dangling link is not an absent file.
  function configuration(folder) {
    privateDirectory(folder)
    const files = ['cordis.yml', 'cordis.patch.yml', 'package.json', 'pnpm-lock.yaml']
      .map(name => join(folder, name))
    const stat = path => lstatSync(path, {throwIfNoEntry: false})
    const lock = stat(files[3])
    check(files.slice(0, 3).every(f => stat(f)?.isFile()) && (!lock || lock.isFile()) &&
          stat(userConfig)?.isFile() && !stat(join(root, 'cordis.patch.yml')) &&
          readFileSync(userConfig, 'utf8') === npmrc, 'configuration_mismatch')
    return {base: readFileSync(files[0]), edits: readFileSync(files[1]), pkg: readFileSync(files[2]),
            lock: lock && files[3], size: lock?.size}
  }
  // Bind the revision to the bytes just checked. Never carry a read
  // across an await, a host callback or a separate operation.
  const revision = ({base, edits, pkg, lock, size} = configuration(dir)) =>
    digest(JSON.stringify([digest(base), digest(edits), digest(pkg), lockDigest(lock, size)]))
  function verifyBundles() {
    for (const [key, p] of packages)
      check(hash(archive(key)) === p.sha256, 'package_digest_mismatch')
  }
  verifyBundles()
  const transaction = profileTransaction(root, dir, verify, revision)
  let recovery
  if (transaction.interrupted()) {
    check(mode === 'manage', 'recovery_required')
    transaction.rollback()
    recovery = 'rolled-back'
  } else if (mode === 'manage') transaction.discard()
  if (mode === 'create') {
    mkdirSync(dir, {mode: 0o700})
    init(config, '[]\n')
    init(patchPath, patch)
    init(manifest, JSON.stringify({name: 'dunlin-private-profile', private: true, version: '1.0.0',
                                   dependencies: {}, dsh: {profile: {bundles: []}}}))
    init(userConfig, npmrc)
  }
  function verify(folder = dir) {
    const files = configuration(folder)
    check(files.base.toString() === '[]\n' && files.edits.toString() === patch, 'configuration_mismatch')
    const m = JSON.parse(files.pkg)
    check(m.private === true && Object.keys(m).every(k =>
      ['name', 'private', 'version', 'dependencies', 'dsh'].includes(k)), 'package_scope')
    const bundles = m.dsh?.profile?.bundles
    check(Array.isArray(bundles), 'package_scope')
    const pending = new Set(bundles)
    check(pending.size === bundles.length, 'package_scope')
    for (const name of Object.keys(m.dependencies ?? {})) pending.add(name)
    for (const [key, p] of packages) {
      if (!pending.delete(p.name)) continue
      check(m.dependencies?.[p.name] === 'file:' + archive(key), 'package_scope')
      const location = realpathSync(join(folder, 'node_modules', p.name))
      check(location.startsWith(folder + '/node_modules/'), 'package_scope')
      verifyInstalled(location, p)
    }
    check(!pending.size, 'package_scope')
    return files
  }
  verify()
  const execute = mode === 'execute'
  const facts = {name: 'offline', dir, patchPath, installAnchor, cwd: root, home: root,
    overlays: [], telemetryDisabledEnv: '1'}
  if (!execute) facts.packageManager = {
    command: process.execPath,
    args: [join(host, 'pnpm/bin/pnpm.mjs'), '--config.offline=true', '--config.ignore-scripts=true'],
    env: {...(process.platform === 'linux' ? {LD_LIBRARY_PATH: join(host, 'lib')} : {}),
          HOME: root, PATH: '/usr/bin:/bin', XDG_CONFIG_HOME: join(root, 'config'),
          XDG_CACHE_HOME: join(root, 'cache'), NPM_CONFIG_USERCONFIG: userConfig,
          npm_config_offline: 'true', npm_config_ignore_scripts: 'true'}}
  const profile = loadProfileDirectory('dsh', dir, installAnchor)
  check(!profile.skippedBundles.length, 'bundle_skipped')
  facts.startedBundles = profile.layers.map(x => x.packageName)
  const entries = composeEntries([readProfilePatches('dsh', facts, profile)])
  for (const e of entries)
    check((packages.get(e.id) ?? managers.find(m => m.id === e.id))?.name === e.name, 'entry_scope')
  const selected = entries.filter(e => packages.has(e.id) === execute)
  const resolution = await createRuntimeResolution({installAnchor, profile, home: root})
  const ctx = await boot('dsh', config, [{insert: selected}], async c => {
    if (!execute) c.provide('profileContext', facts)
    await c.plugin(PluginPackages, {resolution})
    if (execute) {
      await c.plugin(SystemPrompt)
      await c.plugin(ToolRuntime, {mode: 'native'})
      await c.plugin(SessionStore)
      await c.plugin(SessionProjectionRegistry)
    }
  }, pathToFileURL(manifest).href)
  let closed = false, busy = false
  async function close() {
    check(!busy, 'busy')
    if (!closed) {
      closed = true
      await ctx.fiber.dispose()
    }
  }
  if (execute) {
    const applied = [...ctx.loader.entries()].filter(e => packages.has(e.options.id) &&
      e.fiber?.state === FiberState.ACTIVE).map(e => e.options.id)
    if (applied.length !== selected.length) {
      await close()
      check(false, 'activation_failed')
    }
    const snapshot = revision()
    const {sha256: digest, version} = packages.get('todo')
    return {context: ctx, revision: snapshot, applied, close, todo: {digest, version},
            current() {
              try { return !closed && !transaction.interrupted() && snapshot === revision() }
              catch { return false }
            }}
  }

  const manager = ctx.pluginManager
  // After publication, previous is gone even if fsync or cleanup failed.
  // Only a fresh manager may reconcile such an interrupted call.
  let unsettled = false
  function ready() {
    check(!closed && !busy, 'unavailable')
    check(!unsettled && !transaction.interrupted(), 'recovery_required')
  }
  async function inspect() {
    ready()
    verify()
    busy = true
    let rows
    try {
      rows = await manager.listBundles()
    } finally {
      busy = false
    }
    return {revision: revision(), ...(recovery && {recovery}), packages: Array.from(packages, ([key, p]) => {
      const row = rows.find(r => r.name === p.name)
      return {key, installed: !!row?.installed, desired: !!row?.enabled,
              version: row?.version ?? null, failure: row?.error?.code ?? null}
    })}
  }
  async function change(action, key, previous, signal, onPhase) {
    ready()
    check(packages.has(key) && ['install', 'enable', 'disable', 'remove'].includes(action), 'unsupported')
    check(revision() === previous, 'revision_conflict')
    check(!signal?.aborted, 'cancelled')
    verifyBundles()
    verify()
    const {name} = packages.get(key)
    let cancellation, unsubscribe
    const cancel = () => { cancellation = manager.cancelInstall(key) }
    busy = true
    try {
      transaction.begin(previous)
      unsettled = true
      let r
      if (action === 'install') {
        if (onPhase) unsubscribe = ctx.on('plugin-manager/install-state', e => {
          if (e.requestId === key) onPhase(e.phase)
        })
        const task = manager.installBundle('file:' + archive(key),
          {enabled: true, saveExact: true, approvedBuilds: [], requestId: key})
        signal?.addEventListener('abort', cancel, {once: true})
        r = await task
        await cancellation
      } else if (action === 'remove') r = await manager.removeBundle(name)
      else r = await manager.setBundleEnabled(name, action === 'enable')
      const failed = r.application === 'failed' || r.application === 'cancelled'
      if (failed) transaction.rollback()
      const next = revision(verify())
      if (!failed) transaction.commit()
      unsettled = false
      const full = r.application === 'failed' && /\b(?:ENOSPC|EDQUOT)\b/.test(r.packageResult?.output)
      return {key, revision: next, changed: !failed && r.changed, application: r.application,
              restartRequired: r.application === 'restart-required',
              failure: full ? 'disk_full' : r.error?.code ?? null,
              pnpm: r.packageResult?.exitCode ?? null}
    } catch (error) {
      check(!unsettled && !transaction.interrupted(), 'recovery_required')
      if (error.code === 'ENOSPC' || error.code === 'EDQUOT') check(false, 'disk_full')
      throw error
    } finally {
      unsubscribe?.()
      signal?.removeEventListener('abort', cancel)
      busy = false
    }
  }
  return {inspect, change, close}
}
