const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { BleAndDeviceManager } = require('../src/iot/ble_manager');
const { ContentCatalog, contentVersion } = require('../src/content/content_manifest');
const { validateHeartbeat } = require('../src/iot/hub_status');
const { exportSdAudio } = require('../scripts/export_sd_audio');
const { wantsNarrationReplay } = require('../src/iot/narration_commands');

test('Voice replay command accepts explicit requests, rejects negation/history/questions', () => {
  for (const text of ['Tôi muốn nghe lại', 'nghe lại', 'Cho tôi nghe lại phần thuyết minh nhé!',
    'Bạn phát lại bài thuyết minh từ đầu giúp tôi.', 'thuyết minh lại', 'Minh muon nghe lai'])
    assert.equal(wantsNarrationReplay(text), true, text);
  for (const text of ['', 'Đừng phát lại', 'Tôi không muốn nghe lại', 'Không cần nghe lại',
    'Nếu tôi nói nghe lại thì sao?', 'Tại sao không nghe lại được?', 'Trống đồng được phát hiện khi nào?',
    'Hôm qua tôi muốn nghe lại', 'Ý nghĩa của câu "tôi muốn nghe lại" là gì?', 'Tôi muốn nghe lại lịch sử hình thành nhà tù'])
    assert.equal(wantsNarrationReplay(text), false, text);
  assert.equal(wantsNarrationReplay('nghe lại', 'en'), false);
});

function fixture() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'twoguide-sync-'));
  const manager = new BleAndDeviceManager({ calibrationPath: path.join(dir, 'cal.json') });
  const catalog = new ContentCatalog({ audioDir: dir, versionsPath: path.join(dir, 'versions.json') });
  const beacon = { id: 'a', code: '001', artifact_name: 'Vật 1', audio_file: 'one.wav', rssi_threshold: -80,
    cooldown_seconds: 45, dialogue: { text: 'Nội dung một.', speaker: 'Thuyết minh' } };
  const wav = Buffer.alloc(52);
  wav.write('RIFF'); wav.writeUInt32LE(44, 4); wav.write('WAVEfmt ', 8); wav.writeUInt32LE(16, 16);
  wav.writeUInt16LE(1, 20); wav.writeUInt16LE(1, 22); wav.writeUInt32LE(16000, 24);
  wav.writeUInt32LE(32000, 28); wav.writeUInt16LE(2, 32); wav.writeUInt16LE(16, 34);
  wav.write('data', 36); wav.writeUInt32LE(8, 40);
  fs.writeFileSync(path.join(dir, 'one.wav'), wav);
  return { dir, manager, catalog, beacon };
}

test('Continuous presence never loops after cooldown; explicit replay remains possible', t => {
  const { manager, beacon } = fixture();
  const original = Date.now;
  let now = 100000; Date.now = () => now; t.after(() => { Date.now = original; });
  const scan = () => manager.evaluateBleScan({ deviceId: 'A', beacon, rawRssi: -55 });
  assert.equal(scan().action, 'TRIGGER');
  for (let second = 1; second <= 60; second++) {
    now += 1000;
    assert.notEqual(scan().action, 'TRIGGER', `must not loop at ${second}s`);
  }
  assert.equal(manager.evaluateBleScan({ deviceId: 'A', beacon, rawRssi: -55, force: true }).action, 'TRIGGER');
  assert.equal(manager.evaluateBleScan({ deviceId: 'B', beacon, rawRssi: -55 }).action, 'TRIGGER');
  now += 4000; // No observation for the missing grace and short lock.
  assert.equal(scan().action, 'SKIP_COOLDOWN'); // Departure starts its own lock.
  for (let i = 0; i < 3; ++i) { now += 1000; scan(); }
  assert.equal(manager.getOrCreateDevice('A').activeBeaconId, 'a');
});

test('Weak/changing candidate loses stability; leaving and A-B-A are allowed', t => {
  const { manager, beacon: a } = fixture();
  const b = { ...a, id: 'b', code: '002' };
  const original = Date.now; let now = 100000;
  Date.now = () => now; t.after(() => { Date.now = original; });
  const scan = (beacon, rawRssi) => manager.evaluateBleScan({ deviceId: 'A', beacon, rawRssi });
  assert.equal(scan(a, -60).action, 'TRIGGER');
  now += 100; assert.equal(scan(b, -40).action, 'SKIP_STABILIZING');
  now += 100; scan(b, -115);
  now += 100; assert.equal(scan(b, -10).action, 'SKIP_STABILIZING');
  now += 100; assert.equal(scan(b, -10).action, 'TRIGGER');
  for (let i = 0; i < 4; ++i) { now += 1000; scan(b, -70); }
  let replayed = false;
  for (let i = 0; i < 8; ++i) { now += 100; if (scan(a, -10).action === 'TRIGGER') replayed = true; }
  assert.equal(replayed, true, 'returning to A is not locked for 45 seconds');
  assert.equal(scan(a, null).action, 'SKIP_NO_RSSI');
});

test('Content version, WAV replacement, confirmation concurrency and export failures', t => {
  const { dir, catalog, beacon } = fixture();
  const audioPath = path.join(dir, 'one.wav');
  const originalStat = fs.statSync, frozenStat = originalStat(audioPath);
  // Simulate unchanged metadata across rapid same-size WAV replacements.
  fs.statSync = (file, ...args) => file === audioPath ? frozenStat : originalStat(file, ...args);
  t.after(() => { fs.statSync = originalStat; });
  let entry = catalog.manifest([beacon]).artifacts[0];
  assert.equal(entry.audio_status, 'unverified');
  assert.throws(() => exportSdAudio({ catalog, beacons: [beacon], outputDir: path.join(dir, 'export') }), /xác nhận/);
  assert.throws(() => catalog.confirmAudio(beacon, 'old', entry.audio_sha256), /thay đổi/);
  catalog.confirmAudio(beacon, entry.content_version, entry.audio_sha256);
  assert.equal(catalog.manifest([beacon]).artifacts[0].audio_status, 'ready');
  const output = path.join(dir, 'export');
  exportSdAudio({ catalog, beacons: [beacon], outputDir: output });
  assert.equal(fs.readFileSync(path.join(output, 'Beacon_1.wav')).length, 52);
  assert.match(fs.readFileSync(path.join(output, 'content_versions.txt'), 'utf8'), new RegExp(`001\\|${contentVersion(beacon)}\\|52`));
  assert.throws(() => exportSdAudio({ catalog, beacons: [beacon], outputDir: output }), /trống/);
  const changed = { ...beacon, dialogue: { ...beacon.dialogue, text: 'Nội dung mới.' } };
  assert.notEqual(contentVersion(changed), contentVersion(beacon));
  assert.equal(catalog.manifest([changed]).artifacts[0].audio_status, 'stale');
  assert.throws(() => catalog.confirmAudio(changed, entry.content_version, entry.audio_sha256), /thay đổi/);
  const wav = fs.readFileSync(path.join(dir, 'one.wav')); wav[45] = 99;
  fs.writeFileSync(path.join(dir, 'one.wav'), wav);
  assert.equal(catalog.manifest([beacon]).artifacts[0].audio_status, 'stale');
  assert.throws(() => catalog.confirmAudio(beacon, entry.content_version, entry.audio_sha256), /thay đổi/);
  assert.equal(catalog.manifest([{ ...beacon, audio_file: '../outside.wav' }]).artifacts[0].audio_status, 'missing');
  assert.equal(catalog.manifest([{ ...beacon, code: '005' }]).artifacts[0].sd_file, null);
  fs.writeFileSync(path.join(dir, 'one.wav'), Buffer.alloc(60));
  assert.equal(catalog.manifest([beacon]).artifacts[0].audio_status, 'missing', 'a renamed/non-PCM WAV cannot be confirmed');
  assert.throws(() => catalog.confirmAudio(beacon, entry.content_version, entry.audio_sha256), /WAV hợp lệ/);
  fs.unlinkSync(path.join(dir, 'one.wav'));
  assert.equal(catalog.manifest([beacon]).artifacts[0].audio_status, 'missing');

  const race = fixture();
  const raceEntry = race.catalog.manifest([race.beacon]).artifacts[0];
  race.catalog.confirmAudio(race.beacon, raceEntry.content_version, raceEntry.audio_sha256);
  const realManifest = race.catalog.manifest.bind(race.catalog);
  race.catalog.manifest = beacons => {
    const manifest = realManifest(beacons);
    const file = path.join(race.dir, 'one.wav'), bytes = fs.readFileSync(file);
    bytes[45] ^= 1; fs.writeFileSync(file, bytes);
    return manifest;
  };
  const racedOutput = path.join(race.dir, 'export');
  assert.throws(() => exportSdAudio({ catalog: race.catalog, beacons: [race.beacon], outputDir: racedOutput }), /thay đổi trong lúc xuất/);
  assert.equal(fs.existsSync(path.join(racedOutput, 'content_versions.txt')), false, 'failed export must not declare versions');
});

test('Telemetry validation, isolation, manifest age and offline state', () => {
  const { manager, catalog, beacon } = fixture();
  const entry = catalog.manifest([beacon]).artifacts[0];
  catalog.confirmAudio(beacon, entry.content_version, entry.audio_sha256);
  const versions = [{ code: '001', version: entry.content_version, declared_size: 52, file_size: 52 }];
  assert.equal(validateHeartbeat({ playback_state: 'recording', sd_ready: true, content_versions: versions }).valid, true);
  for (const bad of [{ playback_state: 'run arbitrary' }, { sd_ready: 'true' }, { wifi_rssi: Infinity }, { free_heap: -1 },
    { replay_policy: 'anything' }, { narration_started_mask: 4 },
    { content_versions: [versions[0], versions[0]] }, { content_versions: [{ ...versions[0], version: '../bad' }] }])
    assert.equal(validateHeartbeat(bad).valid, false);
  assert.equal(catalog.compareSd([beacon], versions)[0].status, 'declared_current');
  assert.equal(catalog.compareSd([beacon], [])[0].status, 'unknown');
  assert.equal(catalog.compareSd([beacon], [{ ...versions[0], file_size: 0 }])[0].status, 'file_mismatch');
  const changed = { ...beacon, artifact_name: 'Tên mới' };
  assert.equal(catalog.compareSd([changed], versions)[0].status, 'outdated');
  manager.recordHeartbeat('A', { current_code: '001', playback_state: 'recording', sd_ready: true, content_status: catalog.compareSd([beacon], versions), last_error: 'SD_FAILED', replay_policy: 'once_per_round', narration_started_mask: 3 });
  manager.recordHeartbeat('A', { last_error: 'SD_FAILED' });
  manager.recordHeartbeat('B', { current_code: '002', playback_state: 'playing', sd_ready: false });
  assert.equal(manager.getDeviceHealthSnapshot('A').playback_state, 'recording');
  assert.equal(manager.getDeviceHealthSnapshot('A').replay_policy, 'once_per_round');
  assert.equal(manager.getDeviceHealthSnapshot('A').narration_started_mask, 3);
  assert.equal(manager.getDeviceHealthSnapshot('A').stats.errors, 1);
  assert.equal(manager.getDeviceHealthSnapshot('B').active_beacon_code, '002');
  manager.getOrCreateDevice('A').lastSeenAt -= manager.offlineThresholdMs + 1;
  assert.equal(manager.getDeviceHealthSnapshot('A').status, 'OFFLINE');
});
