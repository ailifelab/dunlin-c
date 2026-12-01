// Starts only the pinned upstream listener, with an isolated local model lane.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import readline from 'node:readline';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

const [, , forwardSource, directory, mode] = process.argv;
const dshIPv6 = mode === '--dsh-ipv6';
const host = dshIPv6 ? '[::1]' : '127.0.0.1';
const {generateKey, startForwardServer} = await import(pathToFileURL(forwardSource));
let token = generateKey();
const rows = ['owned-chat', 'owned-second'].map(id => ({id, object: 'model', created: 0, owned_by: 'owned-fixture'}));
let completions = 0;
const listener = await startForwardServer({
    config: () => ({host, port: 0, enabled: true, key: token}),
    modelRows: () => rows,
    async complete(request, onChunk) {
        assert(rows.some(row => row.id === request.model));
        completions++;
        const text = 'Owned upstream gateway reply';
        onChunk?.({type: 'text-delta', index: 0, text});
        return {text, toolCalls: []};
    },
});
function save() {
    const json = {
        version: 1, enabled: true, forwardKey: token,
        ...(dshIPv6 ? {forward: {host, port: listener.port, enabled: true}} : {standalonePort: listener.port}),
        managementKey: generateKey(), standaloneLanKey: generateKey(),
    };
    const prefix = path.join(directory, 'settings.json');
    fs.writeFileSync(prefix + '.tmp', JSON.stringify(json), {mode: 0o600});
    fs.renameSync(prefix + '.tmp', prefix);
}
save();
console.log('ready');
const commands = readline.createInterface({input: process.stdin, terminal: false});
for await (const command of commands) {
    if (command === 'rotate') {
        token = generateKey();
        save();
        console.log('rotated');
    } else if (command === 'stop') break;
}
commands.close();
assert.equal(completions, 2);
await listener.close();
