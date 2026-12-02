const test = require('node:test');
const assert = require('node:assert/strict');
const http = require('node:http');

process.env.NODE_ENV = 'test';
process.env.KIEMTHU_IN_PROCESS = 'true';
process.env.GROQ_API_KEY = 'gsk_mock_stt_only_no_network';
process.env.ELEVENLABS_API_KEY = '';
process.env.TTS_PROVIDER = 'google';
const realFetch = global.fetch;
let sttCalls = 0, ttsCalls = 0;
global.fetch = async target => {
  assert.equal(String(target), 'https://api.groq.com/openai/v1/audio/transcriptions', 'no external network in this test');
  sttCalls++;
  return new Response(JSON.stringify({ text: 'Tôi muốn nghe lại' }), { status: 200 });
};
const { server, ttsEngine, deviceAuth } = require('../server');
const originalPcm = ttsEngine.synthesizeGooglePcmFull;
ttsEngine.synthesizeGooglePcmFull = async () => {
  ttsCalls++; return { pcm: Buffer.alloc(4000, 12), complete: true };
};
let port;
function readState() {
  return new Promise((resolve, reject) => {
    http.get(`http://127.0.0.1:${port}/api/state`, res => {
      const parts = [];
      res.on('data', part => parts.push(part));
      res.on('end', () => resolve(JSON.parse(Buffer.concat(parts).toString())));
    }).on('error', reject);
  });
}
function post(body, contentType, device, extraHeaders = {}) {
  return new Promise((resolve, reject) => {
    const req = http.request({ hostname: '127.0.0.1', port, path: '/api/hub/ask?code=001&lang=vi', method: 'POST',
      headers: { 'Content-Type': contentType, 'Content-Length': body.length, 'X-Device-Id': device, ...extraHeaders } }, res => {
      const parts = [];
      res.on('data', part => parts.push(part));
      res.on('end', () => resolve({ status: res.statusCode, data: JSON.parse(Buffer.concat(parts).toString()) }));
    });
    req.on('error', reject); req.end(body);
  });
}
function recordedWav(silent = false) {
  const bytes = 16000 * 2, wav = Buffer.alloc(44 + bytes);
  wav.write('RIFF'); wav.writeUInt32LE(36 + bytes, 4); wav.write('WAVEfmt ', 8); wav.writeUInt32LE(16, 16);
  wav.writeUInt16LE(1, 20); wav.writeUInt16LE(1, 22); wav.writeUInt32LE(16000, 24);
  wav.writeUInt32LE(32000, 28); wav.writeUInt16LE(2, 32); wav.writeUInt16LE(16, 34);
  wav.write('data', 36); wav.writeUInt32LE(bytes, 40);
  if (!silent) for (let i = 0; i < bytes / 2; ++i) wav.writeInt16LE(Math.round(6000 * Math.sin(i * Math.PI * 440 / 16000)), 44 + i * 2);
  return wav;
}
test.before(async () => {
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); port = server.address().port;
});
test.after(async () => {
  global.fetch = realFetch; ttsEngine.synthesizeGooglePcmFull = originalPcm;
  await new Promise(resolve => server.close(resolve));
});
test('Raw WAV -> STT -> default replay speaks walk-back guidance AND sends TwoGuide rearm_mask with no beacon side effect', async () => {
  const beforeBeacon = (await readState()).latestBeacon;
  const response = await post(recordedWav(), 'audio/wav', 'ROUND_RAW_A');
  assert.equal(response.status, 200);
  assert.equal(response.data.action, 'PLAY_VOICE_REPLY');
  assert.equal(response.data.beacon_rearmed, true);
  assert.equal(response.data.control_version, 1);
  assert.equal(response.data.device_id, 'ROUND_RAW_A');
  assert.equal(response.data.replay_scope, '001_002');
  assert.equal(response.data.replay_policy, 'once_per_round');
  assert.equal(response.data.rearm_mask, 15);
  assert.equal(response.data.transcribed_question, 'Tôi muốn nghe lại');
  assert.ok(response.data.audio_wav_url, 'Default mode speaks walk-back guidance WAV');
  assert.equal(sttCalls, 1); assert.ok(ttsCalls >= 1);
  assert.deepEqual((await readState()).latestBeacon, beforeBeacon, 'device must wait for its own fresh BLE observation');
});
test('Silent control mode (X-Control-Mode: silent-rearm) returns REARM_NARRATION with zero TTS calls', async () => {
  const beforeTts = ttsCalls;
  const body = Buffer.from(JSON.stringify({ voice_text: 'Mở cho tôi nghe ở cây bàng hỏa lò', language: 'vi' }));
  const response = await post(body, 'application/json', 'ROUND_SILENT_CTRL', { 'X-Control-Mode': 'silent-rearm' });
  assert.equal(response.status, 200);
  assert.equal(response.data.action, 'REARM_NARRATION');
  assert.equal(response.data.control_version, 1);
  assert.equal(response.data.device_id, 'ROUND_SILENT_CTRL');
  assert.equal(response.data.beacon_rearmed, true);
  assert.equal(response.data.rearm_mask, 2);
  assert.equal(response.data.audio_wav_url, undefined);
  assert.equal(ttsCalls, beforeTts, 'Silent control mode must not invoke TTS');
});
test('Replay command is scoped to the requester; registered unauthorized device is rejected', async () => {
  const body = Buffer.from(JSON.stringify({ voice_text: 'Cho tôi nghe lại', language: 'vi' }));
  const response = await post(body, 'application/json', 'ROUND_JSON_B');
  assert.equal(response.data.beacon_rearmed, true);
  assert.equal(response.data.device_id, 'ROUND_JSON_B');
  deviceAuth.state.keys.ROUND_DENIED = { status: 'active', tokenHash: deviceAuth.hashToken('mock-round-token') };
  try {
    const denied = await post(body, 'application/json', 'ROUND_DENIED');
    assert.equal(denied.status, 401); assert.notEqual(denied.data.beacon_rearmed, true);
  } finally { delete deviceAuth.state.keys.ROUND_DENIED; }
});
test('Silent WAV never resets the round or sends a replay command', async () => {
  const beforeStt = sttCalls;
  const response = await post(recordedWav(true), 'audio/wav', 'ROUND_SILENT');
  assert.equal(response.status, 200);
  assert.equal(response.data.action, 'PLAY_VOICE_REPLY');
  assert.equal(response.data.beacon_rearmed, false);
  assert.equal(sttCalls, beforeStt);
});
