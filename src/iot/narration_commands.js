// Only explicit playback requests become device commands. Normal exhibit
// questions, quoted instructions and negated requests stay on the AI route.
function wantsNarrationReplay(text, language = 'vi') {
  if (language !== 'vi' || typeof text !== 'string') return false;
  const value = text.normalize('NFD').replace(/[\u0300-\u036f]/g, '').replace(/đ/g, 'd').replace(/Đ/g, 'D')
    .toLowerCase().replace(/[.,!?;:]/g, ' ').replace(/\s+/g, ' ').trim();
  if (!value || /["“”'`]/.test(value)) return false;
  const prefix = '(?:(?:toi|minh|em|chau|con|anh|chi|ban|muon|can|xin|hay|duoc|vui long|lam on|cho|giup) )*';
  const suffix = '(?: (?:bai|file|am thanh|thuyet minh|loi thuyet minh|phan thuyet minh|bai thuyet minh|hien vat|nay|do|vua roi|tu dau|giup toi|giup minh|nhe|di|voi|a|nua|duoc khong))*';
  return new RegExp(`^${prefix}(?:nghe lai|phat lai|doc lai|thuyet minh lai)${suffix}$`).test(value);
}

module.exports = { wantsNarrationReplay };
