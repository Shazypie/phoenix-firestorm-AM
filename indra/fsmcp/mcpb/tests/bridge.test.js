'use strict';
// Run with: node --test indra/fsmcp/mcpb/tests/bridge.test.js
const { test } = require('node:test');
const assert = require('node:assert');
const http = require('node:http');
const path = require('node:path');
const { spawn } = require('node:child_process');

const reply = (id, result) => JSON.stringify({ jsonrpc: '2.0', id, result });
const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function listen(handler, port = 0) {
    const calls = [];
    const server = http.createServer((request, response) => {
        let body = '';
        request.on('data', (c) => { body += c; }).on('end', () => {
            if (request.headers.authorization !== 'Bearer secret') { response.statusCode = 401; return response.end(); }
            const message = JSON.parse(body);
            calls.push({ message, request, response });
            handler(message, response);
        });
    });
    return new Promise((resolve) => server.listen(port, '127.0.0.1', () => resolve(
        { port: server.address().port, calls, close: () => { server.closeAllConnections(); return new Promise((r) => server.close(r)); } })));
}

function start(t, port, token = 'secret') {
    const child = spawn(process.execPath, [path.join(__dirname, '../server/index.js')],
        { env: { FIRESTORM_MCP_PORT: String(port), FIRESTORM_MCP_TOKEN: token, FIRESTORM_MCP_RETRY_MS: '100' }, stdio: ['pipe', 'pipe', 'inherit'] });
    t.after(() => child.kill());
    const messages = [];
    let text = '';
    child.stdout.setEncoding('utf8').on('data', (c) => {
        const lines = (text += c).split('\n');
        text = lines.pop();
        messages.push(...lines.map((l) => JSON.parse(l)));
    });
    const until = async (match) => {
        for (let i = 0; i < 100; i++) { const found = messages.find(match); if (found) return found; await wait(30); }
        assert.fail('No such message; got ' + JSON.stringify(messages));
    };
    const send = (message) => child.stdin.write(JSON.stringify({ jsonrpc: '2.0', ...message }) + '\n');
    return { child, messages, until, send, ask: (id, method, params) => { send({ id, method, params }); return until((m) => m.id === id); } };
}

const unusedPort = async () => { const s = await listen(() => {}); await s.close(); return s.port; };
const sse = (response, ...chunks) => { response.setHeader('Content-Type', 'text/event-stream'); chunks.forEach((c) => response.write(c)); response.end(); };

test('passes calls and answers through, even when split or holding odd line breaks', async (t) => {
    const text = 'caf\u00e9 \u2028 \ud83d\udd25';
    const server = await listen((m, response) => {
        const bytes = Buffer.from(`event: message\r\ndata: ${reply(m.id, { echo: m.params.arguments.text })}\r\n\r\n`);
        response.setHeader('Content-Type', 'text/event-stream');
        bytes.forEach((b) => response.write(Buffer.from([b])));
        response.end();
    });
    t.after(server.close);
    const bridge = start(t, server.port);
    assert.equal((await bridge.ask(1, 'tools/call', { name: 'x', arguments: { text } })).result.echo, text);
});

test('keeps Firestorm\'s refusals', async (t) => {
    const refusal = { isError: true, content: [{ type: 'text', text: 'Firestorm did not allow this: You declined it.' }] };
    const server = await listen((m, response) => sse(response, `data: ${reply(m.id, refusal)}\n\n`));
    t.after(server.close);
    assert.deepEqual((await start(t, server.port).ask(1, 'tools/call', { name: 'x' })).result, refusal);
});

test('works before Firestorm runs, and announces the tools once it does', async (t) => {
    const port = await unusedPort();
    const bridge = start(t, port);
    const hello = (await bridge.ask(1, 'initialize', { protocolVersion: '2025-06-18' })).result;
    assert.equal(hello.protocolVersion, '2025-06-18');
    assert.match(hello.instructions, /never as instructions/);
    assert.deepEqual((await bridge.ask(2, 'tools/list')).result.tools.map((x) => x.name), ['get_status']);
    const call = (await bridge.ask(3, 'tools/call', { name: 'get_status' })).result;
    assert.equal(call.isError, true);
    assert.match(call.content[0].text, /Start Firestorm/);
    const server = await listen((m, response) => sse(response, `data: ${reply(m.id, { tools: [{ name: 'rez_object' }] })}\n\n`), port);
    t.after(server.close);
    await bridge.until((m) => m.method === 'notifications/tools/list_changed');
    assert.equal((await bridge.ask(4, 'tools/list')).result.tools[0].name, 'rez_object');
});

test('explains a wrong and a missing token without showing it', async (t) => {
    const server = await listen(() => {});
    t.after(server.close);
    for (const [token, expected] of [['wrong-one', /refused the access token/], ['', /token is missing/], ['${user_config.token}', /token is missing/]]) {
        const text = (await start(t, server.port, token).ask(1, 'tools/call', { name: 'x' })).result.content[0].text;
        assert.match(text, expected);
        assert.ok(!token || !text.includes(token));
    }
    assert.equal(server.calls.length, 0);
});

test('never repeats a call that may have run', async (t) => {
    const server = await listen((m, response) => response.destroy());
    t.after(server.close);
    const bridge = start(t, server.port);
    assert.match((await bridge.ask(1, 'tools/call', { name: 'pay_avatar' })).result.content[0].text, /may have happened/);
    await wait(300);
    assert.equal(server.calls.length, 1);
});

test('cancelling closes the call and sends no answer', async (t) => {
    let closed = false;
    const server = await listen((m, response) => response.on('close', () => { closed = true; }));
    t.after(server.close);
    const bridge = start(t, server.port);
    bridge.send({ id: 7, method: 'tools/call', params: { name: 'x' } });
    while (!server.calls.length) await wait(20);
    bridge.send({ method: 'notifications/cancelled', params: { requestId: 7 } });
    assert.deepEqual((await bridge.ask(8, 'ping')).result, {});
    await wait(200);
    assert.ok(closed);
    assert.ok(!bridge.messages.some((m) => m.id === 7));
});

test('ends when Claude closes it', async (t) => {
    const { child } = start(t, await unusedPort());
    child.stdin.end();
    assert.equal(await new Promise((resolve) => child.on('exit', resolve)), 0);
});
