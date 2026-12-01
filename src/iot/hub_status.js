const PLAYBACK_STATES = new Set(['idle', 'playing', 'paused', 'recording', 'asking_ai', 'ai_reply', 'reply_ready', 'error']);

function validateHeartbeat(data) {
  const fail = message => ({ valid: false, error: message });
  if (!data || typeof data !== 'object' || Array.isArray(data)) return fail('Invalid heartbeat object');
  if (data.replay_policy !== undefined && !['once_per_visit', 'once_per_round'].includes(data.replay_policy)) return fail('Invalid replay_policy');
  if (data.narration_started_mask !== undefined && (!Number.isInteger(data.narration_started_mask) || data.narration_started_mask < 0 || data.narration_started_mask > 3)) return fail('Invalid narration_started_mask');
  if (data.playback_state !== undefined && !PLAYBACK_STATES.has(data.playback_state)) return fail('Invalid playback_state');
  if (data.sd_ready !== undefined && typeof data.sd_ready !== 'boolean') return fail('sd_ready must be boolean');
  if (data.last_error !== undefined && (typeof data.last_error !== 'string' || data.last_error.length > 200)) return fail('Invalid last_error');
  if (data.current_code !== undefined && (typeof data.current_code !== 'string' || !/^[\w-]{0,20}$/.test(data.current_code))) return fail('Invalid current_code');
  for (const [field, low, high] of [['wifi_rssi', -127, 0], ['free_heap', 0, 64 * 1024 * 1024]]) {
    if (data[field] !== undefined && (!Number.isInteger(data[field]) || data[field] < low || data[field] > high)) return fail(`Invalid ${field}`);
  }
  if (data.content_versions !== undefined) {
    if (!Array.isArray(data.content_versions) || data.content_versions.length > 32) return fail('Invalid content_versions');
    const codes = new Set();
    for (const entry of data.content_versions) {
      if (!entry || typeof entry.code !== 'string' || !/^[\w-]{1,20}$/.test(entry.code) || codes.has(entry.code) ||
          typeof entry.version !== 'string' || !/^[a-f0-9]{16}$/.test(entry.version) ||
          !Number.isSafeInteger(entry.file_size) || entry.file_size < 0 ||
          !Number.isSafeInteger(entry.declared_size) || entry.declared_size < 1) return fail('Invalid SD content version entry');
      codes.add(entry.code);
    }
  }
  return { valid: true };
}

module.exports = { validateHeartbeat };
