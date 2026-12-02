/**
 * =========================================================================================
 * 🎙️ MULTILINGUAL SPEECH NORMALIZER & PLUGGABLE TTS ENGINE (ELEVENLABS + GOOGLE FALLBACK)
 * =========================================================================================
 * - Chuẩn hóa văn bản sang dạng ĐỌC TỰ NHIÊN trên cả 6 ngôn ngữ (VI / EN / FR / JA / KO / ZH):
 *   + Bảo toàn dấu ngắt câu CJK (。、，！？) để giọng Nhật/Trung/Hàn nghỉ nhịp tự nhiên.
 *   + Đọc chuẩn tiền tệ (VNĐ/VND), ngày tháng (17/6/1930), khung giờ (8:00-17:00), đơn vị (kg/m/m²/%).
 *   + Chuyển mũi tên lộ trình (➡️) sang từ nối bản ngữ đúng ngôn ngữ đang nói.
 * - Hỗ trợ cắm-là-chạy ElevenLabs API v1 (ưu tiên `eleven_flash_v2_5` độ trễ ~75ms hoặc `eleven_multilingual_v2`):
 *   + Hỗ trợ định dạng gốc `pcm_16000` (0ms giải mã FFmpeg, truyền thẳng ESP32 WAV 16kHz Mono!).
 *   + Tự động chuyển sang `mp3_44100_128` + FFmpeg RAM decode nếu gói ElevenLabs Free/Starter không mở PCM.
 *   + Tự động hạ cấp mượt sang Google TTS Keep-Alive khi chưa cấu hình API key hoặc khi chạm quota/lỗi mạng.
 * =========================================================================================
 */

const https = require('https');
const crypto = require('crypto');
const fs = require('fs');
const path = require('path');

const ELEVENLABS_HOST = 'api.elevenlabs.io';

// Cấu hình mặc định tối ưu cho hướng dẫn viên bảo tàng đa ngôn ngữ
// eleven_v3: Model flagship 70+ ngôn ngữ — giữ CHUẨN 100% 6 thanh điệu tiếng Việt (Hỏa Lò, kiết lỵ, lở loét, quản bút, hốc cây)
// (eleven_flash_v2_5 nhanh hơn nhưng hay rớt dấu hỏi/ngã tiếng Việt như "Hỏa Lò" -> "Hoa Lò/Họa Lọ")
const DEFAULT_ELEVENLABS_MODEL = 'eleven_v3';
// Giọng đọc mặc định do dự án chọn (có thể ghi đè qua ENV theo từng ngôn ngữ)
const DEFAULT_VOICE_ID = 'ArosID24mP18TEiQpNhs';
// Giọng premade dự phòng khi tài khoản ElevenLabs đang ở gói Free (gói Free chặn Library Voice -> HTTP 402 paid_plan_required)
const DEFAULT_FALLBACK_PREMADE_VOICE_ID = 'EXAVITQu4vr4xnSDxMaL'; // Sarah — trầm ấm, hỗ trợ cả gói Free & 32 ngôn ngữ
const DEFAULT_ELEVENLABS_SPEED = 1.05; // Tốc độ trên trung bình một chút (+5%): gọn gàng, tự nhiên, giữ tròn vành rõ chữ cả 6 thanh điệu tiếng Việt
const DEFAULT_ELEVENLABS_LATENCY_OPT = 0; // Dùng cho flash/turbo v2.5 (eleven_v3 KHÔNG gửi tham số này theo chuẩn API ElevenLabs)

function isElevenV3Model(modelId) {
  return /^eleven_v3/i.test(String(modelId || '').trim());
}

function snapV3Stability(value) {
  const n = Number(value);
  if (!Number.isFinite(n)) return 0.5;
  if (n < 0.25) return 0.0;
  if (n < 0.75) return 0.5;
  return 1.0;
}

const MONTH_NAMES = {
  en: ['', 'January', 'February', 'March', 'April', 'May', 'June', 'July', 'August', 'September', 'October', 'November', 'December'],
  fr: ['', 'janvier', 'février', 'mars', 'avril', 'mai', 'juin', 'juillet', 'août', 'septembre', 'octobre', 'novembre', 'décembre']
};

const SPOKEN_CONNECTORS = {
  vi: { arrow: ', tiếp theo tới ', perPerson: ' một người', perTicket: ' một vé', perTurn: ' một lượt', plus: ' cộng ', and: ' và ', percent: ' phần trăm', to: ' đến ' },
  en: { arrow: ', then ', perPerson: ' per person', perTicket: ' per ticket', perTurn: ' per visit', plus: ' plus ', and: ' and ', percent: ' percent', to: ' to ' },
  fr: { arrow: ', puis ', perPerson: ' par personne', perTicket: ' par billet', perTurn: ' par visite', plus: ' plus ', and: ' et ', percent: ' pour cent', to: ' à ' },
  ja: { arrow: '、続いて', perPerson: '（1名様あたり）', perTicket: '（1枚あたり）', perTurn: '（1回あたり）', plus: 'プラス', and: 'と', percent: 'パーセント', to: 'から' },
  ko: { arrow: ', 이어서 ', perPerson: ' 1인당', perTicket: ' 1매당', perTurn: ' 1회당', plus: ' 플러스 ', and: ' 및 ', percent: ' 퍼센트', to: '에서 ' },
  zh: { arrow: '，接着前往', perPerson: '每人', perTicket: '每张票', perTurn: '每次', plus: '加', and: '和', percent: '百分之', to: '至' }
};

function normalizeLang(lang) {
  const code = String(lang || 'vi').toLowerCase().trim().split(/[-_]/)[0];
  return SPOKEN_CONNECTORS[code] ? code : 'vi';
}

function formatSpokenDate(dayStr, monthStr, yearStr, lang) {
  const d = parseInt(dayStr, 10);
  const m = parseInt(monthStr, 10);
  const y = parseInt(yearStr, 10);
  if (isNaN(d) || isNaN(m) || isNaN(y) || m < 1 || m > 12 || d < 1 || d > 31) {
    return `${dayStr}/${monthStr}/${yearStr}`;
  }
  switch (lang) {
    case 'vi': return `ngày ${d} tháng ${m} năm ${y}`;
    case 'en': return `${MONTH_NAMES.en[m]} ${d}, ${y}`;
    case 'fr': return `${d === 1 ? '1er' : d} ${MONTH_NAMES.fr[m]} ${y}`;
    case 'ja': return `${y}年${m}月${d}日`;
    case 'ko': return `${y}년 ${m}월 ${d}일`;
    case 'zh': return `${y}年${m}月${d}日`;
    default: return `${dayStr}/${monthStr}/${yearStr}`;
  }
}

function formatSpokenTimeRange(h1, m1, h2, m2, lang) {
  const hh1 = parseInt(h1, 10);
  const mm1 = parseInt(m1, 10);
  const hh2 = parseInt(h2, 10);
  const mm2 = parseInt(m2, 10);
  const t1Vi = mm1 ? `${hh1} giờ ${mm1}` : `${hh1} giờ`;
  const t2Vi = mm2 ? `${hh2} giờ ${mm2}` : `${hh2} giờ`;
  switch (lang) {
    case 'vi': return `${t1Vi} đến ${t2Vi}`;
    case 'en': {
      const fmt12 = (h, m) => {
        const ampm = h >= 12 ? 'PM' : 'AM';
        const h12 = h % 12 === 0 ? 12 : h % 12;
        return m ? `${h12}:${String(m).padStart(2, '0')} ${ampm}` : `${h12} ${ampm}`;
      };
      return `${fmt12(hh1, mm1)} to ${fmt12(hh2, mm2)}`;
    }
    case 'fr': {
      const f = (h, m) => m ? `${h} heures ${m}` : `${h} heures`;
      return `${f(hh1, mm1)} à ${f(hh2, mm2)}`;
    }
    case 'ja': {
      const f = (h, m) => m ? `${h}時${m}分` : `${h}時`;
      return `${f(hh1, mm1)}から${f(hh2, mm2)}`;
    }
    case 'ko': {
      const f = (h, m) => m ? `${h}시 ${m}분` : `${h}시`;
      return `${f(hh1, mm1)}부터 ${f(hh2, mm2)}까지`;
    }
    case 'zh': {
      const f = (h, m) => m ? `${h}点${m}分` : `${h}点`;
      return `${f(hh1, mm1)}至${f(hh2, mm2)}`;
    }
    default: return `${h1}:${m1} - ${h2}:${m2}`;
  }
}

function formatSpokenCurrency(numRaw, lang) {
  const cleanNum = String(numRaw).replace(/[.,\s]/g, '');
  const val = parseInt(cleanNum, 10);
  if (isNaN(val)) return numRaw;
  switch (lang) {
    case 'vi': return `${val.toLocaleString('de-DE')} đồng`;
    case 'en': return `${val.toLocaleString('en-US')} Vietnamese dong`;
    case 'fr': return `${val.toLocaleString('fr-FR').replace(/\u202f|\u00a0/g, ' ')} dongs vietnamiens`;
    case 'ja': return `${val.toLocaleString('en-US')}ベトナムドン`;
    case 'ko': return `${val.toLocaleString('en-US')} 베트남 동`;
    case 'zh': return `${val.toLocaleString('en-US')}越南盾`;
    default: return `${numRaw} VND`;
  }
}

/**
 * Chuẩn hóa văn bản trả lời thành dạng phát âm tự nhiên theo ĐÚNG ngôn ngữ (VI/EN/FR/JA/KO/ZH).
 * Bảo toàn dấu câu Latin lẫn CJK (。、，！？；：) để giọng đọc có nhịp ngắt hơi tự nhiên!
 */
function sanitizeTextForSpeech(text, lang = 'vi') {
  if (!text) return '';
  const code = normalizeLang(lang);
  const conn = SPOKEN_CONNECTORS[code];
  let s = String(text);

  // 1. Chuyển mũi tên lộ trình sang từ nối bản ngữ
  s = s.replace(/\s*(?:➡️|→|➡)\s*/g, conn.arrow);

  // 2. Loại bỏ Markdown links & format kỹ thuật
  s = s.replace(/\[([^\]]+)\]\([^)]+\)/g, '$1');
  s = s.replace(/[*_#`~]/g, ' ');
  s = s.replace(/(?:^|\s)\d+\)\s+/g, code === 'ja' || code === 'zh' ? '、' : ', ');

  // 3. Số quyết định hành chính (21/2021/QĐ-UBND) -> đọc mượt
  s = s.replace(/\b(\d+)\/(\d{4})\/QĐ-UBND\b/gi, (_, num, yr) => {
    if (code === 'vi') return `${num} năm ${yr} của Ủy ban nhân dân`;
    if (code === 'en') return `${num} of ${yr}`;
    if (code === 'fr') return `${num} de ${yr}`;
    if (code === 'ja') return `${yr}年第${num}号`;
    if (code === 'ko') return `${yr}년 제${num}호`;
    return `${yr}年第${num}号`;
  });

  // 4. Ngày tháng dạng dd/mm/yyyy (17/6/1930, 24/12/1951...)
  s = s.replace(/(?:ngày\s+)?\b(\d{1,2})\/(\d{1,2})\/(18\d{2}|19\d{2}|20\d{2})\b/gi, (_, d, m, y) => formatSpokenDate(d, m, y, code));

  // 5. Khung giờ dạng 8:00–17:00 hoặc 8:00 - 17:00, VÀ mốc giờ đơn lẻ (17:00, 19:00, 16:15)
  s = s.replace(/\b(\d{1,2}):(\d{2})\s*(?:[-–—~]|đến|to|à)\s*(\d{1,2}):(\d{2})\b/gi, (_, h1, m1, h2, m2) => formatSpokenTimeRange(h1, m1, h2, m2, code));
  s = s.replace(/\b(\d{1,2}):(\d{2})\b/g, (_, hStr, mStr) => {
    const hh = parseInt(hStr, 10);
    const mm = parseInt(mStr, 10);
    if (isNaN(hh) || isNaN(mm) || hh > 23 || mm > 59) return `${hStr}:${mStr}`;
    switch (code) {
      case 'vi': return mm ? `${hh} giờ ${mm}` : `${hh} giờ`;
      case 'en': {
        const ampm = hh >= 12 ? 'PM' : 'AM';
        const h12 = hh % 12 === 0 ? 12 : hh % 12;
        return mm ? `${h12}:${String(mm).padStart(2, '0')} ${ampm}` : `${h12} ${ampm}`;
      }
      case 'fr': return mm ? `${hh} heures ${mm}` : `${hh} heures`;
      case 'ja': return mm ? `${hh}時${mm}分` : `${hh}時`;
      case 'ko': return mm ? `${hh}시 ${mm}분` : `${hh}시`;
      case 'zh': return mm ? `${hh}点${mm}分` : `${hh}点`;
      default: return `${hStr}:${mStr}`;
    }
  });

  // 6. Tiền tệ VNĐ / VND (50.000 VNĐ, 25,000 VND, 399.000 - 499.000 VNĐ) — hỗ trợ cả dấu câu Latin lẫn CJK (。、，！？)!
  s = s.replace(/(?<!\d)(\d{1,3}(?:[.,]\d{3})+)\s*[-–—]\s*(\d{1,3}(?:[.,]\d{3})+)\s*(?:VNĐ|VND|đồng)(?=[\s.,?!;:)/。、，！？；：]|$)/gi, (_, a, b) => {
    const cleanA = parseInt(a.replace(/[.,]/g, ''), 10);
    const aStr = code === 'vi' ? cleanA.toLocaleString('de-DE') : cleanA.toLocaleString('en-US');
    return `${aStr}${conn.to}${formatSpokenCurrency(b, code)}`;
  });
  s = s.replace(/(?<!\d)(\d{1,3}(?:[.,]\d{3})+)\s*(?:VNĐ|VND)(?=[\s.,?!;:)/。、，！？；：]|$)/gi, (_, n) => formatSpokenCurrency(n, code));

  // 7. Đơn vị đo phổ biến trong thuyết minh di tích (km, kg, m², m) — hỗ trợ cả dấu ngã Nhật 〜 & hậu tố CJK/Hàn (です/입니다)
  s = s.replace(/(\d+(?:[.,]\d+)?)\s*[-–—〜~]\s*(\d+(?:[.,]\d+)?)\s*km(?=[^a-zA-Z]|$)/gi, (_, a, b) => {
    if (code === 'vi') return `${a} đến ${b} ki-lô-mét`;
    if (code === 'en') return `${a} to ${b} kilometers`;
    if (code === 'fr') return `${a} à ${b} kilomètres`;
    if (code === 'ja') return `${a}から${b}キロメートル`;
    if (code === 'ko') return `${a}에서 ${b}킬로미터`;
    return `${a}至${b}公里`;
  });
  s = s.replace(/(\d+(?:[.,]\d+)?)\s*km(?=[^a-zA-Z]|$)/gi, (_, a) => {
    if (code === 'vi') return `${a} ki-lô-mét`;
    if (code === 'en') return `${a} kilometers`;
    if (code === 'fr') return `${a} kilomètres`;
    if (code === 'ja') return `${a}キロメートル`;
    if (code === 'ko') return `${a}킬로미터`;
    return `${a}公里`;
  });
  s = s.replace(/(\d+(?:[.,]\d+)?)\s*[-–—〜~]\s*(\d+(?:[.,]\d+)?)\s*kg(?=[^a-zA-Z]|$)/gi, (_, a, b) => {
    if (code === 'vi') return `${a} đến ${b} ki-lô-gam`;
    if (code === 'en') return `${a} to ${b} kilograms`;
    if (code === 'fr') return `${a} à ${b} kilogrammes`;
    if (code === 'ja') return `${a}から${b}キログラム`;
    if (code === 'ko') return `${a}에서 ${b}킬로그램`;
    return `${a}至${b}公斤`;
  });
  s = s.replace(/(\d+(?:[.,]\d+)?)\s*kg(?=[^a-zA-Z]|$)/gi, (_, a) => {
    if (code === 'vi') return `${a} ki-lô-gam`;
    if (code === 'en') return `${a} kilograms`;
    if (code === 'fr') return `${a} kilogrammes`;
    if (code === 'ja') return `${a}キログラム`;
    if (code === 'ko') return `${a}킬로그램`;
    return `${a}公斤`;
  });
  s = s.replace(/(\d+(?:[.,]\d+)?)\s*(?:m2|m²)(?=[^a-zA-Z]|$)/gi, (_, a) => {
    if (code === 'vi') return `${a} mét vuông`;
    if (code === 'en') return `${a} square meters`;
    if (code === 'fr') return `${a} mètres carrés`;
    if (code === 'ja') return `${a}平方メートル`;
    if (code === 'ko') return `${a}제곱미터`;
    return `${a}平方米`;
  });
  s = s.replace(/(\d+(?:[.,]\d+)?)\s*m(?=[^a-zA-Z]|$)/g, (_, a) => {
    if (code === 'vi') return `${a} mét`;
    if (code === 'en') return `${a} meters`;
    if (code === 'fr') return `${a} mètres`;
    if (code === 'ja') return `${a}メートル`;
    if (code === 'ko') return `${a}미터`;
    return `${a}米`;
  });

  // 8. Ký hiệu phân suất & toán tử theo đúng ngôn ngữ (Unicode + CJK-safe boundary!)
  s = s.replace(/\/(?:người lớn|người)(?=[\s.,?!;:)/。、，！？；：]|$)/gi, conn.perPerson);
  s = s.replace(/\/(?:vé|lượt)(?=[\s.,?!;:)/。、，！？；：]|$)/gi, conn.perTicket);
  s = s.replace(/\/(?:adult|person)(?=[\s.,?!;:)/。、，！？；：]|$)/gi, conn.perPerson);
  s = s.replace(/\/ticket(?=[\s.,?!;:)/。、，！？；：]|$)/gi, conn.perTicket);
  s = s.replace(/\/personne(?=[\s.,?!;:)/。、，！？；：]|$)/gi, conn.perPerson);
  s = s.replace(/\+/g, conn.plus);
  s = s.replace(/&/g, conn.and);
  if (code === 'zh') {
    s = s.replace(/(\d+(?:\.\d+)?)%/g, '百分之$1');
  } else {
    s = s.replace(/%/g, conn.percent);
  }

  // 9. Khoảng năm (1964–1973, 1896–1954) & khoảng số (85-90, 10-15) -> từ nối bản ngữ để không đọc cụt/nhầm dấu trừ
  s = s.replace(/\b(18\d{2}|19\d{2}|20\d{2})\s*[–—-]\s*(18\d{2}|19\d{2}|20\d{2})\b/g, `$1${conn.to}$2`);
  s = s.replace(/\b(\d{1,3})\s*[–—-]\s*(\d{1,3})\b/g, `$1${conn.to}$2`);

  // 9.5. Chuẩn hóa từ ngoại lai / từ viết tắt / chữ IN HOA nhấn mạnh dễ bị ElevenLabs tiếng Việt đọc sai thanh điệu
  if (code === 'vi') {
    s = s.replace(/\bWC\b/gi, 'nhà vệ sinh');
    s = s.replace(/\bCachot\b/gi, 'Ca-sô');
    s = s.replace(/\bHSSV\b/g, 'học sinh sinh viên');
    s = s.replace(/\bCCCD\b/g, 'căn cước công dân');
    s = s.replace(/\bBQL\b/g, 'Ban quản lý');
    s = s.replace(/\b4G\/5G\b/gi, '4G hoặc 5G');
    // Chuyển các từ tiếng Việt VIẾT HOA TOÀN BỘ (KHÔNG, MIỄN PHÍ, TẮT ĐÈN...) về chữ thường để giữ đúng 6 thanh điệu (dùng biên Unicode, KHÔNG dùng \b!)
    const KEEP_ACRONYMS = new Set(['AI', 'QR', 'USD', 'VND', 'VNĐ', 'BLE', 'VIP', 'SMS', 'GPS', 'PIN', 'PDF', 'TP', 'HCM']);
    s = s.replace(/(?<![\p{L}\p{N}])([\p{Lu}]{2,})(?![\p{L}\p{N}])/gu, (match) => {
      if (KEEP_ACRONYMS.has(match) || /^[A-Z0-9]{1,3}$/.test(match)) return match;
      return match.toLowerCase();
    });
  }

  // 10. Bỏ ngoặc kép thừa nhưng GIỮ NGUYÊN dấu câu chuẩn cả Latin và CJK (。、，！？；：・)
  s = s.replace(/[“”«»"'`「」『』]/g, ' ');
  s = s.replace(/[^\p{L}\p{N}\s.,?!:;\-–—。、，！？；：・]/gu, ' ');

  // 11. Gọn dấu câu & khoảng trắng
  s = s.replace(/\s*,\s*,+/g, ',').replace(/^\s*[,、，]\s*/, '').replace(/\s+/g, ' ').trim();
  return s;
}

/**
 * Làm mượt ranh giới đoạn PCM 16kHz 16-bit mono (fade-in/fade-out 6ms) để nối đoạn KHÔNG bị tiếng tách/pop.
 */
function applyPcmEdgeDeclick(pcm, { fadeInMs = 6, fadeOutMs = 6, sampleRate = 16000 } = {}) {
  if (!pcm || pcm.length < 4) return pcm || Buffer.alloc(0);
  const evenLen = pcm.length - (pcm.length % 2);
  const out = Buffer.from(pcm.subarray(0, evenLen));
  const totalSamples = evenLen / 2;
  const inSamples = Math.min(Math.floor((sampleRate * fadeInMs) / 1000), Math.floor(totalSamples / 2));
  const outSamples = Math.min(Math.floor((sampleRate * fadeOutMs) / 1000), Math.floor(totalSamples / 2));

  for (let i = 0; i < inSamples; i++) {
    const gain = i / inSamples;
    const sample = out.readInt16LE(i * 2);
    out.writeInt16LE(Math.max(-32768, Math.min(32767, Math.round(sample * gain))), i * 2);
  }
  for (let i = 0; i < outSamples; i++) {
    const idx = totalSamples - 1 - i;
    const gain = i / outSamples;
    const sample = out.readInt16LE(idx * 2);
    out.writeInt16LE(Math.max(-32768, Math.min(32767, Math.round(sample * gain))), idx * 2);
  }
  return out;
}

/**
 * Xác định độ dài chunk tối ưu chống khựng theo ngôn ngữ & nhà cung cấp TTS:
 * - ElevenLabs hỗ trợ HTTP byte-by-byte /stream PCM: câu trả lời <= singleStreamMax giữ NGUYÊN 1 luồng liên tục (0ms ngắt giữa đoạn!);
 *   câu trả lời rất dài mới tách đoạn, với Đoạn 1 đủ dài (~240 ký tự ≈ 8–10 giây nói) để Đoạn 2 tổng hợp xong song song trước khi Đoạn 1 phát hết!
 * - Google TTS giới hạn ~185 ký tự/lượt: Đoạn 1 ~125 ký tự (~4.5s nói) đủ dư thời gian ghép Đoạn 2 không bị khựng.
 */
function getChunkProfile(lang = 'vi', useElevenLabs = false, modelId = DEFAULT_ELEVENLABS_MODEL) {
  const code = normalizeLang(lang);
  if (useElevenLabs) {
    if (isElevenV3Model(modelId)) {
      if (code === 'ja' || code === 'zh') return { firstMax: 120, maxChunk: 260, singleStreamMax: 280 };
      if (code === 'ko') return { firstMax: 160, maxChunk: 340, singleStreamMax: 360 };
      return { firstMax: 240, maxChunk: 480, singleStreamMax: 520 };
    }
    if (code === 'ja' || code === 'zh') return { firstMax: 110, maxChunk: 260, singleStreamMax: 280 };
    if (code === 'ko') return { firstMax: 150, maxChunk: 340, singleStreamMax: 360 };
    return { firstMax: 240, maxChunk: 480, singleStreamMax: 520 };
  }
  if (code === 'ja' || code === 'zh') return { firstMax: 52, maxChunk: 78 };
  if (code === 'ko') return { firstMax: 78, maxChunk: 120 };
  return { firstMax: 125, maxChunk: 168 };
}

function splitLongSegmentSafely(segment, maxLen = 148) {
  const parts = [];
  let remaining = (segment || '').trim();
  while (remaining.length > maxLen) {
    const windowStr = remaining.slice(0, maxLen);
    let cutIdx = -1;
    for (let i = windowStr.length - 1; i >= Math.floor(maxLen * 0.45); i--) {
      if (/[,;:—–、，；：]/.test(windowStr[i])) {
        cutIdx = i + 1;
        break;
      }
    }
    if (cutIdx === -1) {
      const lastSpace = windowStr.lastIndexOf(' ');
      cutIdx = lastSpace >= Math.floor(maxLen * 0.4) ? lastSpace : maxLen;
    }
    const piece = remaining.slice(0, cutIdx).trim();
    if (piece) parts.push(piece);
    remaining = remaining.slice(cutIdx).trim();
  }
  if (remaining) parts.push(remaining);
  return parts;
}

function splitIntoAudioChunks(fullText, maxChunkChars = null, lang = 'vi', options = {}) {
  if (!fullText) return [''];
  const code = normalizeLang(lang);
  const conn = SPOKEN_CONNECTORS[code];
  const profile = getChunkProfile(code, Boolean(options.useElevenLabs), options.modelId || DEFAULT_ELEVENLABS_MODEL);
  const effectiveMax = maxChunkChars || profile.maxChunk;
  const effectiveFirst = Math.min(profile.firstMax, effectiveMax);

  let clean = String(fullText)
    .replace(/\s*(?:➡️|→|➡)\s*/g, conn.arrow)
    .replace(/[\n\r]+/g, ' ')
    .replace(/\s+/g, ' ')
    .trim();

  // Bảo vệ số thập phân / hàng nghìn (50.000), khung giờ (8:00, 17:00) và chữ viết tắt — TUYỆT ĐỐI không cắt đôi tại dấu ":" trong giờ!
  clean = clean.replace(/(\d+)\.(\d+)/g, '$1__DOT__$2');
  clean = clean.replace(/(\d{1,2}):(\d{2})/g, '$1__COLON__$2');
  clean = clean.replace(/\b(TP|QĐ|VNĐ|TS|ThS|GS|BS|No|St|Mr|Mrs|Ms|Dr|M|Mme|Mlle|tr|đ)\./gi, '$1__DOT__');

  const rawSentences = clean.match(/[^.!?。！？]+[.!?。！？]+|[^.!?。！？]+$/g) || [clean];
  const sentences = rawSentences.map(s => s.replace(/__DOT__/g, '.').trim()).filter(Boolean);
  if (sentences.length === 0) return [clean.replace(/__DOT__/g, '.').replace(/__COLON__/g, ':')];

  const joiner = (code === 'ja' || code === 'zh') ? '' : ' ';
  const restoredFull = clean.replace(/__DOT__/g, '.').replace(/__COLON__/g, ':').trim();

  // Nếu dùng ElevenLabs HTTP streaming & tổng độ dài nằm trong ngưỡng singleStreamMax (không ép maxChunkChars),
  // giữ NGUYÊN 1 luồng liên tục -> vừa phát tiếng đầu nhanh (~1s), vừa KHÔNG BAO GIỜ khựng giữa các đoạn!
  if (!maxChunkChars && profile.singleStreamMax && restoredFull.length <= profile.singleStreamMax) {
    return [restoredFull];
  }

  const chunks = [];
  let firstChunk = '';
  let nextSentIdx = 0;

  // Gom các câu ngắn mở đầu (vd: "Dạ vâng." + câu 2) vào Đoạn 1 tới ngưỡng effectiveFirst
  // để Đoạn 1 luôn đủ thời lượng phát (~4.5–9s) cho Đoạn 2 tổng hợp xong ở nền không bị khựng!
  while (nextSentIdx < sentences.length) {
    const candidate = firstChunk ? `${firstChunk}${joiner}${sentences[nextSentIdx]}` : sentences[nextSentIdx];
    if (candidate.length <= effectiveFirst) {
      firstChunk = candidate;
      nextSentIdx++;
    } else {
      break;
    }
  }

  let tailSegments;
  if (firstChunk) {
    chunks.push(firstChunk);
    tailSegments = sentences.slice(nextSentIdx);
  } else {
    const s0 = sentences[0];
    const minCut = Math.max(24, Math.floor(effectiveFirst * 0.45));
    const windowTail = s0.slice(minCut, effectiveFirst);
    let commaIdx = -1;
    for (let i = windowTail.length - 1; i >= 0; i--) {
      if (/[,;:—–、，；：]/.test(windowTail[i])) {
        commaIdx = i;
        break;
      }
    }
    let firstParts;
    if (commaIdx !== -1) {
      const cut = minCut + commaIdx + 1;
      firstParts = [s0.slice(0, cut).trim(), ...splitLongSegmentSafely(s0.slice(cut).trim(), effectiveMax)];
    } else {
      firstParts = splitLongSegmentSafely(s0, effectiveFirst);
    }
    chunks.push(firstParts[0]);
    tailSegments = [...firstParts.slice(1), ...sentences.slice(1)];
  }
  let currentBuf = '';
  for (const seg of tailSegments) {
    if (seg.length > effectiveMax) {
      if (currentBuf) {
        chunks.push(currentBuf.trim());
        currentBuf = '';
      }
      chunks.push(...splitLongSegmentSafely(seg, effectiveMax));
    } else if (!currentBuf) {
      currentBuf = seg;
    } else if ((currentBuf.length + joiner.length + seg.length) <= effectiveMax) {
      currentBuf += joiner + seg;
    } else {
      chunks.push(currentBuf.trim());
      currentBuf = seg;
    }
  }
  if (currentBuf) chunks.push(currentBuf.trim());

  return chunks
    .map(c => c.replace(/__COLON__/g, ':').trim())
    .filter(c => c && c.length > 0);
}

/**
 * =========================================================================================
 * 🔊 PLUGGABLE TTS ENGINE (ELEVENLABS PRIMARY + GOOGLE TTS KEEP-ALIVE FALLBACK)
 * =========================================================================================
 */
class PluggableTtsEngine {
  constructor({
    httpsAgent = null,
    decodeMp3ToPcm = null,
    trimPcmSilence = null,
    logEvent = null,
    diskCacheDir = null,
    maxDiskCacheFiles = 200,
    env = process.env
  } = {}) {
    this.httpsAgent = httpsAgent || new https.Agent({ keepAlive: true, maxSockets: 24, keepAliveMsecs: 15000 });
    this.decodeMp3ToPcm = decodeMp3ToPcm;
    this.trimPcmSilence = trimPcmSilence || ((b) => b);
    this.logEvent = logEvent || (() => {});
    this.diskCacheDir = diskCacheDir ? path.resolve(diskCacheDir) : null;
    this.maxDiskCacheFiles = Math.max(20, Number(maxDiskCacheFiles) || 200);
    this.pcmCache = new Map();
    this.inflightPcm = new Map(); // Coalesce đồng thời nhiều request giống hệt nhau tránh gọi lặp ElevenLabs
    this.maxPcmCache = 1500;

    // Trạng thái tự phục hồi cho ElevenLabs (cooldown khi chạm hạn mức hoặc lỗi xác thực, và tự nhận biết hỗ trợ pcm_16000)
    this.elevenLabsCooldownUntil = 0;
    this.elevenLabsSupportsPcm16k = true;
    this.paidLibraryVoiceBlocked = false;
    // Semaphore giới hạn số request ElevenLabs chạy song song (gói hiện tại trần 3 -> giữ mặc định 2 để KHÔNG BAO GIỜ ăn 429 concurrent_limit_exceeded!)
    this.elevenLabsActiveJobs = 0;
    this.elevenLabsWaitQueue = [];
    this.lastError = null;
    this.stats = {
      cacheHits: 0,
      diskCacheHits: 0,
      coalescedHits: 0,
      elevenLabsOk: 0,
      elevenLabsErrors: 0,
      elevenLabsRetries: 0,
      googleOk: 0,
      googleErrors: 0
    };

    if (this.diskCacheDir) {
      try { fs.mkdirSync(this.diskCacheDir, { recursive: true }); } catch {}
    }

    this.reloadConfig(env);
  }

  readDiskCache(cacheKey) {
    if (!this.diskCacheDir || !/^[a-f0-9]{16,64}$/i.test(cacheKey)) return null;
    const filePath = path.join(this.diskCacheDir, `${cacheKey}.pcm`);
    try {
      if (!fs.existsSync(filePath)) return null;
      const buf = fs.readFileSync(filePath);
      if (buf.length < 100 || buf.length % 2 !== 0) return null;
      const now = new Date();
      fs.utimes(filePath, now, now, () => {});
      return buf;
    } catch {
      return null;
    }
  }

  writeDiskCache(cacheKey, buf) {
    if (!this.diskCacheDir || !buf || buf.length < 100 || !/^[a-f0-9]{16,64}$/i.test(cacheKey)) return;
    const filePath = path.join(this.diskCacheDir, `${cacheKey}.pcm`);
    const tmpPath = `${filePath}.tmp`;
    fs.promises.mkdir(this.diskCacheDir, { recursive: true })
      .then(() => fs.promises.writeFile(tmpPath, buf))
      .then(() => fs.promises.rename(tmpPath, filePath))
      .then(() => this.pruneDiskCacheIfNeeded())
      .catch(() => { fs.promises.unlink(tmpPath).catch(() => {}); });
  }

  async pruneDiskCacheIfNeeded() {
    if (!this.diskCacheDir) return;
    try {
      const names = (await fs.promises.readdir(this.diskCacheDir)).filter(f => f.endsWith('.pcm'));
      if (names.length <= this.maxDiskCacheFiles) return;
      const entries = await Promise.all(names.map(async name => {
        const full = path.join(this.diskCacheDir, name);
        try {
          const st = await fs.promises.stat(full);
          return { full, mtimeMs: st.mtimeMs };
        } catch {
          return { full, mtimeMs: 0 };
        }
      }));
      entries.sort((a, b) => a.mtimeMs - b.mtimeMs);
      const excess = entries.length - this.maxDiskCacheFiles;
      for (let i = 0; i < excess; i++) {
        await fs.promises.unlink(entries[i].full).catch(() => {});
      }
    } catch {}
  }

  reloadConfig(env = process.env) {
    this.providerPref = String(env.TTS_PROVIDER || 'auto').toLowerCase().trim(); // 'auto' | 'elevenlabs' | 'google'
    this.elevenLabsApiKey = String(env.ELEVENLABS_API_KEY || '').trim();
    this.elevenLabsModel = String(env.ELEVENLABS_MODEL_ID || DEFAULT_ELEVENLABS_MODEL).trim();
    const isV3 = isElevenV3Model(this.elevenLabsModel);
    this.elevenLabsTimeoutMs = Number(env.ELEVENLABS_TIMEOUT_MS) || (isV3 ? 25000 : 8000);
    const rawMaxConc = env.ELEVENLABS_MAX_CONCURRENT !== undefined && env.ELEVENLABS_MAX_CONCURRENT !== ''
      ? parseInt(env.ELEVENLABS_MAX_CONCURRENT, 10)
      : 2;
    this.elevenLabsMaxConcurrent = Number.isFinite(rawMaxConc) ? Math.min(5, Math.max(1, rawMaxConc)) : 2;
    const rawRetryDelay = env.ELEVENLABS_CONCURRENT_RETRY_MS !== undefined && env.ELEVENLABS_CONCURRENT_RETRY_MS !== ''
      ? parseInt(env.ELEVENLABS_CONCURRENT_RETRY_MS, 10)
      : 900;
    this.elevenLabsConcurrentRetryMs = Number.isFinite(rawRetryDelay) ? Math.max(10, rawRetryDelay) : 900;
    const defaultStability = isV3 ? 0.5 : 0.70;
    const rawStability = env.ELEVENLABS_STABILITY !== undefined && env.ELEVENLABS_STABILITY !== '' ? Number(env.ELEVENLABS_STABILITY) : defaultStability;
    this.elevenLabsStability = isV3 ? snapV3Stability(rawStability) : (Number.isFinite(rawStability) ? rawStability : defaultStability);
    this.elevenLabsSimilarity = env.ELEVENLABS_SIMILARITY !== undefined && env.ELEVENLABS_SIMILARITY !== '' ? Number(env.ELEVENLABS_SIMILARITY) : 0.80;
    this.elevenLabsStyle = env.ELEVENLABS_STYLE !== undefined && env.ELEVENLABS_STYLE !== '' ? Number(env.ELEVENLABS_STYLE) : 0.0;
    const rawSpeed = env.ELEVENLABS_SPEED !== undefined && env.ELEVENLABS_SPEED !== '' ? Number(env.ELEVENLABS_SPEED) : DEFAULT_ELEVENLABS_SPEED;
    this.elevenLabsSpeed = Number.isFinite(rawSpeed) ? Math.min(1.2, Math.max(0.7, rawSpeed)) : DEFAULT_ELEVENLABS_SPEED;
    const rawLat = env.ELEVENLABS_LATENCY_OPT !== undefined && env.ELEVENLABS_LATENCY_OPT !== '' ? parseInt(env.ELEVENLABS_LATENCY_OPT, 10) : DEFAULT_ELEVENLABS_LATENCY_OPT;
    this.elevenLabsLatencyOpt = Number.isFinite(rawLat) ? Math.min(4, Math.max(0, rawLat)) : DEFAULT_ELEVENLABS_LATENCY_OPT;

    const defaultVoice = String(env.ELEVENLABS_VOICE_ID || DEFAULT_VOICE_ID).trim();
    this.fallbackPremadeVoiceId = String(env.ELEVENLABS_FALLBACK_VOICE_ID || DEFAULT_FALLBACK_PREMADE_VOICE_ID).trim();
    this.voiceMap = {
      vi: String(env.ELEVENLABS_VOICE_VI || defaultVoice).trim(),
      en: String(env.ELEVENLABS_VOICE_EN || defaultVoice).trim(),
      fr: String(env.ELEVENLABS_VOICE_FR || defaultVoice).trim(),
      ja: String(env.ELEVENLABS_VOICE_JA || defaultVoice).trim(),
      ko: String(env.ELEVENLABS_VOICE_KO || defaultVoice).trim(),
      zh: String(env.ELEVENLABS_VOICE_ZH || defaultVoice).trim()
    };
  }

  isElevenLabsActive() {
    if (this.providerPref === 'google') return false;
    return Boolean(this.elevenLabsApiKey) && Date.now() >= this.elevenLabsCooldownUntil;
  }

  getVoiceIdForLang(lang = 'vi') {
    if (this.paidLibraryVoiceBlocked && this.fallbackPremadeVoiceId) {
      return this.fallbackPremadeVoiceId;
    }
    const code = normalizeLang(lang);
    return this.voiceMap[code] || this.voiceMap.vi || DEFAULT_VOICE_ID;
  }

  getStatus() {
    const configured = Boolean(this.elevenLabsApiKey);
    const active = this.isElevenLabsActive();
    return {
      active_provider: active ? 'elevenlabs' : 'google_tts_fallback',
      provider_preference: this.providerPref,
      elevenlabs_configured: configured,
      elevenlabs_model: this.elevenLabsModel,
      elevenlabs_vietnamese_supported: /flash_v2_5|turbo_v2_5|eleven_v3/i.test(this.elevenLabsModel),
      elevenlabs_speed: this.elevenLabsSpeed,
      elevenlabs_latency_opt: isElevenV3Model(this.elevenLabsModel) ? null : this.elevenLabsLatencyOpt,
      elevenlabs_timeout_ms: this.elevenLabsTimeoutMs,
      elevenlabs_max_concurrent: this.elevenLabsMaxConcurrent,
      elevenlabs_active_jobs: this.elevenLabsActiveJobs,
      elevenlabs_queued_jobs: this.elevenLabsWaitQueue.length,
      elevenlabs_voice_settings: {
        stability: this.elevenLabsStability,
        similarity_boost: this.elevenLabsSimilarity,
        style: isElevenV3Model(this.elevenLabsModel) ? null : this.elevenLabsStyle
      },
      elevenlabs_pcm16k_direct: this.elevenLabsSupportsPcm16k,
      elevenlabs_active_voice: configured ? this.getVoiceIdForLang('vi') : null,
      elevenlabs_library_voice_blocked_free_tier: this.paidLibraryVoiceBlocked,
      elevenlabs_cooldown_sec: Math.max(0, Math.ceil((this.elevenLabsCooldownUntil - Date.now()) / 1000)),
      voices_configured: configured ? Object.fromEntries(Object.entries(this.voiceMap).map(([k, v]) => [k, v ? `${v.slice(0, 6)}...` : null])) : null,
      cache_entries: this.pcmCache.size,
      stats: { ...this.stats },
      last_error: this.lastError
    };
  }

  clearCache() {
    this.pcmCache.clear();
    this.inflightPcm.clear();
  }

  /**
   * Dựng request path & payload tương thích chuẩn từng thế hệ ElevenLabs API:
   * - eleven_v3 / eleven_v3_conversational: bỏ optimize_streaming_latency, khóa stability vào 0.0 / 0.5 / 1.0, gửi language_code!
   * - eleven_flash_v2_5 / eleven_turbo_v2_5: hỗ trợ optimize_streaming_latency, style, use_speaker_boost, language_code.
   */
  buildElevenLabsRequest(text, lang = 'vi', outputFormat = 'pcm_16000', stream = false) {
    const code = normalizeLang(lang);
    const voiceId = this.getVoiceIdForLang(code);
    const isV3 = isElevenV3Model(this.elevenLabsModel);
    const voiceSettings = isV3
      ? {
          stability: snapV3Stability(this.elevenLabsStability),
          similarity_boost: this.elevenLabsSimilarity,
          speed: this.elevenLabsSpeed
        }
      : {
          stability: this.elevenLabsStability,
          similarity_boost: this.elevenLabsSimilarity,
          style: this.elevenLabsStyle,
          use_speaker_boost: true,
          speed: this.elevenLabsSpeed
        };
    const payload = {
      text,
      model_id: this.elevenLabsModel,
      voice_settings: voiceSettings
    };
    if (/flash_v2_5|turbo_v2_5|eleven_v3/i.test(this.elevenLabsModel)) {
      payload.language_code = code;
    }
    const query = isV3
      ? `output_format=${encodeURIComponent(outputFormat)}`
      : `output_format=${encodeURIComponent(outputFormat)}&optimize_streaming_latency=${this.elevenLabsLatencyOpt}`;
    const endpointSuffix = stream ? '/stream' : '';
    const reqPath = `/v1/text-to-speech/${encodeURIComponent(voiceId)}${endpointSuffix}?${query}`;
    return { voiceId, reqPath, payload };
  }

  /**
   * Gọi ElevenLabs REST TTS v1 qua HTTPS Keep-Alive:
   * POST /v1/text-to-speech/{voice_id}[/stream]?output_format=pcm_16000|mp3_44100_128
   * Khi truyền { onAudioChunk } với pcm_16000, đẩy từng mảnh PCM đã căn chẵn 2 byte Int16 ngay khi nhận!
   */
  callElevenLabsRaw(text, lang = 'vi', outputFormat = 'pcm_16000', streamOpts = null) {
    const wantsStream = Boolean(streamOpts && typeof streamOpts.onAudioChunk === 'function' && outputFormat === 'pcm_16000');
    return new Promise((resolve, reject) => {
      const { voiceId, reqPath, payload } = this.buildElevenLabsRequest(text, lang, outputFormat, wantsStream);
      const bodyStr = JSON.stringify(payload);

      const req = https.request({
        hostname: ELEVENLABS_HOST,
        port: 443,
        path: reqPath,
        method: 'POST',
        agent: this.httpsAgent,
        timeout: this.elevenLabsTimeoutMs,
        headers: {
          'xi-api-key': this.elevenLabsApiKey,
          'Content-Type': 'application/json',
          'Accept': outputFormat.startsWith('pcm_') ? 'audio/pcm' : 'audio/mpeg',
          'Content-Length': Buffer.byteLength(bodyStr),
          'Connection': 'keep-alive'
        }
      }, (res) => {
        const chunks = [];
        let pendingOddByte = null;
        let streamedAny = false;

        res.on('data', (c) => {
          chunks.push(c);
          if (wantsStream && res.statusCode === 200) {
            let slice = c;
            if (pendingOddByte) {
              slice = Buffer.concat([pendingOddByte, c]);
              pendingOddByte = null;
            }
            if (slice.length % 2 !== 0) {
              pendingOddByte = slice.subarray(slice.length - 1);
              slice = slice.subarray(0, slice.length - 1);
            }
            if (slice.length > 0) {
              streamedAny = true;
              try {
                streamOpts.onAudioChunk(slice);
              } catch {}
            }
          }
        });
        res.on('end', () => {
          const buf = Buffer.concat(chunks);
          if (res.statusCode === 200 && buf.length > 100) {
            return resolve({ buffer: buf, outputFormat, voiceId, streamed: streamedAny });
          }
          const errText = buf.toString('utf8').slice(0, 260);
          const err = new Error(`ElevenLabs HTTP ${res.statusCode}: ${errText}`);
          err.statusCode = res.statusCode;
          err.body = errText;
          reject(err);
        });
        res.on('error', reject);
      });

      req.on('timeout', () => req.destroy(new Error('ElevenLabs TTS timeout')));
      req.on('error', reject);
      req.write(bodyStr);
      req.end();
    });
  }

  runWithElevenLabsSlot(fn) {
    return new Promise((resolve, reject) => {
      const startJob = () => {
        this.elevenLabsActiveJobs++;
        Promise.resolve()
          .then(fn)
          .then(resolve, reject)
          .finally(() => {
            this.elevenLabsActiveJobs--;
            const next = this.elevenLabsWaitQueue.shift();
            if (next) next();
          });
      };
      if (this.elevenLabsActiveJobs < this.elevenLabsMaxConcurrent) {
        startJob();
      } else {
        this.elevenLabsWaitQueue.push(startJob);
      }
    });
  }

  async decodeElevenLabsResponseToPcm(res) {
    if (res.outputFormat === 'pcm_16000') {
      return this.trimPcmSilence(res.buffer);
    }
    if (!this.decodeMp3ToPcm) {
      throw new Error('decodeMp3ToPcm callback not configured');
    }
    return await this.decodeMp3ToPcm(res.buffer);
  }

  async retryElevenLabsWithTierFallback(segmentText, lang, firstFormat, err, streamOpts = null) {
    // Nếu gói ElevenLabs Free chặn Library Voice (HTTP 402 paid_plan_required) -> tự động chuyển sang giọng premade (Sarah)
    if (!this.paidLibraryVoiceBlocked && err.statusCode === 402 && /paid_plan_required|library voice/i.test(err.body || err.message) && this.fallbackPremadeVoiceId && this.getVoiceIdForLang(lang) !== this.fallbackPremadeVoiceId) {
      this.paidLibraryVoiceBlocked = true;
      this.logEvent('WARN', 'ElevenLabsTTS', 'Library Voice yêu cầu gói trả phí -> tự động chuyển sang giọng premade ElevenLabs', { fallbackVoice: this.fallbackPremadeVoiceId });
      const retryRes = await this.callElevenLabsRaw(segmentText, lang, firstFormat, streamOpts);
      return retryRes;
    }
    // Nếu gói ElevenLabs Free/Starter không hỗ trợ pcm_16000 -> tự động hạ sang mp3_44100_128 ngay!
    if (firstFormat === 'pcm_16000' && (err.statusCode === 403 || err.statusCode === 400) && /output_format|pcm|tier|subscription/i.test(err.body || err.message)) {
      this.elevenLabsSupportsPcm16k = false;
      return await this.callElevenLabsRaw(segmentText, lang, 'mp3_44100_128');
    }
    return null;
  }

  async handleElevenLabsFailure(err, lang, attempt, maxAttempts) {
    const errDetail = `${err.body || ''} ${err.message || ''}`;
    const isConcLimit = err.statusCode === 429 && /concurrent_limit_exceeded|too many concurrent/i.test(errDetail);
    const isTransient = !err.skipCooldownUpdate && (
      isConcLimit ||
      (err.statusCode >= 500 && err.statusCode <= 504) ||
      /timeout|ECONNRESET|ETIMEDOUT|socket hang up/i.test(err.message || '')
    );

    if (isTransient && attempt < maxAttempts) {
      this.stats.elevenLabsRetries++;
      const backoffMs = this.elevenLabsConcurrentRetryMs * attempt;
      this.logEvent('WARN', 'ElevenLabsTTS', `Lỗi tạm thời ElevenLabs (lần ${attempt}/${maxAttempts}), chờ ${backoffMs}ms rồi thử lại`, { error: err.message, lang });
      await new Promise(r => setTimeout(r, backoffMs));
      return true;
    }

    // Chỉ kích hoạt cooldown toàn cục khi lỗi AUTH hoặc HẾT QUOTA thật sự — TUYỆT ĐỐI KHÔNG khóa 45s khi chỉ bị concurrent_limit_exceeded!
    if (!err.skipCooldownUpdate) {
      const isAuthErr = err.statusCode === 401 || err.statusCode === 402 || (err.statusCode === 400 && /invalid_api_key|api_key_id/i.test(errDetail));
      if (isAuthErr || (err.statusCode === 429 && !isConcLimit)) {
        const cooldownMs = err.statusCode === 429 ? 45 * 1000 : 10 * 60 * 1000;
        this.elevenLabsCooldownUntil = Date.now() + cooldownMs;
      }
    }
    return false;
  }

  async synthesizeElevenLabsSegment(segmentText, lang = 'vi') {
    const maxAttempts = 3;
    for (let attempt = 1; attempt <= maxAttempts; attempt++) {
      try {
        return await this.runWithElevenLabsSlot(async () => {
          if (!this.isElevenLabsActive()) {
            const cdErr = new Error('ElevenLabs in cooldown');
            cdErr.statusCode = 429;
            cdErr.skipCooldownUpdate = true;
            throw cdErr;
          }
          const firstFormat = this.elevenLabsSupportsPcm16k ? 'pcm_16000' : 'mp3_44100_128';
          try {
            const res = await this.callElevenLabsRaw(segmentText, lang, firstFormat);
            return await this.decodeElevenLabsResponseToPcm(res);
          } catch (err) {
            const fallbackRes = await this.retryElevenLabsWithTierFallback(segmentText, lang, firstFormat, err);
            if (fallbackRes) return await this.decodeElevenLabsResponseToPcm(fallbackRes);
            throw err;
          }
        });
      } catch (err) {
        const shouldRetry = await this.handleElevenLabsFailure(err, lang, attempt, maxAttempts);
        if (shouldRetry) continue;
        throw err;
      }
    }
    return Buffer.alloc(0);
  }

  async synthesizeElevenLabsPcm(cleanText, lang = 'vi') {
    const segments = cleanText.length > 900 ? splitLongSegmentSafely(cleanText, 850) : [cleanText];
    if (segments.length === 1) {
      return this.synthesizeElevenLabsSegment(segments[0], lang);
    }
    const subBreathPcm = Buffer.alloc(1920); // 60ms @ 16kHz 16-bit mono
    const pcmParts = [];
    for (const seg of segments) {
      const segPcm = await this.synthesizeElevenLabsSegment(seg, lang);
      if (segPcm && segPcm.length > 100) {
        if (pcmParts.length > 0) pcmParts.push(subBreathPcm);
        pcmParts.push(segPcm);
      }
    }
    return pcmParts.length > 0 ? Buffer.concat(pcmParts) : Buffer.alloc(0);
  }

  fetchGoogleTtsMp3(cleanText, ttsCode, timeoutMs = 5000) {
    return new Promise((resolve, reject) => {
      const ttsUrl = `https://translate.google.com/translate_tts?ie=UTF-8&q=${encodeURIComponent(cleanText)}&tl=${encodeURIComponent(ttsCode)}&client=tw-ob`;
      const req = https.get(ttsUrl, {
        agent: this.httpsAgent,
        headers: {
          'User-Agent': 'Mozilla/5.0 (Windows NT 10.0; Win64; x64)',
          'Connection': 'keep-alive'
        },
        timeout: timeoutMs
      }, (res) => {
        if (res.statusCode !== 200) {
          res.resume();
          return reject(new Error(`Google TTS HTTP ${res.statusCode}`));
        }
        const chunks = [];
        res.on('data', c => chunks.push(c));
        res.on('end', () => resolve(Buffer.concat(chunks)));
        res.on('error', reject);
      });
      req.on('timeout', () => req.destroy(new Error('Google TTS timeout')));
      req.on('error', reject);
    });
  }

  /**
   * Dự phòng Google TTS đầy đủ 100% văn bản: tách tiểu đoạn <= 180 ký tự và nối liền PCM,
   * TUYỆT ĐỐI không cắt cụt ở ký tự 185 khi một đoạn ElevenLabs dài (280-450 ký tự) rơi sang Google!
   */
  async synthesizeGooglePcmFull(sanitizedText, ttsCode) {
    const subChunks = sanitizedText.length > 180 ? splitLongSegmentSafely(sanitizedText, 180) : [sanitizedText];
    const subBreathPcm = Buffer.alloc(1920); // 60ms @ 16kHz 16-bit mono
    const pcmParts = [];
    let succeeded = 0;

    for (const subText of subChunks) {
      let subPcm = null;
      for (let attempt = 1; attempt <= 2; attempt++) {
        try {
          const mp3Buffer = await this.fetchGoogleTtsMp3(subText, ttsCode, 5000);
          if (!this.decodeMp3ToPcm) throw new Error('decodeMp3ToPcm callback not configured');
          const cleanPcm = await this.decodeMp3ToPcm(mp3Buffer);
          if (cleanPcm && cleanPcm.length > 100) {
            subPcm = cleanPcm;
            break;
          }
        } catch (err) {
          if (attempt === 2) {
            this.stats.googleErrors++;
            this.lastError = err.message;
            this.logEvent('WARN', 'FastTTS', 'TTS synthesis failed after retry', { error: err.message, lang: ttsCode });
          }
        }
      }
      if (subPcm) {
        if (pcmParts.length > 0) pcmParts.push(subBreathPcm);
        pcmParts.push(subPcm);
        succeeded++;
      }
    }

    if (pcmParts.length > 0) {
      this.stats.googleOk++;
      return {
        pcm: Buffer.concat(pcmParts),
        complete: succeeded === subChunks.length
      };
    }
    return { pcm: Buffer.alloc(0), complete: false };
  }

  async synthesizeToPcm(text, lang = 'vi', supportedLangs = null) {
    const code = normalizeLang(lang);
    const ttsCode = supportedLangs?.[code]?.ttsCode || (code === 'zh' ? 'zh-CN' : code);
    const useEL = this.isElevenLabsActive();
    const sanitized = sanitizeTextForSpeech(text, code);
    if (!sanitized) return Buffer.alloc(0);

    const providerTag = useEL ? `el:${this.elevenLabsModel}:${this.getVoiceIdForLang(code)}` : `gg:${ttsCode}`;
    const cacheKey = crypto.createHash('md5').update(`${providerTag}:${sanitized.toLowerCase()}`).digest('hex');

    if (this.pcmCache.has(cacheKey)) {
      const hit = this.pcmCache.get(cacheKey);
      this.pcmCache.delete(cacheKey);
      this.pcmCache.set(cacheKey, hit);
      this.stats.cacheHits++;
      return hit;
    }

    const diskHit = this.readDiskCache(cacheKey);
    if (diskHit) {
      if (this.pcmCache.size >= this.maxPcmCache) {
        const oldest = this.pcmCache.keys().next().value;
        if (oldest) this.pcmCache.delete(oldest);
      }
      this.pcmCache.set(cacheKey, diskHit);
      this.stats.cacheHits++;
      this.stats.diskCacheHits++;
      return diskHit;
    }

    if (this.inflightPcm.has(cacheKey)) {
      this.stats.coalescedHits++;
      return await this.inflightPcm.get(cacheKey);
    }

    const storeCache = (buf) => {
      if (this.pcmCache.size >= this.maxPcmCache) {
        const oldest = this.pcmCache.keys().next().value;
        if (oldest) this.pcmCache.delete(oldest);
      }
      this.pcmCache.set(cacheKey, buf);
      this.writeDiskCache(cacheKey, buf);
    };

    const jobPromise = (async () => {
      // 1. Ưu tiên ElevenLabs khi đã cấu hình API Key & không trong cooldown (tự giới hạn concurrency + retry lỗi quá luồng!)
      if (useEL) {
        try {
          const elPcm = await this.synthesizeElevenLabsPcm(sanitized, code);
          if (elPcm && elPcm.length > 100) {
            this.stats.elevenLabsOk++;
            this.lastError = null;
            storeCache(elPcm);
            return elPcm;
          }
        } catch (err) {
          this.stats.elevenLabsErrors++;
          this.lastError = err.message;
          this.logEvent('WARN', 'ElevenLabsTTS', 'Fallback sang Google TTS do lỗi ElevenLabs', { error: err.message, lang: code });
        }
      }

      // 2. Dự phòng Google TTS Keep-Alive (0 đồng, tự chia tiểu đoạn <= 180 ký tự và nối đủ 100%, KHÔNG cắt mất đuôi!)
      const ggResult = await this.synthesizeGooglePcmFull(sanitized, ttsCode);
      if (ggResult.pcm.length > 100) {
        if (ggResult.complete) {
          storeCache(ggResult.pcm);
        }
        return ggResult.pcm;
      }
      return Buffer.alloc(0);
    })().finally(() => {
      if (this.inflightPcm.get(cacheKey) === jobPromise) {
        this.inflightPcm.delete(cacheKey);
      }
    });

    this.inflightPcm.set(cacheKey, jobPromise);
    return await jobPromise;
  }

  /**
   * Streaming Chunk 1 ngay từ những byte PCM đầu tiên (/stream?output_format=pcm_16000)
   * giúp cắt bỏ độ trễ chờ tổng hợp trọn đoạn trước khi phát tiếng đầu.
   * Tự động hoàn tác sang MP3/retry hoặc Google TTS nếu lỗi xảy ra trước byte âm thanh đầu tiên!
   */
  async startStreamingFirstChunk(text, lang = 'vi', supportedLangs = null, onPcmPart = null) {
    const code = normalizeLang(lang);
    const ttsCode = supportedLangs?.[code]?.ttsCode || (code === 'zh' ? 'zh-CN' : code);
    const useEL = this.isElevenLabsActive();
    const sanitized = sanitizeTextForSpeech(text, code);
    if (!sanitized) {
      return {
        initialPcm: Buffer.alloc(0),
        provider: useEL ? 'elevenlabs' : 'google_tts_fallback',
        isComplete: true,
        donePromise: Promise.resolve(Buffer.alloc(0))
      };
    }

    const providerTag = useEL ? `el:${this.elevenLabsModel}:${this.getVoiceIdForLang(code)}` : `gg:${ttsCode}`;
    const cacheKey = crypto.createHash('md5').update(`${providerTag}:${sanitized.toLowerCase()}`).digest('hex');

    if (this.pcmCache.has(cacheKey)) {
      const hit = this.pcmCache.get(cacheKey);
      this.pcmCache.delete(cacheKey);
      this.pcmCache.set(cacheKey, hit);
      this.stats.cacheHits++;
      return {
        initialPcm: hit,
        provider: useEL ? 'elevenlabs' : 'google_tts_fallback',
        isComplete: true,
        donePromise: Promise.resolve(hit)
      };
    }

    const diskHit = this.readDiskCache(cacheKey);
    if (diskHit) {
      if (this.pcmCache.size >= this.maxPcmCache) {
        const oldest = this.pcmCache.keys().next().value;
        if (oldest) this.pcmCache.delete(oldest);
      }
      this.pcmCache.set(cacheKey, diskHit);
      this.stats.cacheHits++;
      this.stats.diskCacheHits++;
      return {
        initialPcm: diskHit,
        provider: useEL ? 'elevenlabs' : 'google_tts_fallback',
        isComplete: true,
        donePromise: Promise.resolve(diskHit)
      };
    }

    if (this.inflightPcm.has(cacheKey)) {
      this.stats.coalescedHits++;
      const coalescedBuf = await this.inflightPcm.get(cacheKey);
      return {
        initialPcm: coalescedBuf,
        provider: this.isElevenLabsActive() && coalescedBuf.length > 100 && useEL ? 'elevenlabs' : 'google_tts_fallback',
        isComplete: true,
        donePromise: Promise.resolve(coalescedBuf)
      };
    }

    // Nếu không phải ElevenLabs PCM16k streaming (hoặc văn bản quá dài > 900), dùng luồng tổng hợp đầy đủ chuẩn
    if (!useEL || !this.elevenLabsSupportsPcm16k || sanitized.length > 900) {
      const fullPcm = await this.synthesizeToPcm(text, lang, supportedLangs);
      return {
        initialPcm: fullPcm,
        provider: this.isElevenLabsActive() && fullPcm.length > 100 && useEL ? 'elevenlabs' : 'google_tts_fallback',
        isComplete: true,
        donePromise: Promise.resolve(fullPcm)
      };
    }

    const storeCache = (buf) => {
      if (this.pcmCache.size >= this.maxPcmCache) {
        const oldest = this.pcmCache.keys().next().value;
        if (oldest) this.pcmCache.delete(oldest);
      }
      this.pcmCache.set(cacheKey, buf);
      this.writeDiskCache(cacheKey, buf);
    };

    let resolveFirst;
    const firstReadyPromise = new Promise(resolve => { resolveFirst = resolve; });

    const donePromise = (async () => {
      const maxAttempts = 3;
      const MIN_FIRST_BYTES = 1024;
      let firstEmitted = false;
      let initialAcc = [];
      let initialAccBytes = 0;
      let pendingOddByte = null;
      const allParts = [];

      const alignBufferEven = (raw) => {
        if (!raw || raw.length === 0) return Buffer.alloc(0);
        let slice = raw;
        if (pendingOddByte) {
          slice = Buffer.concat([pendingOddByte, raw]);
          pendingOddByte = null;
        }
        if (slice.length % 2 !== 0) {
          pendingOddByte = slice.subarray(slice.length - 1);
          slice = slice.subarray(0, slice.length - 1);
        }
        return slice;
      };

      const pushPcmPiece = (rawPiece, flushEnd = false) => {
        const piece = alignBufferEven(rawPiece);
        if (piece.length > 0) {
          if (!firstEmitted) {
            initialAcc.push(piece);
            initialAccBytes += piece.length;
          } else {
            allParts.push(piece);
            if (typeof onPcmPart === 'function') {
              try { onPcmPart(piece); } catch {}
            }
          }
        }
        if (!firstEmitted && initialAccBytes > 0 && (initialAccBytes >= MIN_FIRST_BYTES || flushEnd)) {
          firstEmitted = true;
          const headBuf = Buffer.concat(initialAcc);
          initialAcc = [];
          allParts.push(headBuf);
          resolveFirst({
            initialPcm: headBuf,
            provider: 'elevenlabs',
            isComplete: flushEnd,
            donePromise
          });
        }
      };

      let lastErr = null;
      for (let attempt = 1; attempt <= maxAttempts; attempt++) {
        if (firstEmitted) break;
        initialAcc = [];
        initialAccBytes = 0;
        pendingOddByte = null;
        allParts.length = 0;

        try {
          const fullBuf = await this.runWithElevenLabsSlot(async () => {
            if (!this.isElevenLabsActive()) {
              const cdErr = new Error('ElevenLabs in cooldown');
              cdErr.statusCode = 429;
              cdErr.skipCooldownUpdate = true;
              throw cdErr;
            }
            const firstFormat = this.elevenLabsSupportsPcm16k ? 'pcm_16000' : 'mp3_44100_128';
            const streamHandlers = firstFormat === 'pcm_16000'
              ? { onAudioChunk: (chunk) => pushPcmPiece(chunk, false) }
              : null;

            let res;
            try {
              res = await this.callElevenLabsRaw(sanitized, code, firstFormat, streamHandlers);
            } catch (err) {
              if (firstEmitted) throw err;
              initialAcc = [];
              initialAccBytes = 0;
              pendingOddByte = null;
              const fallbackRes = await this.retryElevenLabsWithTierFallback(sanitized, code, firstFormat, err, streamHandlers);
              if (!fallbackRes) throw err;
              res = fallbackRes;
            }

            // Nếu đường dẫn không stream trực tiếp (mock hoặc MP3 fallback hoặc gói siêu ngắn < 1024B)
            if (!firstEmitted) {
              if (res.streamed && initialAccBytes > 0) {
                pushPcmPiece(Buffer.alloc(0), true);
              } else {
                const decoded = await this.decodeElevenLabsResponseToPcm(res);
                pushPcmPiece(decoded, true);
              }
            }
            const assembled = Buffer.concat(allParts);
            return assembled.length > 0 ? assembled : Buffer.alloc(0);
          });

          if (fullBuf && fullBuf.length > 100) {
            this.stats.elevenLabsOk++;
            this.lastError = null;
            storeCache(fullBuf);
            return fullBuf;
          }
        } catch (err) {
          lastErr = err;
          if (firstEmitted) {
            // Đã phát những byte đầu của ElevenLabs ra ngoài -> giữ phần đã phát, không retry đè giọng!
            this.stats.elevenLabsErrors++;
            this.lastError = err.message;
            this.logEvent('WARN', 'ElevenLabsTTS', 'Stream Chunk 1 bị ngắt giữa chừng sau khi đã phát tiếng đầu', { error: err.message, lang: code });
            return Buffer.concat(allParts);
          }
          const shouldRetry = await this.handleElevenLabsFailure(err, code, attempt, maxAttempts);
          if (shouldRetry) continue;
          break;
        }
      }

      if (!firstEmitted) {
        this.stats.elevenLabsErrors++;
        if (lastErr) this.lastError = lastErr.message;
        this.logEvent('WARN', 'ElevenLabsTTS', 'Fallback sang Google TTS do lỗi ElevenLabs stream Chunk 1', { error: lastErr?.message || 'Empty response', lang: code });

        const ggResult = await this.synthesizeGooglePcmFull(sanitized, ttsCode);
        if (ggResult.pcm.length > 100 && ggResult.complete) {
          storeCache(ggResult.pcm);
        }
        resolveFirst({
          initialPcm: ggResult.pcm,
          provider: 'google_tts_fallback',
          isComplete: true,
          donePromise
        });
        return ggResult.pcm;
      }

      return Buffer.concat(allParts);
    })().finally(() => {
      if (this.inflightPcm.get(cacheKey) === donePromise) {
        this.inflightPcm.delete(cacheKey);
      }
    });

    this.inflightPcm.set(cacheKey, donePromise);
    return firstReadyPromise;
  }
}

module.exports = {
  PluggableTtsEngine,
  sanitizeTextForSpeech,
  splitIntoAudioChunks,
  getChunkProfile,
  applyPcmEdgeDeclick,
  formatSpokenDate,
  formatSpokenTimeRange,
  formatSpokenCurrency,
  DEFAULT_ELEVENLABS_MODEL,
  DEFAULT_VOICE_ID
};
