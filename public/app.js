/**
 * ESP32 BLE Tour Guide & Editorial Showcase Client App
 * Phong cách Editorial Di Sản (Chuẩn giao diện 2Guide Hỏa Lò)
 */

// Tự động chuyển sang HTTPS nếu đang truy cập qua IP trên trình duyệt để kích hoạt Microphone Web API
if (location.protocol === 'http:' && (location.hostname === '34.87.63.30' || location.hostname.endsWith('.sslip.io'))) {
  location.href = 'https://34.87.63.30.sslip.io' + location.pathname + location.search;
}

let currentBeacons = [];
const mainAudioPlayer = document.getElementById('mainAudioPlayer');
const voiceAudioPlayer = document.getElementById('voiceAudioPlayer');
let eventSource = null;
let lastRenderedVoiceTime = 0;
let lastRenderedBeaconTime = 0;
let latencyTimerInterval = null;
let pendingLocalAskUntil = 0;
let contentManifest = [];
let hubRefreshRunning = false;

function getBrowserDeviceId() {
  try {
    let id = sessionStorage.getItem('hl_browser_device_id');
    if (!id) {
      id = 'WEB_' + Math.random().toString(36).slice(2, 10).toUpperCase();
      sessionStorage.setItem('hl_browser_device_id', id);
    }
    return id;
  } catch (e) {
    return 'WEB_SESSION';
  }
}
const browserDeviceId = getBrowserDeviceId();

// Hình ảnh minh họa chuẩn phong cách triển lãm di sản (nền sepia/monochrome nghệ thuật)
const ARTIFACT_IMAGES = {
  '001': 'https://images.unsplash.com/photo-1599707367072-cd6ada2bc375?auto=format&fit=crop&w=700&q=80', // Trống Đồng / Cổ vật kim loại
  '002': 'https://images.unsplash.com/photo-1502082553048-f009c37129b9?auto=format&fit=crop&w=700&q=80', // Cây Bàng / Cây cổ thụ
  '003': 'https://images.unsplash.com/photo-1544816155-12df9643f363?auto=format&fit=crop&w=700&q=80', // Chuông đồng / Tháp chuông
  '004': 'https://images.unsplash.com/photo-1589829545856-d10d557cf95f?auto=format&fit=crop&w=700&q=80'  // Bảo kiếm / Cổ vật hoàng gia
};

const ARTIFACT_BADGES = {
  '001': 'P0 • BẢO VẬT QUỐC GIA',
  '002': 'P0 • HIỆN VẬT LỊCH SỬ',
  '003': 'P1 • DI SẢN CỐ ĐÔ',
  '004': 'P0 • CỔ VẬT HOÀNG GIA'
};

document.addEventListener('DOMContentLoaded', () => {
  initServerInfo();
  loadBeacons();
  connectSSE();
  initVoiceForm();
  refreshHubStatus();
  setInterval(refreshHubStatus, 5000);

  // Polling đồng bộ kép 1 giây / lần
  setInterval(syncServerState, 1000);
});

// 1. Khởi tạo IP LAN
async function initServerInfo() {
  try {
    const res = await fetch('/api/info');
    const data = await res.json();
    const primaryIp = data.primary_ip || window.location.hostname;
    const port = data.port || window.location.port;

    document.getElementById('navLanIp').innerText = `${primaryIp}:${port}`;
    document.getElementById('chipDeviceId').innerText = `ESP32 • HL-18`;

    document.getElementById('btnToggleLan').onclick = () => {
      const url = `http://${primaryIp}:${port}/api/ble-scan`;
      navigator.clipboard.writeText(url).then(() => {
        alert(`✓ Đã sao chép API Endpoint cho ESP32:\n${url}`);
      });
    };
  } catch (err) {}
}

// 2. Tải danh sách Beacons và Render thẻ
async function loadBeacons() {
  try {
    const res = await fetch('/api/beacons');
    const data = await res.json();
    currentBeacons = data.beacons || [];
    renderCards(currentBeacons);
    await loadContentManifest();
  } catch (err) {
    console.error('Lỗi tải beacons:', err);
  }
}

function renderCards(beacons) {
  const grid = document.getElementById('exhibitGrid');
  grid.innerHTML = '';

  document.getElementById('exhibitCounter').innerText = `${beacons.length} hiện vật đang hoạt động`;

  beacons.forEach(b => {
    const card = document.createElement('article');
    card.className = 'exhibit-card';
    card.id = `card_${b.code}`;
    card.setAttribute('data-code', b.code);

    const badgeText = ARTIFACT_BADGES[b.code] || `P0 • HIỆN VẬT ${b.code}`;
    const imgUrl = ARTIFACT_IMAGES[b.code] || 'https://images.unsplash.com/photo-1599707367072-cd6ada2bc375?auto=format&fit=crop&w=700&q=80';

    card.innerHTML = `
      <div class="card-media-wrap">
        <img src="${imgUrl}" alt="${b.artifact_name}" class="card-image" loading="lazy">
        <span class="card-badge-pill">${badgeText}</span>
        <span class="card-beacon-code">MÃ ${b.code}</span>
      </div>
      <div class="card-body">
        <h3 class="card-artifact-title">${b.artifact_name}</h3>
        <div class="card-location">📍 ${b.location || 'Khu trưng bày di tích'} • MAC: ${b.mac}</div>
        <div class="card-dialogue-box">
          <b style="color: var(--accent-terra);">${b.dialogue?.speaker || 'Thuyết Minh'}:</b><br>
          "${b.dialogue?.text || ''}"
        </div>
        <div class="card-actions-row">
          <button class="btn-card-trigger" onclick="triggerCode('${b.code}')">
            ⚡ Nhận Tín Hiệu (Mã ${b.code})
          </button>
          <button class="btn-card-edit" onclick="openEditModal('${b.code}')" title="Sửa mã hoặc kịch bản">
            ✏ Sửa Mã
          </button>
        </div>
      </div>
    `;
    grid.appendChild(card);
  });
}

// 3. Tìm kiếm hiện vật
function handleSearch(query) {
  const q = (query || '').toLowerCase().trim();
  if (!q) {
    renderCards(currentBeacons);
    return;
  }
  const filtered = currentBeacons.filter(b => 
    b.artifact_name.toLowerCase().includes(q) ||
    b.code.toLowerCase().includes(q) ||
    (b.location && b.location.toLowerCase().includes(q)) ||
    (b.dialogue?.text && b.dialogue.text.toLowerCase().includes(q))
  );
  renderCards(filtered);
}

// 4. Kết nối Realtime SSE
function connectSSE() {
  if (eventSource) eventSource.close();
  eventSource = new EventSource('/api/events');
  eventSource.addEventListener('DEVICE_STATUS', () => refreshHubStatus());
  eventSource.addEventListener('CONTENT_UPDATED', () => loadContentManifest());

  eventSource.addEventListener('VOICE_PROCESSING', (e) => {
    try {
      const data = JSON.parse(e.data);
      handleVoiceProcessingStart(data);
    } catch (err) {}
  });

  eventSource.addEventListener('BEACON_TRIGGERED', (e) => {
    try {
      const data = JSON.parse(e.data);
      handleBeaconTrigger(data);
    } catch (err) {}
  });

  eventSource.addEventListener('VOICE_RESPONSE', (e) => {
    try {
      const data = JSON.parse(e.data);
      if (Date.now() < pendingLocalAskUntil && data.device_id && data.device_id !== browserDeviceId) {
        return;
      }
      handleVoiceResponse(data);
    } catch (err) {}
  });

  eventSource.addEventListener('VOICE_CHUNK_READY', (e) => {
    try {
      const data = JSON.parse(e.data);
      handleVoiceChunkReady(data);
    } catch (err) {}
  });

  eventSource.addEventListener('BEACON_REARMED', (e) => {
    try {
      const data = JSON.parse(e.data);
      const badge = document.getElementById('latencyEval');
      if (badge && (!data.device_id || data.device_id === browserDeviceId)) {
        const label = data.all_beacons ? 'tất cả beacon' : `beacon ${(data.rearmed_beacons || []).join(', ')}`;
        badge.innerText = `🔓 Đã mở lại ${label} — đi lại gần sẽ tự phát`;
      }
    } catch (err) {}
  });

  eventSource.addEventListener('BEACONS_UPDATED', (e) => {
    try {
      const data = JSON.parse(e.data);
      currentBeacons = data.beacons;
      renderCards(currentBeacons);
      loadContentManifest();
    } catch (err) {}
  });

  eventSource.addEventListener('LANGUAGE_CHANGED', (e) => {
    try {
      const data = JSON.parse(e.data);
      const sel = document.getElementById('languageLockSelect');
      if (sel && data.locked_language && sel.value !== data.locked_language) {
        sel.value = data.locked_language;
      }
    } catch (err) {}
  });
}

// 5. Đồng bộ kép Polling /api/state mỗi giây
async function syncServerState() {
  try {
    const res = await fetch('/api/state');
    if (!res.ok) return;
    const state = await res.json();

    if (state.isVoiceProcessing) {
      handleVoiceProcessingStart({ question: state.voiceProcessingQuestion });
    }

    if (state.latestVoice && state.latestVoice.timestamp > lastRenderedVoiceTime) {
      lastRenderedVoiceTime = state.latestVoice.timestamp;
      handleVoiceResponse(state.latestVoice);
    }

    if (state.latestBeacon && state.latestBeacon.timestamp > lastRenderedBeaconTime) {
      lastRenderedBeaconTime = state.latestBeacon.timestamp;
      handleBeaconTrigger(state.latestBeacon);
    }
  } catch (e) {}
}

function handleVoiceProcessingStart(data) {
  if (latencyTimerInterval) clearInterval(latencyTimerInterval);
  const startTime = Date.now();
  const numElem = document.getElementById('latencyMs');
  const evalElem = document.getElementById('latencyEval');

  evalElem.innerText = '⏳ Đang đo thời gian... (Đang gọi KiemThu AI)';
  evalElem.style.background = '#F7EDE8';
  evalElem.style.color = '#8D3B1B';

  latencyTimerInterval = setInterval(() => {
    numElem.innerText = Date.now() - startTime;
  }, 40);
}

function handleBeaconTrigger(data) {
  if (data.timestamp && data.timestamp > lastRenderedBeaconTime) {
    lastRenderedBeaconTime = data.timestamp;
  }
  const code = data.code;
  document.querySelectorAll('.exhibit-card').forEach(c => c.classList.remove('active'));

  const targetCard = document.getElementById(`card_${code}`);
  if (targetCard) {
    targetCard.classList.add('active');
    if (data.dialogue?.text) {
      const dlgBox = targetCard.querySelector('.card-dialogue-box');
      if (dlgBox) {
        const langBadge = data.locked_language ? ` [${String(data.locked_language).toUpperCase()}]` : '';
        dlgBox.innerHTML = `<b style="color: var(--accent-terra);">${data.dialogue.speaker || 'Thuyết Minh'}${langBadge}:</b><br>"${data.dialogue.text}"`;
      }
    }
    targetCard.scrollIntoView({ behavior: 'smooth', block: 'nearest' });
  }

  const rawAudioUrl = data.audio?.wav_url || data.audio?.url;
  if (rawAudioUrl) {
    let safeAudioUrl = rawAudioUrl;
    try {
      const u = new URL(rawAudioUrl, window.location.href);
      if (u.pathname.startsWith('/audio-stream/') || u.pathname.startsWith('/audio/')) safeAudioUrl = u.pathname + u.search;
    } catch {}
    mainAudioPlayer.src = safeAudioUrl;
    mainAudioPlayer.play().catch(e => console.log('Autoplay audio notice:', e));
  }
}

async function triggerCode(code) {
  try {
    const langSelect = document.getElementById('languageLockSelect');
    const lockedLang = langSelect ? langSelect.value : 'vi';
    const res = await fetch('/api/ble-scan', {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'X-Language': lockedLang,
        'X-Device-Id': browserDeviceId
      },
      body: JSON.stringify({ code: code, device_id: browserDeviceId, language: lockedLang, force: true })
    });
    const data = await res.json();
    handleBeaconTrigger(data);
  } catch (err) {
    alert('Lỗi kích hoạt: ' + err.message);
  }
}

const DEFAULT_SAMPLE_BY_LANG = {
  vi: 'Ý nghĩa lịch sử của cây bàng đối với tù nhân Hỏa Lò?',
  en: 'What is the historical significance of the banyan tree to prisoners at Hoa Lo?',
  fr: 'Quelle est la signification historique du badamier pour les prisonniers de Hoa Lo ?',
  ja: 'ホアロー収容所のモモタマナの木は、政治囚にとってどのような歴史的意味がありましたか？',
  ko: '호아로 수용소의 반얀나무는 정치범들에게 어떤 역사적 의미가 있었나요?',
  zh: '火炉监狱里的古榄仁树对昔日的政治犯有着怎样的历史意义？'
};

function syncSampleInputForLang(lang) {
  const input = document.getElementById('voiceQuestionInput');
  if (!input) return;
  const cur = input.value.trim();
  const isDefaultSample = !cur || Object.values(DEFAULT_SAMPLE_BY_LANG).includes(cur);
  if (isDefaultSample && DEFAULT_SAMPLE_BY_LANG[lang]) {
    input.value = DEFAULT_SAMPLE_BY_LANG[lang];
  }
}

// 6. Xử lý Voice Query & Đo Độ Trễ
function initVoiceForm() {
  const langSelect = document.getElementById('languageLockSelect');
  if (langSelect) {
    fetch('/api/language').then(r => r.json()).then(d => {
      if (d && d.locked_language) {
        langSelect.value = d.locked_language;
        syncSampleInputForLang(d.locked_language);
      }
    }).catch(() => {});

    langSelect.onchange = async () => {
      syncSampleInputForLang(langSelect.value);
      try {
        await fetch('/api/language', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ language: langSelect.value })
        });
      } catch (e) {}
    };
  }

  const voiceInput = document.getElementById('voiceQuestionInput');
  const btnSendVoice = document.getElementById('btnSendVoiceQuestion');
  if (voiceInput && btnSendVoice) {
    voiceInput.addEventListener('keydown', (e) => {
      if (e.key === 'Enter' && !e.shiftKey) {
        e.preventDefault();
        btnSendVoice.click();
      }
    });
  }

  btnSendVoice.onclick = async () => {
    if (window.ProgressiveWavPlayer) window.ProgressiveWavPlayer.unlock();
    const code = document.getElementById('voiceCodeSelect').value;
    const question = document.getElementById('voiceQuestionInput').value.trim();
    const lockedLang = langSelect ? langSelect.value : 'vi';

    if (!question) {
      alert('Vui lòng nhập câu hỏi!');
      return;
    }

    const btn = document.getElementById('btnSendVoiceQuestion');
    btn.innerText = '⏳ Đang hỏi AI...';
    btn.disabled = true;

    const tEnd = Date.now();
    pendingLocalAskUntil = tEnd + 15000;
    handleVoiceProcessingStart({ question });

    const reqController = typeof AbortController !== 'undefined' ? new AbortController() : null;
    const reqTimer = reqController ? setTimeout(() => reqController.abort(), 40000) : null;
    try {
      const res = await fetch('/api/hub/ask', {
        method: 'POST',
        headers: {
          'Content-Type': 'application/json',
          'X-Language': lockedLang,
          'X-Device-Id': browserDeviceId
        },
        signal: reqController ? reqController.signal : undefined,
        body: JSON.stringify({
          device_id: browserDeviceId,
          code: code,
          language: lockedLang,
          voice_text: question,
          end_speech_time: tEnd
        })
      });
      const data = await res.json();
      if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
      handleVoiceResponse(data);
    } catch (err) {
      if (latencyTimerInterval) {
        clearInterval(latencyTimerInterval);
        latencyTimerInterval = null;
      }
      if (voiceAudioPlayer) {
        voiceAudioPlayer.pause();
      }
      const evalElem = document.getElementById('latencyEval');
      if (evalElem) {
        evalElem.innerText = err.name === 'AbortError'
          ? '⚠ Hết thời gian chờ phản hồi AI, bạn có thể thử hỏi lại'
          : '⚠ Lỗi kết nối Server, vui lòng thử lại';
        evalElem.style.background = '#FEF2F2';
        evalElem.style.color = '#B91C1C';
      }
      alert('Lỗi gửi câu hỏi: ' + err.message + '\n(Kiểm tra lại server node server.js đã bật chưa nhé!)');
    } finally {
      if (reqTimer) clearTimeout(reqTimer);
      pendingLocalAskUntil = 0;
      btn.innerText = '💬 Gửi Text';
      btn.disabled = false;
    }
  };

  // NÚT BẤM NÓI THU ÂM VÀ GỬI FILE .WAV (CHUẨN PCM 16KHZ MONO NHƯ ESP32)
  let mediaRecorder = null;
  let audioChunks = [];
  let isRecording = false;
  let isStartingRecording = false;
  let recSessionToken = 0;
  let startedThisGesture = false;
  let suppressNextClick = false;
  let activePointerId = null;
  const btnMic = document.getElementById('btnRecordMicWav');
  const btnPick = document.getElementById('btnPickWavFile');
  const fileInput = document.getElementById('wavFileInput');

  if (btnPick && fileInput) {
    btnPick.onclick = () => fileInput.click();
    fileInput.onchange = async (e) => {
      const file = e.target.files && e.target.files[0];
      if (!file) return;
      fileInput.value = '';
      await uploadWavFileToServer(file, file.type || 'audio/wav');
    };
  }

  let cachedMicStream = null;
  let micAudioCtx = null;
  let micAnalyser = null;
  let animVolumeFrame = null;
  let recordStartTime = 0;
  let pointerDownTime = 0;

  function hasLiveMicTrack(stream) {
    if (!stream || !stream.active) return false;
    const tracks = typeof stream.getAudioTracks === 'function' ? stream.getAudioTracks() : [];
    return tracks.some(t => t.readyState === 'live' && t.enabled !== false);
  }

  function resetMicButtonUI(label = '🎙️ Bấm Nói (Gửi File .WAV)', bg = '#991B1B') {
    if (!btnMic) return;
    btnMic.innerText = label;
    btnMic.style.background = bg;
  }

  function clearCachedMicStream() {
    if (cachedMicStream) {
      try { cachedMicStream.getTracks().forEach(t => t.stop()); } catch {}
      cachedMicStream = null;
    }
    micAnalyser = null;
    if (micAudioCtx) {
      try { micAudioCtx.close().catch(() => {}); } catch {}
      micAudioCtx = null;
    }
  }

  async function initMicStream() {
    if (hasLiveMicTrack(cachedMicStream)) {
      if (micAudioCtx && micAudioCtx.state === 'suspended') {
        micAudioCtx.resume().catch(() => {});
      }
      return cachedMicStream;
    }
    clearCachedMicStream();
    if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
      if (location.protocol !== 'https:' && location.hostname !== 'localhost' && location.hostname !== '127.0.0.1') {
        const httpsUrl = 'https://34.87.63.30.sslip.io' + location.pathname + location.search;
        alert('Trình duyệt (Chrome/Edge) chỉ cho phép truy cập Microphone trên kết nối HTTPS bảo mật.\n\nĐang tự động chuyển sang đường dẫn HTTPS:\n' + httpsUrl);
        location.href = httpsUrl;
        throw new Error('Đang chuyển hướng sang HTTPS...');
      }
      throw new Error('Trình duyệt không hỗ trợ hoặc chặn quyền truy cập Microphone.');
    }
    const stream = await navigator.mediaDevices.getUserMedia({
      audio: {
        echoCancellation: true,
        noiseSuppression: true,
        autoGainControl: true
      }
    });
    cachedMicStream = stream;
    stream.getAudioTracks().forEach((track) => {
      track.addEventListener('ended', () => {
        if (cachedMicStream === stream) clearCachedMicStream();
        if (isRecording) stopRecording();
      });
    });
    try {
      const AudioCtx = window.AudioContext || window.webkitAudioContext;
      micAudioCtx = new AudioCtx();
      const source = micAudioCtx.createMediaStreamSource(stream);
      micAnalyser = micAudioCtx.createAnalyser();
      micAnalyser.fftSize = 256;
      source.connect(micAnalyser);
    } catch (e) {}
    return stream;
  }

  function playMicBeepCue() {
    try {
      const AudioCtx = window.AudioContext || window.webkitAudioContext;
      const ctx = new AudioCtx();
      const osc = ctx.createOscillator();
      const gain = ctx.createGain();
      osc.type = 'sine';
      osc.frequency.setValueAtTime(880, ctx.currentTime);
      gain.gain.setValueAtTime(0.12, ctx.currentTime);
      gain.gain.exponentialRampToValueAtTime(0.001, ctx.currentTime + 0.08);
      osc.connect(gain);
      gain.connect(ctx.destination);
      osc.start();
      osc.stop(ctx.currentTime + 0.08);
      setTimeout(() => ctx.close().catch(() => {}), 150);
    } catch (e) {}
  }

  function releaseMicPointerCapture() {
    if (btnMic && activePointerId !== null && typeof btnMic.releasePointerCapture === 'function') {
      try {
        if (typeof btnMic.hasPointerCapture !== 'function' || btnMic.hasPointerCapture(activePointerId)) {
          btnMic.releasePointerCapture(activePointerId);
        }
      } catch {}
    }
    activePointerId = null;
    startedThisGesture = false;
  }

  async function startRecording() {
    if (isRecording || isStartingRecording) return;
    const myToken = ++recSessionToken;
    isStartingRecording = true;
    try {
      if (window.ProgressiveWavPlayer) window.ProgressiveWavPlayer.stop();
      if (voiceAudioPlayer) {
        try { voiceAudioPlayer.pause(); } catch {}
      }
      resetMicButtonUI('⏳ Đang bật Microphone...', '#B45309');
      const stream = await initMicStream();
      if (myToken !== recSessionToken) {
        return;
      }
      playMicBeepCue();

      audioChunks = [];
      mediaRecorder = new MediaRecorder(stream);
      const currentRecorder = mediaRecorder;
      currentRecorder.ondataavailable = e => { if (e.data && e.data.size > 0) audioChunks.push(e.data); };
      currentRecorder.onerror = () => {
        if (animVolumeFrame) { cancelAnimationFrame(animVolumeFrame); animVolumeFrame = null; }
        isRecording = false;
        releaseMicPointerCapture();
        resetMicButtonUI();
      };
      currentRecorder.onstop = async () => {
        if (animVolumeFrame) { cancelAnimationFrame(animVolumeFrame); animVolumeFrame = null; }
        const durationMs = Date.now() - recordStartTime;

        // Bỏ qua nếu bấm nhầm quá ngắn (< 300ms), giữ UI sạch để hỏi lại ngay lập tức!
        if (durationMs < 300 || audioChunks.length === 0) {
          const evalElem = document.getElementById('latencyEval');
          if (evalElem) {
            evalElem.innerText = '🎙️ Nhấn hoặc giữ lâu hơn (~0.5s) để nói câu hỏi';
            evalElem.style.background = '#F7EDE8';
            evalElem.style.color = '#8D3B1B';
          }
          return;
        }

        const rawMime = currentRecorder.mimeType || 'audio/webm';
        const rawBlob = new Blob(audioChunks, { type: rawMime });
        try {
          const wavBlob = await convertBlobToPcm16kWav(rawBlob);
          await uploadWavFileToServer(wavBlob, 'audio/wav');
        } catch (convErr) {
          console.warn('Chuyển PCM WAV fallback sang raw:', convErr);
          await uploadWavFileToServer(rawBlob, rawMime);
        }
      };

      currentRecorder.start(250); // Thu liên tục mỗi 250ms
      isRecording = true;
      recordStartTime = Date.now();
      btnMic.style.background = '#DC2626';

      function updateVolIndicator() {
        if (!isRecording) return;
        let volLevel = 0;
        if (micAnalyser) {
          const arr = new Uint8Array(micAnalyser.frequencyBinCount);
          micAnalyser.getByteFrequencyData(arr);
          let sum = 0;
          for (let i = 0; i < arr.length; i++) sum += arr[i];
          volLevel = Math.round((sum / arr.length) / 2.5); // 0-100
        }
        const sec = Math.floor((Date.now() - recordStartTime) / 1000);
        const bar = volLevel > 35 ? ' ▂▃▅▆▇' : (volLevel > 15 ? ' ▂▃▅' : ' ▂');
        btnMic.innerText = `🔴 [Đang nghe${bar}] (${sec}s) - Bấm Dừng`;
        animVolumeFrame = requestAnimationFrame(updateVolIndicator);
      }
      updateVolIndicator();

    } catch (err) {
      if (myToken === recSessionToken) {
        isRecording = false;
        releaseMicPointerCapture();
        resetMicButtonUI();
        alert('Không thể mở Microphone: ' + err.message);
      }
    } finally {
      if (myToken === recSessionToken) {
        isStartingRecording = false;
      }
    }
  }

  function stopRecording() {
    if (isStartingRecording && !isRecording) {
      recSessionToken++;
      isStartingRecording = false;
      releaseMicPointerCapture();
      resetMicButtonUI();
      return;
    }
    if (!isRecording) return;
    if (animVolumeFrame) { cancelAnimationFrame(animVolumeFrame); animVolumeFrame = null; }
    isRecording = false;
    releaseMicPointerCapture();
    resetMicButtonUI();
    try {
      if (mediaRecorder && mediaRecorder.state !== 'inactive') {
        mediaRecorder.stop();
      }
    } catch (err) {
      console.warn('MediaRecorder stop warning:', err.message);
    }
  }

  if (btnMic) {
    const handlePointerFinish = (e) => {
      if (activePointerId !== null && e.pointerId !== undefined && e.pointerId !== activePointerId) {
        return;
      }
      const wasStartingThis = startedThisGesture;
      const holdDuration = Date.now() - pointerDownTime;
      releaseMicPointerCapture();
      if (isStartingRecording && !isRecording && wasStartingThis && (e.type === 'pointercancel' || holdDuration >= 450)) {
        stopRecording();
        return;
      }
      // Giữ >= 450ms (Push-To-Talk) hoặc bị hủy chạm ngoài nút -> nhả tay là dừng & gửi ngay
      if (isRecording && wasStartingThis && (e.type === 'pointercancel' || holdDuration >= 450)) {
        stopRecording();
      }
    };

    window.addEventListener('pointerup', handlePointerFinish);
    window.addEventListener('pointercancel', handlePointerFinish);

    btnMic.onpointerdown = async (e) => {
      if (window.ProgressiveWavPlayer) window.ProgressiveWavPlayer.unlock();
      if (e.pointerType === 'mouse' && e.button !== 0) return;
      pointerDownTime = Date.now();
      suppressNextClick = true;

      if (isRecording || isStartingRecording) {
        startedThisGesture = false;
        stopRecording();
        return;
      }

      startedThisGesture = true;
      if (e.pointerId !== undefined && typeof btnMic.setPointerCapture === 'function') {
        activePointerId = e.pointerId;
        try { btnMic.setPointerCapture(e.pointerId); } catch {}
      }
      await startRecording();
    };

    btnMic.onclick = () => {
      if (suppressNextClick) {
        suppressNextClick = false;
        return;
      }
      if (isRecording || isStartingRecording) {
        stopRecording();
      } else {
        startRecording();
      }
    };
  }
}

async function convertBlobToPcm16kWav(blob) {
  const AudioCtx = window.AudioContext || window.webkitAudioContext;
  const ctx = new AudioCtx();
  try {
    const arrayBuf = await blob.arrayBuffer();
    const audioBuf = await ctx.decodeAudioData(arrayBuf);
    const srcData = audioBuf.getChannelData(0);
    const srcRate = audioBuf.sampleRate;
    const dstRate = 16000;
    const ratio = srcRate / dstRate;
    const dstLen = Math.max(1, Math.floor(srcData.length / ratio));

    // Quét biên độ cực đại để bù âm lượng an toàn (tránh crash maxVal is not defined và tránh chia cho 0!)
    let maxVal = 0;
    for (let i = 0; i < srcData.length; i++) {
      const absSample = Math.abs(srcData[i]);
      if (absSample > maxVal) maxVal = absSample;
    }
    // Giữ nguyên độ trung thực âm sắc tự nhiên của micro (chỉ bù âm nhẹ nếu cực kỳ nhỏ < 0.1, tuyệt đối không làm méo vỡ phụ âm "B", "Đ", "T")
    const gain = (maxVal > 0.001 && maxVal < 0.1) ? Math.min(2.0, 0.4 / maxVal) : 1.0;

    const samples = new Int16Array(dstLen);
    for (let i = 0; i < dstLen; i++) {
      const idx = Math.min(srcData.length - 1, Math.floor(i * ratio));
      const s = Math.max(-1, Math.min(1, srcData[idx] * gain));
      samples[i] = s < 0 ? s * 0x8000 : s * 0x7FFF;
    }
    const wavBuf = new ArrayBuffer(44 + samples.length * 2);
    const view = new DataView(wavBuf);
    const writeStr = (off, str) => { for (let i = 0; i < str.length; i++) view.setUint8(off + i, str.charCodeAt(i)); };
    writeStr(0, 'RIFF');
    view.setUint32(4, 36 + samples.length * 2, true);
    writeStr(8, 'WAVE');
    writeStr(12, 'fmt ');
    view.setUint32(16, 16, true);
    view.setUint16(20, 1, true);
    view.setUint16(22, 1, true);
    view.setUint32(24, dstRate, true);
    view.setUint32(28, dstRate * 2, true);
    view.setUint16(32, 2, true);
    view.setUint16(34, 16, true);
    writeStr(36, 'data');
    view.setUint32(40, samples.length * 2, true);
    let offset = 44;
    for (let i = 0; i < samples.length; i++, offset += 2) view.setInt16(offset, samples[i], true);
    return new Blob([wavBuf], { type: 'audio/wav' });
  } finally {
    ctx.close().catch(() => {});
  }
}

async function uploadWavFileToServer(blob, contentType = 'audio/wav') {
  const code = document.getElementById('voiceCodeSelect').value;
  const langSelect = document.getElementById('languageLockSelect');
  const lockedLang = langSelect ? langSelect.value : 'vi';
  const tEnd = Date.now();
  pendingLocalAskUntil = tEnd + 25000;
  handleVoiceProcessingStart({ question: 'Đang chuyển file .WAV lên Whisper STT...' });

  const reqController = typeof AbortController !== 'undefined' ? new AbortController() : null;
  const reqTimer = reqController ? setTimeout(() => reqController.abort(), 40000) : null;
  try {
    const res = await fetch(`/api/hub/ask?code=${encodeURIComponent(code)}&lang=${encodeURIComponent(lockedLang)}`, {
      method: 'POST',
      headers: {
        'Content-Type': contentType || 'audio/wav',
        'X-Artifact-Code': code,
        'X-Language': lockedLang,
        'X-Device-Id': browserDeviceId,
        'X-End-Speech-Time': tEnd.toString()
      },
      signal: reqController ? reqController.signal : undefined,
      body: blob
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
    handleVoiceResponse(data);
  } catch (err) {
    if (latencyTimerInterval) { clearInterval(latencyTimerInterval); latencyTimerInterval = null; }
    const evalElem = document.getElementById('latencyEval');
    if (evalElem) {
      evalElem.innerText = err.name === 'AbortError'
        ? '⚠ Hết thời gian chờ phản hồi AI, bạn có thể thử nói lại'
        : '⚠ Lỗi gửi giọng nói, vui lòng thử lại';
      evalElem.style.background = '#FEF2F2';
      evalElem.style.color = '#B91C1C';
    }
    alert('Lỗi gửi file .WAV: ' + err.message);
  } finally {
    if (reqTimer) clearTimeout(reqTimer);
    pendingLocalAskUntil = 0;
  }
}

let currentVoiceChunks = [];
let currentSingleAudioUrl = null;
let currentReplyId = null;
let singleAudioEnded = false;
let isReloadingSingleAudio = false;
let chunkStatusTimer = null;
let lastHandledVoiceKey = '';

function handleVoiceResponse(data) {
  // Chống gọi trùng 2 lần (SSE VOICE_RESPONSE + fetch JSON cùng 1 câu trả lời) gây ngắt/nạp lại luồng audio!
  const replyKey = `${data?.audio_wav_url || ''}|${data?.timestamp || ''}`;
  if (replyKey !== '|' && replyKey === lastHandledVoiceKey) {
    return;
  }
  lastHandledVoiceKey = replyKey;

  if (latencyTimerInterval) {
    clearInterval(latencyTimerInterval);
    latencyTimerInterval = null;
  }
  if (chunkStatusTimer) {
    clearInterval(chunkStatusTimer);
    chunkStatusTimer = null;
  }

  // Không ghi đè ngôn ngữ mà người dùng đang chọn trên trình duyệt này chỉ vì thiết bị khác vừa hỏi bằng ngôn ngữ khác!

  // Ghi nhận timestamp để polling /api/state mỗi 1s KHÔNG gọi đè lại câu trả lời đang phát!
  if (data.timestamp && data.timestamp > lastRenderedVoiceTime) {
    lastRenderedVoiceTime = data.timestamp;
  }

  if (data.action === 'REARM_NARRATION') {
    document.getElementById('latencyMs').innerText = '—';
    document.getElementById('latencyEval').innerText = `Server đã trả lệnh mở lượt nghe mới cho ${data.device_id}. Chờ beacon trên Hub.`;
    document.getElementById('voiceReplyBox').style.display = 'block';
    document.getElementById('erbSource').innerText = 'Điều khiển thuyết minh';
    document.getElementById('erbTimeTag').innerText = 'Chờ beacon';
    document.getElementById('voiceReplyText').innerText = `${data.transcribed_question || ''}\n\n${data.reply_text || ''}`;
    // This response controls the requesting Hub's SD round, never browser audio.
    return;
  }

  const ms = data.latency_measurement?.time_to_first_sound_ms || 0;
  document.getElementById('latencyMs').innerText = ms;

  const evalElem = document.getElementById('latencyEval');
  if (data.beacon_rearmed) {
    const label = data.all_beacons_rearmed ? 'tất cả beacon' : `beacon ${(data.rearmed_beacons || []).join(', ')}`;
    evalElem.innerText = `🔓 Đã mở lại ${label} (${ms}ms) — đi lại đúng điểm sẽ tự phát!`;
    evalElem.style.background = '#EBFDF2';
    evalElem.style.color = '#15803D';
  } else if (ms < 1000) {
    evalElem.innerText = `⚡ TIẾNG ĐẦU TIÊN VỀ TAI NGHE: ${ms}ms (< 1s - Siêu Tốc!)`;
    evalElem.style.background = '#EBFDF2';
    evalElem.style.color = '#15803D';
  } else {
    evalElem.innerText = `✓ Đã nhận tín hiệu (${ms}ms)`;
    evalElem.style.background = '#F7EDE8';
    evalElem.style.color = '#8D3B1B';
  }

  const bd = data.latency_measurement?.breakdown || {};
  document.getElementById('bdUpload').innerText = `${bd.upload_and_stt_ms || bd.upload_and_receive_ms || 0} ms`;
  document.getElementById('bdAi').innerText = `${bd.ai_thinking_ms || 0} ms`;
  document.getElementById('bdTts').innerText = `${bd.first_chunk_wav_ms || bd.tts_wav_synthesis_ms || 0} ms (1 file .WAV liền mạch)`;

  const replyBox = document.getElementById('voiceReplyBox');
  replyBox.style.display = 'block';
  document.getElementById('erbSource').innerText = `🧠 ${data.ai_source || 'KiemThu AI'}`;
  document.getElementById('erbTimeTag').innerText = ms < 1000 ? `⚡ ${ms} ms (< 1s)` : `⏱️ ${ms} ms`;
  const isWavInput = data.input_mode === 'ESP32_WAV_RECORDING';
  const qPrompt = data.transcribed_question
    ? (isWavInput ? `🎙️ Câu hỏi nhận dạng từ file .WAV: "${data.transcribed_question}"\n\n` : `💬 Câu hỏi: "${data.transcribed_question}"\n\n`)
    : '';
  document.getElementById('voiceReplyText').innerText = qPrompt + data.reply_text;

  // Luồng 1 FILE .WAV DUY NHẤT (Chunk 1 phát ngay, Chunk 2 nối thẳng vào cùng luồng PCM, không ngắt quãng!)
  let normalizedAudioUrl = data.audio_wav_url || null;
  if (normalizedAudioUrl) {
    try {
      const parsedUrl = new URL(normalizedAudioUrl, window.location.href);
      if (parsedUrl.pathname.startsWith('/audio-stream/') || parsedUrl.pathname.startsWith('/audio/')) {
        normalizedAudioUrl = parsedUrl.pathname + parsedUrl.search;
      }
    } catch {}
  }
  currentSingleAudioUrl = normalizedAudioUrl;
  currentReplyId = currentSingleAudioUrl ? currentSingleAudioUrl.split('/').pop().replace(/\.wav$/i, '') : null;
  singleAudioEnded = false;
  currentVoiceChunks = data.chunks && data.chunks.length > 0
    ? data.chunks.map(c => ({ ...c }))
    : [{ index: 1, text: data.spoken_audio_text || data.reply_text, status: 'ready', wav_url: currentSingleAudioUrl }];

  renderChunkProgressUI(currentVoiceChunks);

  // Phát ngay lập tức từ byte PCM đầu tiên qua Web Audio API (KHÔNG đợi Phần 2..N xong mới phát!), vẫn fallback <audio> nếu bị chặn autoplay
  if (currentSingleAudioUrl) {
    const onStreamDone = () => {
      singleAudioEnded = true;
      currentVoiceChunks.forEach(c => { c.status = 'ready'; });
      renderChunkProgressUI(currentVoiceChunks);
      // Nạp sẵn URL bản hoàn chỉnh vào <audio> để thanh điều khiển hiện đúng tổng thời lượng & tua được (chỉ nạp, không tự phát đè)
      try {
        isReloadingSingleAudio = true;
        const sep = currentSingleAudioUrl.includes('?') ? '&' : '?';
        voiceAudioPlayer.src = `${currentSingleAudioUrl}${sep}r=${Date.now()}`;
        setTimeout(() => { isReloadingSingleAudio = false; }, 150);
      } catch {}
    };

    if (window.ProgressiveWavPlayer) {
      voiceAudioPlayer.pause();
      voiceAudioPlayer.removeAttribute('src');
      voiceAudioPlayer.load();
      window.ProgressiveWavPlayer.playStream(currentSingleAudioUrl, {
        audioElement: voiceAudioPlayer,
        onEnded: onStreamDone
      });
    } else {
      isReloadingSingleAudio = true;
      voiceAudioPlayer.src = currentSingleAudioUrl;
      voiceAudioPlayer.play().catch(e => console.log('Autoplay block:', e)).finally(() => {
        setTimeout(() => { isReloadingSingleAudio = false; }, 150);
      });
      voiceAudioPlayer.onended = onStreamDone;
    }
  }

  // Fallback cập nhật badge trạng thái ghép file nếu SSE chưa đẩy kịp
  if (currentVoiceChunks.some(c => c.status !== 'ready')) {
    let tries = 0;
    chunkStatusTimer = setInterval(async () => {
      tries++;
      try {
        const stRes = await fetch('/api/state', { cache: 'no-store' });
        if (stRes.ok) {
          const st = await stRes.json();
          const latestChunks = st.latestVoice?.chunks;
          if (Array.isArray(latestChunks) && latestChunks.length === currentVoiceChunks.length) {
            let allDone = true;
            latestChunks.forEach((sc, idx) => {
              if (sc.status === 'ready') currentVoiceChunks[idx].status = 'ready';
              else allDone = false;
            });
            renderChunkProgressUI(currentVoiceChunks);
            if (allDone) {
              clearInterval(chunkStatusTimer);
              chunkStatusTimer = null;
            }
          }
        }
      } catch (e) {}
      if (tries >= 25 && chunkStatusTimer) {
        clearInterval(chunkStatusTimer);
        chunkStatusTimer = null;
      }
    }, 500);
  }
}

function replayAllChunksFromStart() {
  if (!currentSingleAudioUrl) return;
  if (window.ProgressiveWavPlayer) window.ProgressiveWavPlayer.stop();
  singleAudioEnded = false;
  isReloadingSingleAudio = true;
  // Nạp lại với ?r=timestamp để trình duyệt đọc bản file .WAV đã gộp hoàn chỉnh (có tổng thời lượng & thanh tua chuẩn xác!)
  const sep = currentSingleAudioUrl.includes('?') ? '&' : '?';
  voiceAudioPlayer.src = `${currentSingleAudioUrl}${sep}r=${Date.now()}`;
  voiceAudioPlayer.currentTime = 0;
  voiceAudioPlayer.play().catch(e => console.log('Autoplay block:', e)).finally(() => {
    setTimeout(() => { isReloadingSingleAudio = false; }, 150);
  });
  renderChunkProgressUI(currentVoiceChunks);
}

function renderChunkProgressUI(chunks) {
  let container = document.getElementById('voiceChunksContainer');
  if (!container) {
    const parent = document.querySelector('.erb-audio-row');
    if (parent) {
      container = document.createElement('div');
      container.id = 'voiceChunksContainer';
      container.className = 'chunks-timeline-wrap';
      parent.parentNode.insertBefore(container, parent);
    }
  }
  if (!container) return;

  const allMerged = chunks.every(c => c.status === 'ready');
  const statusSummary = allMerged
    ? (chunks.length > 1 ? `✓ Đã gộp trọn ${chunks.length} đoạn thành 1 file .WAV duy nhất (không ngắt quãng)` : '✓ 1 file .WAV liền mạch hoàn chỉnh')
    : `⚡ Đang đẩy liền mạch vào 1 file .WAV duy nhất...`;

  container.innerHTML = `
    <div style="display: flex; align-items: center; justify-content: space-between; flex-wrap: wrap; gap: 8px; margin-bottom: 8px;">
      <div style="font-size: 11px; font-weight: 800; color: ${allMerged ? '#15803D' : 'var(--accent-terra)'}; text-transform: uppercase;">
        ${statusSummary}
      </div>
      <button type="button" onclick="replayAllChunksFromStart()" style="background: #1A1816; color: #FFFFFF; border: none; border-radius: 9999px; padding: 4px 12px; font-size: 11px; font-weight: 700; cursor: pointer;">
        🔁 Nghe lại toàn bộ (1 file .WAV)
      </button>
    </div>
    <div class="chunks-badges-row" style="display: flex; gap: 8px; flex-wrap: wrap;">
      ${chunks.map((c, i) => {
        const isReady = c.status === 'ready';
        const bg = isReady ? '#EBFDF2' : '#FFFBEB';
        const color = isReady ? '#15803D' : '#B45309';
        const border = isReady ? '#86EFAC' : '#FDE68A';
        const label = isReady ? (i === 0 ? '✓ Đã phát ngay' : '✓ Đã nối liền mạch') : '⏳ Đang nối tiếp...';
        return `
          <span style="background: ${bg}; color: ${color}; border: 1px solid ${border}; border-radius: 9999px; padding: 4px 12px; font-size: 11px; font-weight: 700; display: inline-flex; align-items: center; gap: 5px;">
            <span>Phần ${c.index}: ${label}</span>
          </span>
        `;
      }).join('')}
    </div>
  `;
}

// Khi đã nghe hết luồng trực tiếp mà người dùng bấm nút Play ▶ ngay trên thanh <audio> -> tải bản file .WAV đã gộp hoàn chỉnh để nghe lại từ đầu!
voiceAudioPlayer.addEventListener('play', () => {
  if (!isReloadingSingleAudio && window.ProgressiveWavPlayer) {
    window.ProgressiveWavPlayer.stop();
  }
  if (!isReloadingSingleAudio && singleAudioEnded && currentSingleAudioUrl) {
    replayAllChunksFromStart();
  }
});

function handleVoiceChunkReady(chunkData) {
  if (currentReplyId && chunkData.reply_id && chunkData.reply_id !== currentReplyId) return;
  const target = currentVoiceChunks.find(c => c.index === chunkData.chunk_index);
  if (target) {
    target.status = 'ready';
  }
  renderChunkProgressUI(currentVoiceChunks);
}

// 7. Modal Sửa Mã
function openEditModal(code) {
  const item = currentBeacons.find(b => b.code === code);
  if (!item) return;

  document.getElementById('editTargetId').value = item.id;
  document.getElementById('editCode').value = item.code;
  document.getElementById('editMac').value = item.mac;
  document.getElementById('editName').value = item.artifact_name;
  document.getElementById('editSpeaker').value = item.dialogue?.speaker || 'Thuyết Minh';
  document.getElementById('editText').value = item.dialogue?.text || '';
  document.getElementById('editAdminKey').value = '';
  document.getElementById('editAudioVerified').checked = false;
  setEditFeedback('');
  renderEditAudioVersion();

  document.getElementById('editModal').classList.add('active');
}

function closeEditModal() {
  document.getElementById('editAdminKey').value = '';
  document.getElementById('editModal').classList.remove('active');
}

document.getElementById('editForm').onsubmit = async (e) => {
  e.preventDefault();
  const body = {
    id: document.getElementById('editTargetId').value,
    new_code: document.getElementById('editCode').value.trim(),
    mac: document.getElementById('editMac').value.trim(),
    artifact_name: document.getElementById('editName').value.trim(),
    speaker: document.getElementById('editSpeaker').value.trim(),
    text: document.getElementById('editText').value.trim()
  };
  const saveButton = document.getElementById('editSaveButton');
  saveButton.disabled = true;

  try {
    await adminPost('/api/beacons/update', body);
    await loadBeacons();
    document.getElementById('editAudioVerified').checked = false;
    setEditFeedback('Đã lưu. Nếu lời thuyết minh thay đổi, cần cập nhật và xác nhận lại WAV.');
  } catch (err) {
    setEditFeedback(err.message, true);
  } finally { saveButton.disabled = false; }
};

function setEditFeedback(message, error = false) {
  const output = document.getElementById('editFeedback');
  output.textContent = message;
  output.dataset.error = String(error);
}

async function adminPost(endpoint, body) {
  const key = document.getElementById('editAdminKey').value.trim();
  if (!key) throw new Error('Bạn cần nhập khóa quản trị để thực hiện thao tác này.');
  const response = await fetch(endpoint, { method: 'POST', headers: {
    'Content-Type': 'application/json', 'X-Admin-Key': key
  }, body: JSON.stringify(body) });
  const result = await response.json().catch(() => ({}));
  if (!response.ok) {
    const message = response.status === 401 ? 'Khóa quản trị không đúng.' :
      response.status === 503 ? 'Server chưa cấu hình khóa quản trị.' : result.error || `Không thể lưu (HTTP ${response.status}).`;
    throw new Error(message);
  }
  return result;
}

async function loadContentManifest() {
  try {
    const response = await fetch('/api/content/manifest', { cache: 'no-store' });
    if (!response.ok) throw new Error(`HTTP ${response.status}`);
    contentManifest = (await response.json()).artifacts || [];
    renderEditAudioVersion();
  } catch { document.getElementById('editAudioVersion').textContent = 'Chưa đọc được phiên bản âm thanh từ server.'; }
}

function renderEditAudioVersion() {
  const code = document.getElementById('editCode').value.trim();
  const artifact = contentManifest.find(item => item.code === code);
  const labels = { ready: 'WAV đã xác nhận', stale: 'WAV cần cập nhật/xác nhận lại', missing: 'Thiếu WAV', unverified: 'WAV chưa được xác nhận' };
  document.getElementById('editAudioVersion').textContent = artifact
    ? `${artifact.code} • ${labels[artifact.audio_status]} • phiên bản ${artifact.content_version}` : 'Chưa có phiên bản cho mã này.';
  document.getElementById('confirmAudioButton').disabled = !artifact?.audio_sha256;
}

document.getElementById('confirmAudioButton').onclick = async () => {
  const button = document.getElementById('confirmAudioButton');
  const artifact = contentManifest.find(item => item.code === document.getElementById('editCode').value.trim());
  if (!artifact || !document.getElementById('editAudioVerified').checked) {
    setEditFeedback('Hãy nghe WAV, kiểm tra nội dung và đánh dấu xác nhận trước.', true); return;
  }
  const saved = currentBeacons.find(item => item.id === document.getElementById('editTargetId').value);
  if (!saved || saved.code !== document.getElementById('editCode').value.trim() ||
      saved.artifact_name !== document.getElementById('editName').value.trim() ||
      (saved.dialogue?.text || '') !== document.getElementById('editText').value.trim() ||
      (saved.dialogue?.speaker || '') !== document.getElementById('editSpeaker').value.trim()) {
    setEditFeedback('Lưu các thay đổi nội dung trước khi xác nhận WAV.', true); return;
  }
  button.disabled = true;
  try {
    await adminPost('/api/beacons/confirm-audio', { code: artifact.code,
      expected_version: artifact.content_version, audio_sha256: artifact.audio_sha256, listened_and_verified: true });
    await loadContentManifest();
    setEditFeedback('Đã xác nhận WAV. Có thể xuất bộ SD từ server.');
  } catch (error) { setEditFeedback(error.message, true); }
  finally { button.disabled = false; }
};

async function refreshHubStatus() {
  if (hubRefreshRunning) return;
  hubRefreshRunning = true;
  try {
    const response = await fetch('/api/devices/health', { cache: 'no-store' });
    if (!response.ok) throw new Error(`HTTP ${response.status}`);
    const data = await response.json();
    renderHubStatus((data.devices || []).filter(device => device.last_heartbeat_at));
  } catch {
    document.getElementById('hubStatusMessage').textContent = 'Chưa tải được trạng thái thiết bị. Đang thử lại…';
  } finally { hubRefreshRunning = false; }
}

function renderHubStatus(devices) {
  const rows = document.getElementById('hubStatusRows');
  rows.replaceChildren();
  const activity = { idle: 'Chờ mốc', playing: 'Đang thuyết minh', paused: 'Tạm dừng', recording: 'Đang thu câu hỏi',
    asking_ai: 'Đang hỏi AI', ai_reply: 'Đang nghe AI', reply_ready: 'Phản hồi AI đã sẵn sàng', error: 'Cần kiểm tra', unknown: 'Chưa rõ' };
  const versionLabel = { unknown: 'Chưa có manifest SD', outdated: 'Nội dung SD cũ', file_mismatch: 'File SD không khớp kích thước',
    server_audio_unverified: 'WAV server chưa xác nhận', declared_current: 'Phiên bản khai báo khớp' };
  document.getElementById('hubStatusMessage').textContent = devices.length
    ? `${devices.length} thiết bị đã gửi heartbeat. Nút nghe trên trang phát âm thanh ở trình duyệt.` : 'Chưa nhận heartbeat từ Hub.';
  for (const device of devices) {
    const row = document.createElement('tr');
    const content = (device.content_status || []).map(item => `${item.code}: ${versionLabel[item.status] || 'Chưa rõ'}`).join('; ');
    const values = [device.device_id, device.status === 'OFFLINE' ? 'Mất kết nối' : device.status === 'DEGRADED' ? 'Có lỗi' : 'Đang kết nối',
      device.active_beacon_code || '—', activity[device.playback_state] || 'Chưa rõ', device.sd_ready === true ? 'Sẵn sàng' : device.sd_ready === false ? 'Chưa nhận thẻ' : 'Chưa rõ', content || 'Chưa có dữ liệu', device.stats?.lastError?.msg || '—'];
    for (const value of values) { const cell = document.createElement('td'); cell.textContent = value; row.appendChild(cell); }
    rows.appendChild(row);
  }
  const hub = devices.find(device => device.device_id === 'HL-18') || devices[0];
  document.getElementById('chipDeviceId').textContent = hub?.device_id || 'Chưa nhận heartbeat';
  document.getElementById('chipPlaybackState').textContent = !hub ? 'Chưa có dữ liệu' : hub.status === 'OFFLINE' ? 'Mất kết nối' : activity[hub.playback_state] || 'Đang kết nối';
  document.getElementById('deviceChip').dataset.online = String(Boolean(hub && hub.status !== 'OFFLINE'));
}
