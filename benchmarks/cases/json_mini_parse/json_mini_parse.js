function json_skip_ws(s, p, len) {
  while (p < len) {
    const c = s.charCodeAt(p);
    if (c === 32 || c === 9 || c === 10 || c === 13) p++;
    else break;
  }
  return p;
}

function json_parse_value(s, st, len) {
  let p = json_skip_ws(s, st[0], len);
  st[0] = p;
  if (p >= len) return 0;
  const c = s.charCodeAt(p);
  if (c === 123) {
    st[0] = p + 1;
    let h = 17;
    while (true) {
      p = json_skip_ws(s, st[0], len);
      st[0] = p;
      if (p >= len || s.charCodeAt(p) === 125) { st[0] = p + 1; break; }
      const kh = json_parse_value(s, st, len);
      p = json_skip_ws(s, st[0], len);
      if (p < len && s.charCodeAt(p) === 58) p++;
      st[0] = p;
      const vh = json_parse_value(s, st, len);
      h = (h * 31 + kh * 7 + vh) & 0x3fffffff;
      p = json_skip_ws(s, st[0], len);
      if (p < len && s.charCodeAt(p) === 44) st[0] = p + 1;
      else { st[0] = p + 1; break; }
    }
    return h;
  }
  if (c === 91) {
    st[0] = p + 1;
    let h = 23;
    while (true) {
      p = json_skip_ws(s, st[0], len);
      st[0] = p;
      if (p >= len || s.charCodeAt(p) === 93) { st[0] = p + 1; break; }
      const vh = json_parse_value(s, st, len);
      h = (h * 29 + vh) & 0x3fffffff;
      p = json_skip_ws(s, st[0], len);
      if (p < len && s.charCodeAt(p) === 44) st[0] = p + 1;
      else { st[0] = p + 1; break; }
    }
    return h;
  }
  if (c === 34) {
    p++;
    let h = 0;
    while (p < len) {
      const ch = s.charCodeAt(p);
      if (ch === 92 && p + 1 < len) {
        p++;
        h = (h * 13 + s.charCodeAt(p)) & 0x3fffffff;
        p++;
        continue;
      }
      if (ch === 34) { p++; break; }
      h = (h * 13 + ch) & 0x3fffffff;
      p++;
    }
    st[0] = p;
    return h;
  }
  if (c === 116) { st[0] = p + 4; return 101; }
  if (c === 102) { st[0] = p + 5; return 102; }
  if (c === 110) { st[0] = p + 4; return 103; }
  let neg = 0;
  if (c === 45) { neg = 1; p++; }
  let num = 0;
  while (p < len && s.charCodeAt(p) >= 48 && s.charCodeAt(p) <= 57) {
    num = num * 10 + (s.charCodeAt(p) - 48);
    p++;
  }
  st[0] = p;
  return neg ? -num : num;
}

function json_mini_parse_kernel(n) {
  const docs = [
    '{"id":42,"ok":true,"tags":["jit","llvm"],"meta":{"v":3,"n":null}}',
    '{"user":"sam","scores":[10,25,-7,99],"active":false,"esc":"a\\"b"}',
    '[{"x":1,"y":2},{"x":3,"y":4},{"x":5,"y":6}]',
    '{"cfg":{"mode":"fast","threads":8,"flags":[true,false,null]}}',
  ];
  const st = [0];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const d = docs[i & 3];
    st[0] = 0;
    total = (total + json_parse_value(d, st, d.length)) & 0x3fffffff;
  }
  return total;
}
