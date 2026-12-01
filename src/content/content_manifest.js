const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { SafeJsonStore } = require('../storage/safe_store');

function contentVersion(beacon) {
  return crypto.createHash('sha256').update(JSON.stringify({
    code: beacon.code, name: beacon.artifact_name,
    speaker: beacon.dialogue?.speaker || '', text: beacon.dialogue?.text || '', language: 'vi'
  })).digest('hex').slice(0, 16);
}

function validPcmWav(buffer) {
  if (buffer.length < 44 || buffer.toString('ascii', 0, 4) !== 'RIFF' || buffer.toString('ascii', 8, 12) !== 'WAVE') return false;
  let format = false, data = false;
  for (let pos = 12; pos + 8 <= buffer.length;) {
    const tag = buffer.toString('ascii', pos, pos + 4);
    const size = buffer.readUInt32LE(pos + 4);
    if (tag === 'fmt ') {
      if (size < 16 || pos + 24 > buffer.length) return false;
      const channels = buffer.readUInt16LE(pos + 10), bits = buffer.readUInt16LE(pos + 22), rate = buffer.readUInt32LE(pos + 12);
      if (buffer.readUInt16LE(pos + 8) !== 1 || ![1, 2].includes(channels) || ![8, 16, 24].includes(bits) || rate < 8000 || rate > 96000) return false;
      format = true;
    } else if (tag === 'data') data = size > 0 && pos + 8 + size <= buffer.length;
    if (format && data) return true;
    pos += 8 + size + (size & 1);
  }
  return false;
}

class ContentCatalog {
  constructor({ audioDir, versionsPath }) {
    this.audioDir = path.resolve(audioDir);
    this.store = new SafeJsonStore(versionsPath, { defaultData: { version: 1, audio: {} } });
  }

  audioInfo(beacon) {
    const filename = String(beacon.audio_file || '');
    if (!/^[\w.-]+\.wav$/i.test(filename)) return null;
    const file = path.join(this.audioDir, filename);
    try {
      const stat = fs.statSync(file);
      if (!stat.isFile() || stat.size < 44) return null;
      // Same-size replacements may retain identical filesystem timestamps.
      // Read the bytes for every version decision so old confirmation cannot survive.
      const bytes = fs.readFileSync(file);
      if (!validPcmWav(bytes)) return null;
      return { filename, file, size: bytes.length, sha256: crypto.createHash('sha256').update(bytes).digest('hex') };
    } catch { return null; }
  }

  manifest(beacons) {
    const confirmed = this.store.readSync().audio || {};
    return { schema_version: 1, replay_policy: 'once_per_visit', artifacts: beacons.map(beacon => {
      const version = contentVersion(beacon);
      const audio = this.audioInfo(beacon);
      const saved = confirmed[beacon.code];
      const ready = audio && saved?.content_version === version && saved?.sha256 === audio.sha256;
      const numeric = /^00[1-4]$/.test(String(beacon.code)) ? Number(beacon.code) : 0;
      return {
        code: beacon.code, artifact_name: beacon.artifact_name, content_version: version,
        sd_file: numeric > 0 ? `Beacon_${numeric}.wav` : null,
        audio_file: audio?.filename || null, audio_size: audio?.size || 0,
        audio_sha256: audio?.sha256 || null, audio_content_version: saved?.content_version || null,
        audio_status: !audio ? 'missing' : ready ? 'ready' : saved ? 'stale' : 'unverified',
        audio_url: audio ? `/audio/${encodeURIComponent(audio.filename)}` : null
      };
    }) };
  }

  confirmAudio(beacon, expectedVersion, expectedHash) {
    const version = contentVersion(beacon);
    const audio = this.audioInfo(beacon);
    if (!audio) throw Object.assign(new Error('Không có WAV hợp lệ để xác nhận.'), { statusCode: 409 });
    if (version !== expectedVersion || audio.sha256 !== expectedHash) {
      throw Object.assign(new Error('Nội dung hoặc WAV đã thay đổi. Tải lại rồi kiểm tra lại.'), { statusCode: 409 });
    }
    const data = this.store.readSync();
    data.audio ||= {};
    data.audio[beacon.code] = { content_version: version, sha256: audio.sha256, confirmed_at: new Date().toISOString() };
    this.store.writeSync(data);
    return this.manifest([beacon]).artifacts[0];
  }

  compareSd(beacons, localEntries) {
    const manifest = this.manifest(beacons);
    return manifest.artifacts.map(remote => {
      const local = (localEntries || []).find(entry => entry.code === remote.code);
      let status = 'unknown';
      if (local?.version) {
        status = local.version !== remote.content_version ? 'outdated' :
          local.file_size !== local.declared_size ? 'file_mismatch' :
          remote.audio_status !== 'ready' ? 'server_audio_unverified' :
          local.file_size !== remote.audio_size ? 'file_mismatch' : 'declared_current';
      }
      return { code: remote.code, artifact_name: remote.artifact_name, status,
        expected_version: remote.content_version, reported_version: local?.version || null,
        version_source: 'sd_manifest', server_audio_status: remote.audio_status };
    });
  }
}

module.exports = { ContentCatalog, contentVersion };
