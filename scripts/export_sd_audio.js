const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { ContentCatalog } = require('../src/content/content_manifest');

function exportSdAudio({ catalog, beacons, outputDir }) {
  const entries = catalog.manifest(beacons).artifacts;
  const invalid = entries.filter(entry => entry.audio_status !== 'ready' || !entry.sd_file);
  if (invalid.length) throw new Error(`Cần nghe và xác nhận WAV trước khi xuất: ${invalid.map(e => `${e.code} (${e.audio_status})`).join(', ')}`);
  if (fs.existsSync(outputDir) && fs.readdirSync(outputDir).length) throw new Error('Chọn thư mục xuất trống để tránh ghi đè file.');
  fs.mkdirSync(outputDir, { recursive: true });
  const lines = ['# 2Guide SD content versions v1: code|version|size_bytes'];
  for (const entry of entries) {
    const bytes = fs.readFileSync(path.join(catalog.audioDir, entry.audio_file));
    if (bytes.length !== entry.audio_size || crypto.createHash('sha256').update(bytes).digest('hex') !== entry.audio_sha256)
      throw new Error(`WAV ${entry.code} đã thay đổi trong lúc xuất. Chọn thư mục trống mới và thử lại.`);
    fs.writeFileSync(path.join(outputDir, entry.sd_file), bytes, { flag: 'wx' });
    lines.push(`${entry.code}|${entry.content_version}|${entry.audio_size}`);
  }
  fs.writeFileSync(path.join(outputDir, 'content_versions.txt'), lines.join('\n') + '\n', 'utf8');
  fs.writeFileSync(path.join(outputDir, 'content_manifest.json'), JSON.stringify({ schema_version: 1, artifacts: entries }, null, 2), 'utf8');
  return entries;
}

if (require.main === module) {
  const root = path.resolve(__dirname, '..');
  const outputArg = process.argv.indexOf('--output');
  if (outputArg < 0 || !process.argv[outputArg + 1]) {
    console.error('Usage: node scripts/export_sd_audio.js --output <empty-folder>'); process.exitCode = 1;
  } else {
    try {
      const catalog = new ContentCatalog({ audioDir: path.join(root, 'audio'), versionsPath: path.join(root, 'data/content_versions.json') });
      const entries = exportSdAudio({ catalog, beacons: JSON.parse(fs.readFileSync(path.join(root, 'data/beacons.json'), 'utf8')),
        outputDir: path.resolve(process.argv[outputArg + 1]) });
      console.log(`Đã xuất ${entries.length} WAV và manifest. Chép toàn bộ file trong thư mục xuất vào gốc thẻ SD.`);
    } catch (error) { console.error(error.message); process.exitCode = 1; }
  }
}
module.exports = { exportSdAudio };
