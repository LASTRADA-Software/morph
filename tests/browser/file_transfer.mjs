// SPDX-License-Identifier: Apache-2.0
//
// The browser's file transfer, end to end: the WebAssembly build of the generic client, in headless Chromium, against
// file_transfer_server. It picks a file through the browser's own chooser, uploads it in chunks, watches the upload's
// progress reach 100 %, and downloads the report the server wrote about it through the browser's own save, under the
// name the screen suggests. The report carries the server's count of the bytes and the chunks it received and their
// hash, so the one downloaded file shows that the bytes crossed both ways intact.
//
//   node tests/browser/file_transfer.mjs --client <dir> --server <file_transfer_server> [--artifacts <dir>]
//
// With --artifacts, a failed run leaves the page's screenshot and the texts of its accessibility layer there.
// <dir> holds the WebAssembly build of morph_examples_client: morph_examples_client.js, morph_examples_client.wasm and
// qtloader.js. Playwright and its Chromium are the only dependencies (`npm install playwright`, then
// `npx playwright install chromium`). It exits 0 when every check holds, and 1 with the reason otherwise.
//
// The client draws onto a canvas, so the test finds widgets through Qt's accessibility layer: once the page's
// "Enable Screen Reader" button is pressed, Qt mirrors each accessible item as an element with its name, and a click
// on that element is a user gesture, which the browser requires before it opens a file chooser.

import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { parseArgs } from 'node:util';
import { chromium } from 'playwright';

const { values: options } = parseArgs({
    options: {
        client: { type: 'string' },
        server: { type: 'string' },
        timeout: { type: 'string', default: '120000' },
        headed: { type: 'boolean', default: false },
        artifacts: { type: 'string' },
    },
});
if (!options.client || !options.server) {
    console.error('usage: file_transfer.mjs --client <dir> --server <file_transfer_server>');
    process.exit(2);
}
const timeout = Number(options.timeout);

// Four full chunks of 256 KiB and a part of one more, so the upload takes five chunks and reports progress between.
const kChunkBytes = 256 * 1024;
const kFileBytes = 4 * kChunkBytes + 12345;
const kFileName = 'sample.bin';
const kExpectedChunks = Math.ceil(kFileBytes / kChunkBytes);

function fnv1a(bytes) {
    let hash = 0xcbf29ce484222325n;
    for (const byte of bytes) {
        hash ^= BigInt(byte);
        hash = (hash * 0x100000001b3n) & 0xffffffffffffffffn;
    }
    return hash.toString(16).padStart(16, '0');
}

function sampleBytes() {
    const bytes = Buffer.alloc(kFileBytes);
    let state = 0x12345678;
    for (let index = 0; index < bytes.length; ++index) {
        state = (Math.imul(state, 1103515245) + 12345) >>> 0;
        bytes[index] = state >>> 24;
    }
    return bytes;
}

// Starts the server on a free port and resolves with its URL, from the line it prints once it listens.
function startServer() {
    return new Promise((resolve, reject) => {
        const child = spawn(options.server, ['--port', '0'], { stdio: ['ignore', 'pipe', 'inherit'] });
        let output = '';
        child.on('error', reject);
        child.on('exit', (code) => reject(new Error(`file_transfer_server exited with ${code} before it listened`)));
        child.stdout.on('data', (data) => {
            output += data.toString();
            const found = output.match(/ws:\/\/127\.0\.0\.1:\d+/);
            if (found) {
                child.removeAllListeners('exit');
                resolve({ child, url: found[0] });
            }
        });
    });
}

// The page that loads the client with the server's URL and the screen as its command line.
function page(url) {
    const args = JSON.stringify(['--server', url, '--screen', 'browser.files']);
    return `<!doctype html>
<html lang="en">
<head><meta charset="utf-8"><title>file transfer</title>
<style>html, body { margin: 0; height: 100%; overflow: hidden } #screen { width: 100%; height: 100% }</style></head>
<body>
<div id="screen"></div>
<script src="morph_examples_client.js"></script>
<script src="qtloader.js"></script>
<script>
  window.morphExit = null;
  qtLoad({
    arguments: ${args},
    qt: {
      entryFunction: window.morph_examples_client_entry,
      containerElements: [document.querySelector('#screen')],
      onExit: (exit) => { window.morphExit = exit; },
    },
  }).catch((error) => { window.morphExit = { text: String(error) }; });
</script>
</body>
</html>`;
}

const kTypes = { '.js': 'text/javascript', '.wasm': 'application/wasm' };

function serveClient(html) {
    const http = createServer(async (request, response) => {
        const path = new URL(request.url, 'http://localhost').pathname;
        if (path === '/' || path === '/index.html') {
            response.writeHead(200, { 'content-type': 'text/html' });
            response.end(html);
            return;
        }
        const name = path.slice(1);
        if (!/^[\w.-]+$/.test(name)) {
            response.writeHead(404).end();
            return;
        }
        try {
            const body = await readFile(join(options.client, name));
            const type = kTypes[name.slice(name.lastIndexOf('.'))] ?? 'application/octet-stream';
            response.writeHead(200, { 'content-type': type });
            response.end(body);
        } catch {
            response.writeHead(404).end();
        }
    });
    return new Promise((resolve) => http.listen(0, '127.0.0.1', () => resolve(http)));
}

function check(condition, message) {
    if (!condition) {
        throw new Error(message);
    }
}

// The button Qt mirrors for the accessible item named @p name, once it has mirrored it. Only an element Qt has placed
// counts: it gives each mirrored item an inline position over the widget, and an item it could not place at the time
// (a "null geometry" in its log) can stay behind under the same name without one, where a click reaches nothing.
function placedButton(page, name) {
    return page.locator(`button[aria-label="${name}"][style*="position"]`).first();
}

// placedButton(), once there is one.
async function accessibleButton(page, name) {
    const element = placedButton(page, name);
    await element.waitFor({ state: 'attached', timeout });
    return element;
}

// Every text the page's accessibility layer shows: an element's `aria-label`, else its own text. Qt keeps the layer
// inside its window's shadow root, so the walk enters shadow roots.
function mirroredTexts() {
    const texts = [];
    const visit = (root) => {
        for (const element of root.querySelectorAll('*')) {
            const label = element.getAttribute('aria-label');
            const own = element.childElementCount === 0 ? element.textContent : '';
            const text = (label || own || '').trim();
            if (text) {
                texts.push(text);
            }
            if (element.shadowRoot) {
                visit(element.shadowRoot);
            }
        }
    };
    visit(document);
    return texts;
}

// The first text of the accessibility layer that matches @p pattern, once there is one.
async function textMatching(page, pattern) {
    const deadline = Date.now() + timeout;
    for (;;) {
        const found = (await page.evaluate(mirroredTexts)).find((text) => pattern.test(text));
        if (found !== undefined) {
            return found;
        }
        if (Date.now() > deadline) {
            throw new Error(`no text on the page matches ${pattern} within ${timeout} ms`);
        }
        await new Promise((resolve) => setTimeout(resolve, 200));
    }
}

// The screen's buttons, as Qt mirrors them once a screen reader is asked for: each must be placed for a click on it to
// reach the widget.
const kButtons = ['Browse…', 'Upload', 'Download report'];
const kPlaceTimeout = 15000;
const kPageAttempts = 3;

// Loads the page at @p url and asks Qt for its accessibility layer, until Qt has placed every button the test clicks.
// Qt for WebAssembly does not always place a mirrored item: on some loads it reports the item's window as missing
// ("setting null geometry" in its log) and keeps an element with no position, which a click does not reach and which
// nothing on that page places later. Such a load is retried; it says nothing about the file transfer.
async function openScreen(page, url) {
    for (let attempt = 1; ; ++attempt) {
        await page.goto(url);
        const enable = page.getByRole('button', { name: 'Enable Screen Reader' });
        await enable.waitFor({ state: 'attached', timeout });
        await enable.dispatchEvent('click');
        const placed = await Promise.all(
            kButtons.map((name) =>
                placedButton(page, name)
                    .waitFor({ state: 'attached', timeout: kPlaceTimeout })
                    .then(() => true, () => false),
            ),
        );
        if (placed.every(Boolean)) {
            return;
        }
        const missing = kButtons.filter((_, index) => !placed[index]).join(', ');
        if (attempt === kPageAttempts) {
            throw new Error(`Qt placed no accessible element for ${missing} in ${kPageAttempts} loads of the page`);
        }
        console.log(`Qt placed no accessible element for ${missing}; loading the page again`);
    }
}

async function main() {
    const bytes = sampleBytes();
    const { child, url } = await startServer();
    const http = await serveClient(page(url));
    // Qt for WebAssembly draws with WebGL; a runner without a GPU has only the software renderer, which Chromium no
    // longer falls back to unasked.
    const browser = await chromium.launch({ headless: !options.headed, args: ['--enable-unsafe-swiftshader'] });
    const failures = [];
    let tab = null;
    try {
        const context = await browser.newContext({ acceptDownloads: true, viewport: { width: 1280, height: 900 } });
        tab = await context.newPage();
        tab.on('console', (message) => console.log(`[page] ${message.text()}`));
        tab.on('pageerror', (error) => failures.push(`page error: ${error.message}`));
        await openScreen(tab, `http://127.0.0.1:${http.address().port}/`);

        // A file that cannot be read by the time it is wanted: the client is told so, and the chooser's input is gone
        // from the page, so the request has ended and the pick after it starts afresh.
        const browse = await accessibleButton(tab, 'Browse…');
        await tab.evaluate(() => {
            const read = File.prototype.arrayBuffer;
            File.prototype.arrayBuffer = function () {
                File.prototype.arrayBuffer = read;
                return Promise.reject(new DOMException('the file changed', 'NotReadableError'));
            };
        });
        const [gone] = await Promise.all([tab.waitForEvent('filechooser', { timeout }), browse.click({ force: true })]);
        const told = tab.waitForEvent('console', {
            timeout,
            predicate: (message) => message.text().includes('client: the picked file "gone.bin" cannot be read'),
        });
        await gone.setFiles({ name: 'gone.bin', mimeType: 'application/octet-stream', buffer: Buffer.from('gone') });
        await told;
        check(await tab.evaluate(() => document.querySelector('body > input[type=file]') === null),
              'the unreadable pick leaves its input in the page');

        // Pick: the browser's chooser opens from the button's press, and the test answers it.
        const [chooser] = await Promise.all([tab.waitForEvent('filechooser', { timeout }), browse.click({ force: true })]);
        await chooser.setFiles({ name: kFileName, mimeType: 'application/octet-stream', buffer: bytes });
        // The client reads the file after the chooser is answered: an upload pressed before it has the file sends none.
        console.log(`pick: ${await textMatching(tab, /^Picked \S/)}`);

        // Upload: in chunks, with the progress the screen shows reaching 100 %.
        const upload = await accessibleButton(tab, 'Upload');
        await upload.click({ force: true });
        const sent = await textMatching(tab, /^Sent 1(\.0+)?$/);
        console.log(`progress: ${sent}`);
        const received = await textMatching(tab, /^Received \d+ bytes in \d+ chunks$/);
        console.log(`server: ${received}`);
        check(received === `Received ${kFileBytes} bytes in ${kExpectedChunks} chunks`,
              `expected ${kFileBytes} bytes in ${kExpectedChunks} chunks, the screen says "${received}"`);

        // Download: the browser's own save, under the suggested name, with the server's report.
        const download = await accessibleButton(tab, 'Download report');
        const [saved] = await Promise.all([tab.waitForEvent('download', { timeout }), download.click({ force: true })]);
        const suggested = saved.suggestedFilename();
        check(suggested === `${kFileName}.report.txt`, `the download is named "${suggested}"`);
        const report = (await readFile(await saved.path())).toString();
        const expected = `name=${kFileName}\nbytes=${kFileBytes}\nchunks=${kExpectedChunks}\nfnv1a=${fnv1a(bytes)}\n`;
        check(report === expected, `the report reads\n${report}\nnot\n${expected}`);
        console.log(`download: ${suggested}\n${report}`);
    } catch (error) {
        failures.push(error.message);
        if (options.artifacts && tab) {
            await mkdir(options.artifacts, { recursive: true });
            await tab.screenshot({ path: join(options.artifacts, 'file_transfer.png') }).catch(() => {});
            const mirrored = await tab
                .evaluate(mirroredTexts)
                .then((texts) => texts.join('\n'))
                .catch((failure) => `cannot read the page: ${failure.message}`);
            await writeFile(join(options.artifacts, 'file_transfer.a11y.txt'), mirrored);
        }
    } finally {
        await browser.close();
        http.close();
        child.kill();
    }
    if (failures.length > 0) {
        console.error(`failed: ${failures.join('\nfailed: ')}`);
        process.exit(1);
    }
    console.log('file transfer in the browser: passed');
}

await main();
