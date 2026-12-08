function string_case_ascii_kernel(n) {
  const samples = [
    'HelloWorld_JIT_2026',
    'SquirrelBytecodeLLVM',
    'MixedCase_String_Bench',
    'QuickBrownFox12345'
  ];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const s = samples[i & 3];
    const lo = s.toLowerCase();
    const hi = lo.toUpperCase();
    const len = hi.length;
    total += lo.charCodeAt(0) + hi.charCodeAt(0) + lo.charCodeAt(len - 1) + hi.charCodeAt(len - 1) + (lo === hi ? 1 : 0);
  }
  return total;
}
