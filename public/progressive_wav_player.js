/**
 * ProgressiveWavPlayer - Phát luồng WAV 16kHz/PCM trực tiếp qua Web Audio API
 * ngay khi byte PCM đầu tiên của Phần 1 về tới trình duyệt (KHÔNG phải chờ Phần 2..N hay EOF).
 */
(function (globalScope) {
  let sharedAudioCtx = null;
  let activeRunId = 0;
  let activeAbortController = null;
  let activeSources = new Set();
  let activeGainNode = null;
  let autoUnlockBound = false;

  function ensureAudioContext() {
    const AudioCtx = globalScope.AudioContext || globalScope.webkitAudioContext;
    if (!AudioCtx) return null;
    if (!sharedAudioCtx || sharedAudioCtx.state === 'closed') {
      sharedAudioCtx = new AudioCtx();
    }
    return sharedAudioCtx;
  }

  async function unlock() {
    try {
      const ctx = ensureAudioContext();
      if (!ctx) return null;
      if (ctx.state === 'suspended') {
        await ctx.resume();
      }
      return ctx;
    } catch {
      return null;
    }
  }

  function bindAutoUnlock() {
    if (autoUnlockBound || typeof document === 'undefined') return;
    autoUnlockBound = true;
    const onGesture = () => { unlock(); };
    document.addEventListener('pointerdown', onGesture, { passive: true });
    document.addEventListener('keydown', onGesture, { passive: true });
  }
  bindAutoUnlock();

  function stop() {
    activeRunId++;
    if (activeAbortController) {
      try { activeAbortController.abort(); } catch {}
      activeAbortController = null;
    }
    const oldSources = Array.from(activeSources);
    activeSources.clear();
    const oldGain = activeGainNode;
    activeGainNode = null;

    if (oldGain && sharedAudioCtx && sharedAudioCtx.state === 'running' && oldSources.length > 0) {
      try {
        const now = sharedAudioCtx.currentTime;
        oldGain.gain.cancelScheduledValues(now);
        oldGain.gain.setValueAtTime(oldGain.gain.value, now);
        oldGain.gain.linearRampToValueAtTime(0.0001, now + 0.02);
        setTimeout(() => {
          for (const src of oldSources) {
            try { src.onended = null; src.stop(0); } catch {}
            try { src.disconnect(); } catch {}
          }
          try { oldGain.disconnect(); } catch {}
        }, 28);
        return;
      } catch {}
    }

    for (const src of oldSources) {
      try { src.onended = null; src.stop(0); } catch {}
      try { src.disconnect(); } catch {}
    }
    if (oldGain) {
      try { oldGain.disconnect(); } catch {}
    }
  }

  function toSameOriginUrl(rawUrl) {
    try {
      const parsed = new URL(rawUrl, globalScope.location.href);
      if (
        parsed.origin === globalScope.location.origin ||
        parsed.pathname.startsWith('/audio-stream/') ||
        parsed.pathname.startsWith('/audio/')
      ) {
        return parsed.pathname + parsed.search;
      }
    } catch {}
    return rawUrl;
  }

  /**
   * Quét header RIFF/WAVE để lấy sampleRate, channels, bitsPerSample và vị trí bắt đầu chunk 'data'.
   * Trả về null nếu chưa nhận đủ byte header.
   */
  function parseWavHeader(buf) {
    if (!buf || buf.length < 44) return null;
    const view = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
    const riff = String.fromCharCode(buf[0], buf[1], buf[2], buf[3]);
    const wave = String.fromCharCode(buf[8], buf[9], buf[10], buf[11]);
    if (riff !== 'RIFF' || wave !== 'WAVE') {
      throw new Error('Invalid RIFF/WAVE header');
    }

    let channels = 1;
    let sampleRate = 16000;
    let bitsPerSample = 16;
    let offset = 12;

    while (offset + 8 <= buf.length) {
      const chunkId = String.fromCharCode(buf[offset], buf[offset + 1], buf[offset + 2], buf[offset + 3]);
      const chunkSize = view.getUint32(offset + 4, true);
      if (chunkId === 'fmt ') {
        if (offset + 8 + 16 > buf.length) return null;
        channels = Math.max(1, view.getUint16(offset + 10, true) || 1);
        sampleRate = Math.max(8000, view.getUint32(offset + 12, true) || 16000);
        bitsPerSample = view.getUint16(offset + 22, true) || 16;
      } else if (chunkId === 'data') {
        return {
          channels,
          sampleRate,
          bitsPerSample,
          dataOffset: offset + 8
        };
      }
      offset += 8 + chunkSize + (chunkSize % 2);
    }
    return null;
  }

  function appendUint8(a, b) {
    if (!a || a.length === 0) return b;
    if (!b || b.length === 0) return a;
    const out = new Uint8Array(a.length + b.length);
    out.set(a, 0);
    out.set(b, a.length);
    return out;
  }

  function fallbackToAudioElement(audioElement, streamUrl, onEnded) {
    if (!audioElement || !streamUrl) return;
    let finished = false;
    const finishOnce = () => {
      if (finished) return;
      finished = true;
      if (typeof onEnded === 'function') onEnded();
    };
    audioElement.onended = finishOnce;
    audioElement.onerror = finishOnce;
    audioElement.src = streamUrl;
    audioElement.play().catch(() => {});
  }

  /**
   * Phát stream .WAV trực tiếp từ byte đầu tiên; tự fallback sang thẻ <audio> nếu trình duyệt chặn autoplay.
   */
  async function playStream(streamUrl, options = {}) {
    const {
      audioElement = null,
      onFirstAudio = null,
      onEnded = null,
      onFallback = null
    } = options;

    stop();
    if (audioElement) {
      try { audioElement.pause(); } catch {}
    }

    const myRunId = activeRunId;
    const ctx = await unlock();
    const canStreamWebAudio = Boolean(
      ctx &&
      ctx.state === 'running' &&
      typeof globalScope.fetch === 'function' &&
      typeof globalScope.ReadableStream !== 'undefined'
    );

    if (!canStreamWebAudio) {
      if (typeof onFallback === 'function') onFallback('web_audio_locked');
      fallbackToAudioElement(audioElement, streamUrl, onEnded);
      return { mode: 'html_audio_fallback' };
    }

    const controller = new AbortController();
    activeAbortController = controller;
    const fetchUrl = toSameOriginUrl(streamUrl);

    try {
      const res = await globalScope.fetch(fetchUrl, {
        cache: 'no-store',
        signal: controller.signal
      });
      if (myRunId !== activeRunId) return { mode: 'aborted' };
      if (!res.ok || !res.body || typeof res.body.getReader !== 'function') {
        throw new Error(`HTTP ${res.status}`);
      }

      const runGain = ctx.createGain();
      runGain.gain.setValueAtTime(1.0, ctx.currentTime);
      runGain.connect(ctx.destination);
      activeGainNode = runGain;

      const reader = res.body.getReader();
      let headerInfo = null;
      let headerAccum = new Uint8Array(0);
      let pcmPending = new Uint8Array(0);
      // 40ms jitter cushion ban đầu: gần như tức thì nhưng chống vấp khi gói mạng rung nhẹ
      let nextPlayTime = ctx.currentTime + 0.04;
      let firedFirstAudio = false;
      let streamDone = false;

      const schedulePcmBlock = (pcmBytes, forceFlush = false) => {
        if (myRunId !== activeRunId || !headerInfo) return;
        const blockAlign = Math.max(2, headerInfo.channels * (headerInfo.bitsPerSample / 8));
        // Lô đầu 2048B (~64ms) để nổ tiếng siêu nhanh; các lô kế gom 8192B (~256ms) để mượt và giảm tối đa chuyển node
        const minBatch = firedFirstAudio ? 8192 : 2048;
        if (!forceFlush && pcmBytes.length < minBatch) return false;

        const usableBytes = pcmBytes.length - (pcmBytes.length % blockAlign);
        if (usableBytes <= 0) return false;

        const slice = pcmBytes.subarray(0, usableBytes);
        const tail = pcmBytes.subarray(usableBytes);
        pcmPending = tail.length > 0 ? new Uint8Array(tail) : new Uint8Array(0);

        const frameCount = Math.floor(usableBytes / blockAlign);
        if (frameCount <= 0) return true;

        const audioBuf = ctx.createBuffer(headerInfo.channels, frameCount, headerInfo.sampleRate);
        const view = new DataView(slice.buffer, slice.byteOffset, slice.byteLength);

        const safeMinStart = ctx.currentTime + 0.012;
        const recoveredFromUnderrun = firedFirstAudio && nextPlayTime < safeMinStart;
        const fadeFrames = (!firedFirstAudio || recoveredFromUnderrun)
          ? Math.min(Math.floor(headerInfo.sampleRate * 0.005), Math.floor(frameCount / 2))
          : 0;

        if (headerInfo.bitsPerSample === 16) {
          for (let ch = 0; ch < headerInfo.channels; ch++) {
            const chData = audioBuf.getChannelData(ch);
            for (let f = 0; f < frameCount; f++) {
              const sampleOff = (f * headerInfo.channels + ch) * 2;
              let val = view.getInt16(sampleOff, true) / 32768.0;
              if (fadeFrames > 0 && f < fadeFrames) {
                val *= f / fadeFrames;
              }
              chData[f] = val;
            }
          }
        }

        const src = ctx.createBufferSource();
        src.buffer = audioBuf;
        src.connect(runGain);
        activeSources.add(src);

        src.onended = () => {
          activeSources.delete(src);
          try { src.disconnect(); } catch {}
          if (myRunId === activeRunId && streamDone && activeSources.size === 0) {
            if (typeof onEnded === 'function') onEnded();
          }
        };

        if (recoveredFromUnderrun) {
          // Bù 55ms đệm khi mạng chập chờn để tránh vấp liên hoàn ở các gói kế tiếp
          nextPlayTime = ctx.currentTime + 0.055;
        } else if (nextPlayTime < safeMinStart) {
          nextPlayTime = safeMinStart;
        }
        src.start(nextPlayTime);
        nextPlayTime += audioBuf.duration;

        if (!firedFirstAudio) {
          firedFirstAudio = true;
          if (typeof onFirstAudio === 'function') onFirstAudio();
        }
        return true;
      };

      while (true) {
        const { done, value } = await reader.read();
        if (myRunId !== activeRunId) {
          try { await reader.cancel(); } catch {}
          return { mode: 'aborted' };
        }
        if (value && value.length > 0) {
          if (!headerInfo) {
            headerAccum = appendUint8(headerAccum, value);
            const parsed = parseWavHeader(headerAccum);
            if (parsed) {
              headerInfo = parsed;
              pcmPending = headerAccum.length > parsed.dataOffset
                ? new Uint8Array(headerAccum.subarray(parsed.dataOffset))
                : new Uint8Array(0);
              headerAccum = new Uint8Array(0);
              schedulePcmBlock(pcmPending, false);
            }
          } else {
            pcmPending = appendUint8(pcmPending, value);
            schedulePcmBlock(pcmPending, false);
          }
        }
        if (done) {
          streamDone = true;
          if (headerInfo && pcmPending.length > 0) {
            schedulePcmBlock(pcmPending, true);
          }
          if (activeSources.size === 0 && typeof onEnded === 'function' && myRunId === activeRunId) {
            onEnded();
          }
          break;
        }
      }

      return { mode: 'web_audio_stream' };
    } catch (err) {
      if (err && err.name === 'AbortError') {
        return { mode: 'aborted' };
      }
      if (myRunId !== activeRunId) return { mode: 'aborted' };
      if (typeof onFallback === 'function') onFallback(err?.message || 'stream_error');
      fallbackToAudioElement(audioElement, streamUrl, onEnded);
      return { mode: 'html_audio_fallback' };
    }
  }

  const exportedApi = {
    unlock,
    stop,
    playStream,
    parseWavHeader
  };
  globalScope.ProgressiveWavPlayer = exportedApi;
  if (typeof module !== 'undefined' && module.exports) {
    module.exports = exportedApi;
  }
})(typeof window !== 'undefined' ? window : globalThis);
