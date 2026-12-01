// Invoke the pinned original bash background outcome hook on a known exit.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

const { processOutcome } = await import(pathToFileURL(resolve(process.argv[2])));
const input = JSON.parse(readFileSync(process.argv[3], 'utf8').trim());
const outcome = processOutcome({ status: 'completed', exitCode: input.exit_code });
const match = /^exit code: ([0-9]+)$/.exec(outcome.detail);
assert(match);
console.log(JSON.stringify({ id: input.id, accepted: outcome.status === 'completed', exit_code: Number(match[1]) }));
