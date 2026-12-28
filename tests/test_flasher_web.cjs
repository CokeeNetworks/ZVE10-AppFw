// Run with Node.js 18+ and jsdom 26 available to Node. All API and SSE traffic is simulated.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const { JSDOM } = require('jsdom');

const source = name => readFileSync(join(__dirname, '../tools/flasher/web', name), 'utf8');
const flush = () => new Promise(resolve => setImmediate(resolve));
const sha = 'a'.repeat(64);
const baseSha = 'b'.repeat(64);
const image = 'build_out/nflasha15.bin';
const audit = {
  path: image, ready_to_flash: true, sha256: sha, size_ok: true, size_bytes: 314572800,
  superblock: { valid_ext2: true, blocks_count: 307200 },
  internal_files: [{ path: '/lib/libObj.so', size: 4096, exists: true }],
};

async function boot(t, { offline = true, auditResponse = () => ({ audit }), changes = 1 } = {}) {
  const { window } = new JSDOM(source('index.html'), {
    runScripts: 'outside-only', url: 'http://127.0.0.1:8765/',
  });
  const errors = [];
  window.addEventListener('error', event => errors.push(event.message));
  t.after(() => { window.close(); assert.deepEqual(errors, []); });
  const $ = id => window.document.getElementById(id);
  window.HTMLElement.prototype.scrollIntoView = () => {};
  let stream;
  window.EventSource = class {
    static OPEN = 1;
    constructor() { this.readyState = 1; stream = this; }
    close() {}
  };
  const emit = payload => stream.onmessage({ data: JSON.stringify(payload) });
  const jobs = [];
  const cancels = [];
  const job = { job_id: 'one', kind: 'flash', transport: 'fastboot', started_at: 1, updated_at: 1, state: 'queued' };
  window.fetch = async (path, init) => {
    const body = init.body && JSON.parse(init.body);
    let result;
    switch (path) {
      case '/api/health': result = { version: 'test', offline }; break;
      case '/api/system/status': result = { backup_status: {} }; break;
      case '/api/images/scan': result = { images: [{ path: image, name: 'nflasha15.bin', category: 'build_out' }] }; break;
      case '/api/images/audit': result = await auditResponse(body); break;
      case '/api/images/diff':
        assert.equal(body.expected_sha256, sha);
        result = { diff: { base_sha256: baseSha, changed_chunks: changes, changed_bytes: changes * 262144, total_chunks: 1200 } };
        break;
      case '/api/jobs/start': jobs.push(body); result = { job }; break;
      case '/api/jobs/one/cancel':
      case '/api/jobs/two/cancel':
      case '/api/jobs/three/cancel': cancels.push(path); result = { cancelled: true }; break;
      default: errors.push(`Unexpected request ${path}`); throw new Error(path);
    }
    return { ok: true, json: async () => result };
  };
  window.eval(source('app.js'));
  await flush();
  const change = (id, value, type = 'change') => {
    $(id).value = value;
    $(id).dispatchEvent(new window.Event(type));
  };
  const select = async () => { change('imageSelect', image); await flush(); };
  const click = selector => window.document.querySelector(selector).click();
  return { $, click, change, select, emit, jobs, job, stream, window, cancels };
}

test('SSE disconnect dismisses an open write confirmation and locks hardware until refresh', async t => {
  const { $, select, stream, jobs } = await boot(t, { offline: false });
  await select();
  $('btnStartFlash').click();
  $('ackBackup').click();
  $('ackRisk').click();
  stream.onerror();
  assert.ok($('safetyModal').classList.contains('hidden'));
  assert.equal($('btnStartFlash').disabled, true);
  stream.onopen();
  await flush();
  assert.equal($('btnStartFlash').disabled, false);
  $('btnModalConfirm').click();
  assert.equal(jobs.length, 0);
});

test('reconnected writes require cancellation confirmation, previews and backups do not', async t => {
  const { $, emit, job, window, cancels } = await boot(t, { offline: false });
  let confirmations = 0;
  let agree = false;
  window.confirm = message => {
    assert.match(message, /分区可能不完整/);
    confirmations++;
    return agree;
  };
  for (const kind of ['flash', 'restore_factory', 'restore_wbi']) {
    emit({ type: 'snapshot', active_job: { ...job, kind, state: 'running' } });
    $('btnCancelJob').click();
  }
  assert.equal(confirmations, 3);
  assert.equal(cancels.length, 0);
  agree = true;
  $('btnCancelJob').click();
  await flush();
  assert.equal(cancels.length, 1);
  emit({ type: 'job_update', job: { ...job, state: 'running', cancel_requested: true } });
  assert.equal($('btnCancelJob').disabled, true);
  emit({ type: 'job_update', job: { ...job, state: 'cancelled', finished_at: 2, updated_at: 2 } });
  assert.match($('jobResult').textContent, /中止不会撤销/);
  agree = false;
  for (const [kind, id] of [['flash', 'two'], ['backup', 'three']]) {
    emit({ type: 'snapshot', active_job: { ...job, kind, started_at: 3, updated_at: 3, dry_run: kind === 'flash', state: 'running', job_id: id } });
    $('btnCancelJob').click();
    await flush();
  }
  assert.equal(confirmations, 4);
  assert.equal(cancels.length, 3);
});

test('offline: only preview is available; snapshot restores the result and ignores old events', async t => {
  const { $, select, emit, job, jobs, click } = await boot(t);
  assert.equal($('btnDryRun').disabled, true);
  await select();
  assert.match($('auditSb').textContent, /0xEF53/);
  assert.match($('auditInternalFiles').textContent, /libObj.so/);
  for (const id of ['btnProbeFastboot', 'btnWifiScan', 'btnPicoInject', 'btnStartFlash', 'btnRunBackup', 'btnRestoreWbi']) {
    assert.equal($(id).disabled, true, id);
  }
  $('btnDryRun').click();
  await flush();
  assert.equal(jobs.length, 1);
  assert.equal(jobs[0].params.dry_run, true);
  assert.equal(jobs[0].params.expected_sha256, sha);
  assert.equal($('btnDryRun').disabled, true);
  emit({ type: 'snapshot', latest_job: {
    ...job, state: 'succeeded', updated_at: 3, finished_at: 3, progress_pct: 100,
    result: { dry_run: true, mode: 'full', image, image_sha256: sha, pending_bytes: 314572800, pending_slices: 302, resumed_slices: 0 },
  } });
  emit({ type: 'job_update', job });
  assert.match($('jobResult').textContent, /300.00 MiB.*302/);
  assert.equal($('btnDryRun').disabled, false);
  click('[data-transport="usb_jiritsu"]');
  assert.equal($('btnDryRun').disabled, true);
  click('[data-transport="wifi"]');
  assert.equal($('btnDryRun').disabled, false);
  assert.equal($('btnStartFlash').disabled, true);
});

test('obsolete audit response cannot enable writing after path change', async t => {
  let resolve;
  const pending = new Promise(done => { resolve = done; });
  const { $, change, select } = await boot(t, { offline: false, auditResponse: () => pending });
  await select();
  change('imagePathInput', 'replacement.zip', 'input');
  resolve({ audit });
  await flush();
  assert.ok($('auditCard').classList.contains('hidden'));
  assert.ok($('btnStartFlash').disabled && $('btnDryRun').disabled);
});

test('diff: require a preview for this base and chunk size, and bind both digests', async t => {
  const { $, change, select, jobs, click } = await boot(t, { offline: false });
  await select();
  click('input[value="diff"]');
  assert.ok($('btnStartFlash').disabled && $('btnDryRun').disabled);
  change('diffBaseInput', 'factory.bin', 'input');
  assert.equal($('btnStartFlash').disabled, true);
  $('btnComputeDiff').click();
  await flush();
  assert.equal($('btnStartFlash').disabled, false);
  change('optChunkKb', '512');
  assert.equal($('btnDryRun').disabled, true);
  $('btnComputeDiff').click();
  await flush();
  $('btnDryRun').click();
  await flush();
  assert.equal(jobs[0].params.mode, 'diff');
  assert.equal(jobs[0].params.base_sha256, baseSha);
  assert.equal(jobs[0].params.chunk_kb, 512);
});

test('identical images can be previewed but not written', async t => {
  const { $, change, select, click } = await boot(t, { offline: false, changes: 0 });
  await select();
  click('input[value="diff"]');
  change('diffBaseInput', image, 'input');
  $('btnComputeDiff').click();
  await flush();
  assert.equal($('btnStartFlash').disabled, true);
  assert.equal($('btnDryRun').disabled, false);
  assert.match($('runHint').textContent, /无需写入/);
});

test('hardware: warn on missing backup and disabled verification, require manual consent', async t => {
  const { $, select, jobs, emit, job } = await boot(t, { offline: false });
  await select();
  assert.equal($('optVerify').checked, true);
  $('optVerify').click();
  $('btnStartFlash').click();
  assert.match($('modalSummary').textContent, /已关闭/);
  assert.match($('backupWarning').textContent, /nflasha15.bin.*nflasha5.bin/);
  $('ackBackup').click();
  assert.equal($('btnModalConfirm').disabled, true);
  $('ackRisk').click();
  assert.equal($('btnModalConfirm').disabled, false);
  $('btnModalConfirm').click();
  await flush();
  assert.equal(jobs.length, 1);
  assert.equal(jobs[0].safety_ack.has_backup, true);
  assert.equal(jobs[0].params.verify, false);
  emit({ type: 'job_update', job: { ...job, state: 'succeeded', updated_at: 2, finished_at: 2,
    result: { image_sha256: sha, verify: false, bytes_written: 314572800 } } });
  assert.match($('jobResult').textContent, /未执行写后回读校验/);
  assert.ok($('jobResult').classList.contains('warning'));
  $('btnRestoreWbi').click();
  assert.equal($('ackBackup').checked, false);
  $('ackBackup').click();
  $('ackRisk').click();
  assert.equal($('btnModalConfirm').disabled, true);
  $('btnModalCancel').click();
  assert.equal(jobs.length, 1);
});
