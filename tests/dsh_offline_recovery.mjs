// Each invocation is a new process using the two pinned packages only.
import assert from 'node:assert/strict'
import {spawnSync} from 'node:child_process'
import fs from 'node:fs'
import {createHash} from 'node:crypto'
import {syncBuiltinESMExports} from 'node:module'
import {join} from 'node:path'
import {openProfile} from './profile.mjs'

process.umask(0o077)
const [step, expected] = process.argv.slice(2)
const root = fs.realpathSync(process.env.HOME)
const baseline = join(root, 'fixture.json')
const profile = join(root, 'profile')
const area = join(root, '.dunlin-profile-v1')
const previous = join(area, 'previous')
const scratch = join(area, 'scratch')
const second = join(profile, 'node_modules/@deepseek-ai/dsh-tool-call-timeout-policy')
const first = 'todo'
const key = 'timeout-policy'
function assertSettled() {
  assert.deepEqual(fs.readdirSync(join(area, 'owner')), [])
  assert.ok(!fs.existsSync(join(area, 'owner-v2')))
}
const saved = () => JSON.parse(fs.readFileSync(baseline, 'utf8'))

const removal = join(root, 'before-remove.json')
const todoPath = 'node_modules/@deepseek-ai/dsh-tool-todo'
function run(name, revision) {
  const args = ['active', 'timeout-only'].includes(name)
    ? ['./dsh_offline_profile.mjs', 'execute', name, expected]
    : [process.argv[1], name, expected, revision ?? '']
  const child = spawnSync(process.execPath, args, {stdio: 'inherit'})
  if (child.error) throw child.error
  assert.equal(child.signal, revision ? 'SIGKILL' : null, name)
  assert.equal(child.status, revision ? null : 0, name)
}

if (step === 'remove-interrupted') {
  // Separate fresh HOME. The second removal is an explicit retry after rollback.
  for (const name of ['seed', 'retry', 'active', 'remove-disable', 'remove-before', 'remove-recover',
                      'active', 'remove-disable', 'remove-after', 'remove-settle', 'timeout-only']) run(name)
} else if (step === 'remove-disable') {
  const p = await openProfile(root, expected, 'manage')
  try {
    const state = await p.inspect()
    assert.ok(state.packages.every(x => x.installed && x.desired && !x.failure))
    const blocked = await p.change('remove', first, state.revision)
    assert.equal(blocked.failure, 'stop-profile')
    assert.equal(blocked.pnpm, null)
    assert.deepEqual(await p.inspect(), state)
    assert.equal((await p.change('disable', first, state.revision)).application, 'restart-required')
  } finally {
    await p.close()
  }
} else if (step === 'kill-before' || step === 'kill-after') {
  const p = await openProfile(root, expected, 'manage')
  const state = await p.inspect()
  assert.equal(state.revision, process.argv[4])
  assert.equal(state.packages.length, 2)
  assert.ok(state.packages.every(x => x.installed && x.desired === (x.key === key) && !x.failure))
  if (step === 'kill-before') fs.writeFileSync(removal, JSON.stringify(state), {flag: 'wx'})
  else assert.deepEqual(state, JSON.parse(fs.readFileSync(removal)))
  const rename = fs.renameSync
  fs.renameSync = (from, to) => {
    if (from !== previous || to !== scratch) return rename(from, to)
    assert.ok(fs.existsSync(join(previous, todoPath)) && fs.existsSync(second))
    assert.equal(fs.lstatSync(join(profile, todoPath), {throwIfNoEntry: false}), undefined)
    if (step === 'kill-after') rename(from, to)
    process.kill(process.pid, 'SIGKILL')
  }
  syncBuiltinESMExports()
  await p.change('remove', first, state.revision)
  assert.fail('remove did not reach publication')
} else if (step === 'remove-recover' || step === 'remove-settle') {
  const rollback = step === 'remove-recover'
  const before = JSON.parse(fs.readFileSync(removal))
  assert.equal(fs.existsSync(previous), rollback)
  assert.equal(fs.existsSync(scratch), !rollback)
  if (rollback) await assert.rejects(openProfile(root, expected, 'execute'), {code: 'recovery_required'})
  const p = await openProfile(root, expected, 'manage')
  try {
    const state = await p.inspect()
    assertSettled()
    assert.ok(!fs.existsSync(previous) && !fs.existsSync(scratch))
    if (rollback) {
      assert.deepEqual(state, {...before, recovery: 'rolled-back'})
      assert.equal((await p.change('enable', first, state.revision)).application, 'restart-required')
    } else {
      assert.equal(state.recovery, undefined)
      assert.notEqual(state.revision, before.revision)
      assert.deepEqual(state.packages, before.packages.map(x => x.key === first
        ? {...x, installed: false, desired: false, version: null} : x))
      await assert.rejects(p.change('remove', first, before.revision), {code: 'revision_conflict'})
    }
  } finally {
    await p.close()
  }
} else if (step === 'remove-before' || step === 'remove-after') {
  const p = await openProfile(root, expected, 'execute')
  try {
    assert.deepEqual(p.applied, [key])
    assert.equal(p.current(), true)
    run(step === 'remove-before' ? 'kill-before' : 'kill-after', p.revision)
    assert.equal(p.current(), false)
  } finally {
    await p.close()
  }
} else if (step === 'changed-lock') {
  // A lockfile can still be regular and parseable after a partial edit.
  const lock = join(previous, 'pnpm-lock.yaml')
  const original = fs.readFileSync(lock)
  const live = fs.readFileSync(join(profile, 'pnpm-lock.yaml'))
  try {
    fs.appendFileSync(lock, '\n# interrupted edit\n')
    await assert.rejects(openProfile(root, expected, 'manage'), {code: 'configuration_mismatch'})
    assert.ok(fs.existsSync(second) && fs.existsSync(previous))
    assert.deepEqual(fs.readFileSync(join(profile, 'pnpm-lock.yaml')), live)
    await assert.rejects(openProfile(root, expected, 'execute'), {code: 'recovery_required'})
  } finally {
    if (fs.existsSync(previous)) fs.writeFileSync(lock, original)
  }
  const stamp = join(area, 'owner-v2', 'revision')
  const copy = join(root, 'saved-revision')
  assert.equal(fs.readFileSync(stamp, 'utf8'), saved().revision)
  fs.renameSync(stamp, copy)
  try {
    await assert.rejects(openProfile(root, expected, 'manage'), {code: 'configuration_mismatch'})
    fs.symlinkSync(copy, stamp)
    await assert.rejects(openProfile(root, expected, 'manage'), {code: 'configuration_mismatch'})
    assert.ok(fs.existsSync(second) && fs.existsSync(previous))
  } finally {
    fs.renameSync(copy, stamp)
  }
} else if (step === 'broken') {
  const patch = join(previous, 'cordis.patch.yml')
  const old = fs.readFileSync(patch)
  try {
    fs.writeFileSync(patch, '[]')
    await assert.rejects(openProfile(root, expected, 'manage'), {code: 'configuration_mismatch'})
    assert.ok(fs.existsSync(second))
  } finally {
    fs.writeFileSync(patch, old)
  }
  const savedPatch = join(root, 'saved-patch')
  fs.renameSync(patch, savedPatch)
  try {
    fs.symlinkSync(savedPatch, patch)
    await assert.rejects(openProfile(root, expected, 'manage'), {code: 'configuration_mismatch'})
    assert.ok(fs.existsSync(second) && fs.existsSync(previous))
  } finally {
    // A faulty rollback may already have moved previous into profile.
    fs.renameSync(savedPatch, fs.existsSync(previous) ? patch : join(profile, 'cordis.patch.yml'))
  }
} else if (step === 'half' || step === 'commit') {
  const rename = fs.renameSync
  fs.renameSync = (from, to) => {
    rename(from, to)
    if (step === 'half' && from === profile && to === scratch) process.exit(78)
    if (step === 'commit' && from === previous && to === scratch) process.exit(79)
  }
  syncBuiltinESMExports()
  const p = await openProfile(root, expected, 'manage')
  if (step === 'commit') await p.change('disable', key, (await p.inspect()).revision)
  assert.fail('the manager did not reach the expected rename')
} else if (step === 'cleanup-full' || step === 'sync-quota') {
  // The new profile is already selected. A failure here is not proof
  // that the request was rejected before changing the selection.
  const enable = step === 'cleanup-full'
  const p = await openProfile(root, expected, 'manage')
  const before = await p.inspect()
  assert.equal(before.packages.find(x => x.key === key).desired, !enable)
  const rename = fs.renameSync
  const method = enable ? 'rmSync' : 'fsyncSync'
  const original = fs[method]
  let published = 0, faults = 0
  try {
    fs.renameSync = (from, to) => {
      rename(from, to)
      if (from === previous && to === scratch) published++
    }
    fs[method] = (...args) => {
      if (!published) return original(...args)
      if (enable) assert.equal(args[0], scratch)
      faults++
      throw Object.assign(new Error('fixture'), {code: enable ? 'ENOSPC' : 'EDQUOT'})
    }
    syncBuiltinESMExports()
    try {
      await assert.rejects(p.change(enable ? 'enable' : 'disable', key, before.revision),
                           {code: 'recovery_required'})
    } finally {
      fs.renameSync = rename
      fs[method] = original
      syncBuiltinESMExports()
    }
    assert.equal(published, 1)
    assert.equal(faults, 1)
    assert.ok(fs.existsSync(scratch) && !fs.existsSync(previous))
    await assert.rejects(p.inspect(), {code: 'recovery_required'})
    await assert.rejects(p.change('remove', first, before.revision), {code: 'recovery_required'})
  } finally {
    await p.close()
  }
} else if (step === 'committed' || step === 'committed-both') {
  assert.ok(fs.existsSync(scratch) && !fs.existsSync(previous))
  const p = await openProfile(root, expected, 'manage')
  try {
    const state = await p.inspect()
    assertSettled()
    assert.equal(state.recovery, undefined)
    assert.ok(!fs.existsSync(scratch))
    assert.ok(state.packages.every(x => x.installed && x.desired === (step === 'committed-both' || x.key === first)))
  } finally {
    await p.close()
  }
} else if (step === 'half-blocked') {
  assert.ok(!fs.existsSync(profile))
  assert.ok(fs.existsSync(previous))
  await assert.rejects(openProfile(root, expected, 'execute'), {code: 'recovery_required'})
} else if (step === 'unsafe') {
  fs.renameSync(area, area + '.save')
  try {
    fs.symlinkSync(profile, area)
    for (const mode of ['manage', 'execute'])
      await assert.rejects(openProfile(root, expected, mode), {code: 'unsafe_directory'})
  } finally {
    fs.unlinkSync(area)
    fs.renameSync(area + '.save', area)
  }
} else if (step === 'blocked') {
  assert.ok(fs.existsSync(second), 'pnpm must actually have installed the second package')
  await assert.rejects(openProfile(root, expected, 'execute'), {code: 'recovery_required'})
} else if (step === 'execute' || step === 'both' || step === 'first-only') {
  const p = await openProfile(root, expected, 'execute')
  try {
    assert.equal(p.current(), true)
    const extra = join(root, 'cordis.patch.yml')
    fs.symlinkSync(join(root, 'missing'), extra)
    try {
      assert.equal(p.current(), false)
    } finally {
      fs.unlinkSync(extra)
    }
    assert.deepEqual(p.applied.sort(), step === 'both' ? [key, first] : [first])
    assert.equal(p.context.tools.schemas().filter(t => t.name === 'todo_write').length, 1)
    if (step === 'execute') assert.equal(p.revision, saved().revision)
    const options = join(root, 'npmrc')
    const original = fs.readFileSync(options)
    try {
      fs.writeFileSync(options, 'offline=true\n')
      assert.equal(p.current(), false)
    } finally {
      fs.writeFileSync(options, original)
    }
    assert.equal(p.current(), true)
  } finally {
    await p.close()
  }
} else {
  const p = await openProfile(root, expected, step === 'seed' ? 'create' : 'manage')
  try {
    const state = await p.inspect()
    if (step === 'seed') {
      const lock = join(profile, 'pnpm-lock.yaml')
      fs.symlinkSync(join(root, 'missing'), lock)
      let starts = 0
      try {
        await assert.rejects(p.change('install', first, state.revision, undefined, () => starts++),
                             {code: 'configuration_mismatch'})
        assert.equal(starts, 0)
        assert.ok(!fs.existsSync(previous))
      } finally {
        fs.unlinkSync(lock)
      }
      assert.deepEqual(await p.inspect(), state)
      const r = await p.change('install', first, state.revision)
      assert.equal(r.pnpm, 0)
      assert.equal(r.application, 'restart-required')
      const {revision, packages} = await p.inspect()
      assertSettled()
      assert.equal(revision, r.revision)
      assert.equal(packages.find(p => p.key === first).desired, true)
      assert.equal(packages.find(p => p.key === key).installed, false)
      fs.writeFileSync(baseline, JSON.stringify({revision, packages}), {flag: 'wx'})
    } else {
      assertSettled()
      const {revision, packages} = saved()
      assert.equal(state.revision, revision)
      assert.deepEqual(state.packages, packages)
      const recovering = step === 'recover'
      assert.equal(state.recovery, recovering ? 'rolled-back' : undefined)
      assert.ok(!fs.existsSync(scratch) && !fs.existsSync(previous))
      assert.equal(fs.existsSync(second), false)
      if (step === 'large-lock') {
        const lock = join(profile, 'pnpm-lock.yaml')
        const original = fs.readFileSync(lock)
        const {readFileSync, openSync, readSync, closeSync} = fs
        const hash = bytes => createHash('sha256').update(bytes).digest('hex')
        const files = ['cordis.yml', 'cordis.patch.yml', 'package.json', 'pnpm-lock.yaml']
        let target, whole = 0, total = 0, peak = 0, fail = false
        try {
          fs.appendFileSync(lock, '\n# ' + 'x'.repeat(256 * 1024 + 17) + '\n')
          const size = fs.statSync(lock).size
          const exact = hash(JSON.stringify(files.map(f => hash(readFileSync(join(profile, f))))))
          fs.readFileSync = (path, ...args) => {
            if (path === lock) whole++
            return readFileSync(path, ...args)
          }
          fs.openSync = (path, ...args) => {
            const fd = openSync(path, ...args)
            if (path === lock) target = fd
            return fd
          }
          fs.closeSync = fd => {
            if (fd === target) target = undefined
            return closeSync(fd)
          }
          fs.readSync = (fd, buffer, offset, length, position) => {
            if (fd !== target) return readSync(fd, buffer, offset, length, position)
            if (fail) throw Object.assign(new Error('fixture'), {code: 'EIO'})
            peak = Math.max(peak, buffer.byteLength)
            const n = readSync(fd, buffer, offset, Math.min(length, 4093), position)
            total += n
            return n
          }
          syncBuiltinESMExports()
          assert.equal((await p.inspect()).revision, exact)
          assert.notEqual(exact, revision)
          assert.equal(whole, 0, 'whole lock reads')
          assert.equal(total, size)
          assert.ok(peak > 0 && peak <= 65536)
          assert.equal(target, undefined)
          fail = true
          await assert.rejects(p.inspect(), {code: 'EIO'})
          assert.equal(target, undefined)
        } finally {
          Object.assign(fs, {readFileSync, openSync, readSync, closeSync})
          syncBuiltinESMExports()
          fs.writeFileSync(lock, original)
        }
        assert.deepEqual(await p.inspect(), state)
      } else if (['ENOSPC', 'EDQUOT', 'killed'].includes(step)) {
        // Fail the publication of a verified install, after the real pnpm
        // child has exited. Leave the filesystem and the old snapshot intact.
        const rename = fs.renameSync
        let commits = 0, applying = 0
        fs.renameSync = (from, to) => {
          if (from === previous && to === scratch) {
            commits++
            assert.equal(applying, 1)
            assert.ok(fs.existsSync(second))
            if (step === 'killed') {
              fs.writeFileSync(join(root, 'commit-reached'), revision, {flag: 'wx'})
              process.kill(process.pid, 'SIGKILL')
            }
            throw Object.assign(new Error('fixture'), {code: step})
          }
          return rename(from, to)
        }
        syncBuiltinESMExports()
        try {
          await assert.rejects(p.change('install', key, revision, undefined, phase => {
            if (phase === 'applying') applying++
          }), {code: 'recovery_required'})
        } finally {
          fs.renameSync = rename
          syncBuiltinESMExports()
        }
        assert.equal(commits, 1)
        assert.equal(applying, 1)
        assert.ok(fs.existsSync(previous) && fs.existsSync(second))
        await assert.rejects(p.inspect(), {code: 'recovery_required'})
      } else if (step === 'cut') {
        await p.change('install', key, revision, undefined, phase => {
          if (phase === 'applying') process.exit(77) // pnpm exited, selection not yet committed
        })
        assert.fail('the real manager did not reach applying')
      } else if (step === 'changed-copy') {
        const copy = fs.cpSync
        const read = fs.readFileSync
        const reads = []
        let copies = 0, installs = 0
        try {
          fs.readFileSync = (file, ...args) => {
            if (file === join(scratch, 'package.json')) reads.push(file)
            return read(file, ...args)
          }
          fs.cpSync = (from, to, options) => {
            copy(from, to, options)
            if (from === profile && to === scratch) {
              copies++
              fs.appendFileSync(join(to, 'pnpm-lock.yaml'), '\n# incomplete snapshot\n')
            }
          }
          syncBuiltinESMExports()
          await assert.rejects(p.change('install', key, revision, undefined, () => installs++),
                               {code: 'configuration_mismatch'})
        } finally {
          fs.cpSync = copy
          fs.readFileSync = read
          syncBuiltinESMExports()
        }
        assert.equal(reads.length, 1, 'backup manifest reads')
        assert.equal(copies, 1)
        assert.equal(installs, 0)
        assert.ok(!fs.existsSync(previous) && !fs.existsSync(second))
        assert.deepEqual(await p.inspect(), state)
      } else if (step === 'space') {
        // Inject a deterministic filesystem error without filling a real disk.
        const copy = fs.cpSync
        let installs = 0
        try {
          fs.cpSync = () => { throw Object.assign(new Error('fixture'), {code: 'ENOSPC'}) }
          syncBuiltinESMExports()
          await assert.rejects(p.change('install', key, revision, undefined, () => installs++),
                               {code: 'disk_full'})
        } finally {
          fs.cpSync = copy
          syncBuiltinESMExports()
        }
        assert.equal(installs, 0)
        assert.deepEqual(await p.inspect(), state)
      } else if (step === 'retry') {
        const r = await p.change('install', key, revision)
        assert.equal(r.pnpm, 0)
        assert.equal(r.application, 'restart-required')
        assert.notEqual(r.revision, revision)
        await assert.rejects(p.change('remove', first, revision), {code: 'revision_conflict'})
      } else assert.ok(recovering || step === 'unchanged')
    }
  } finally {
    await p.close()
  }
}
console.log('PASS', step)
