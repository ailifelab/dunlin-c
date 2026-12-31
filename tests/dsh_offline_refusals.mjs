// Only run on a private test installation. Replace by rename to avoid mutating
// pnpm store hard links. Restore the exact original even on assertion failure.
import assert from 'node:assert/strict'
import {createHash} from 'node:crypto'
import {unlinkSync, readFileSync, realpathSync, renameSync, symlinkSync, writeFileSync} from 'node:fs'
import {join} from 'node:path'
import {openProfile} from './profile.mjs'

const root = realpathSync(process.env.HOME)
const expected = process.argv[2]
const reject = async (path, data, code, pin = expected) => {
  const save = join(root, 'fixture.original')
  renameSync(path, save)
  try {
    writeFileSync(path, data, {flag: 'wx', mode: 0o600})
    for (const mode of ['manage', 'execute'])
      await assert.rejects(openProfile(root, pin, mode), {code})
    console.log('PASS manage + execute', code)
  } finally {
    renameSync(save, path)
  }
}
await assert.rejects(openProfile(root, '0'.repeat(64), 'manage'), {code: 'receipt_mismatch'})
const profile = join(root, 'profile')
const manifest = join(profile, 'package.json')
const invalid = JSON.parse(readFileSync(manifest))
invalid.dependencies.extra = '1.0.0'
await reject(manifest, JSON.stringify(invalid), 'package_scope')
await reject(join(profile, 'cordis.patch.yml'), '[]', 'configuration_mismatch')
await reject(join(profile, 'node_modules/@deepseek-ai/dsh-tool-todo/src/index.js'), '', 'installed_digest_mismatch')
await reject('bundles/timeout-policy.tgz', '', 'package_digest_mismatch')

// Same bytes through a different path must not authorize management or execution.
for (const file of [manifest, join(profile, 'cordis.yml'), join(profile, 'cordis.patch.yml'),
                    join(profile, 'pnpm-lock.yaml'), join(root, 'npmrc')]) {
  const original = file + '.saved'
  renameSync(file, original)
  try {
    symlinkSync(original, file)
    for (const mode of ['manage', 'execute'])
      await assert.rejects(openProfile(root, expected, mode), {code: 'configuration_mismatch'})
  } finally {
    renameSync(original, file)
  }
}

// A nested manifest can alter module loading without changing a listed file.
const extra = join(profile, 'node_modules/@deepseek-ai/dsh-tool-todo/src/package.json')
writeFileSync(extra, '{"type":"module"}', {flag: 'wx', mode: 0o600})
try {
  for (const mode of ['manage', 'execute'])
    await assert.rejects(openProfile(root, expected, mode), {code: 'installed_digest_mismatch'})
  console.log('PASS manage + execute unlisted package file')
} finally {
  unlinkSync(extra)
}

const duplicate = JSON.parse(readFileSync(manifest))
duplicate.dsh.profile.bundles.push(duplicate.dsh.profile.bundles[0])
await reject(manifest, JSON.stringify(duplicate), 'package_scope')

// Exercise a self-consistent fixture digest whose declared version disagrees
// with the installed package. The real receipt pin remains unchanged.
const receipts = JSON.parse(readFileSync('receipts.json'))
receipts.todo.version = 'unexpected'
const inconsistent = JSON.stringify(receipts)
await reject('receipts.json', inconsistent, 'installed_version_mismatch',
             createHash('sha256').update(inconsistent).digest('hex'))
