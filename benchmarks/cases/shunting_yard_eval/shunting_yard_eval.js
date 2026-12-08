function shunting_yard_eval_one(expr) {
  const vals = new Array(32).fill(0);
  const ops = new Array(32).fill(0);
  let vtop = 0, otop = 0;
  const len = expr.length;
  let p = 0;
  while (p < len) {
    const c = expr.charCodeAt(p);
    if (c === 32) { p++; continue; }
    if (c >= 48 && c <= 57) {
      let num = 0;
      while (p < len && expr.charCodeAt(p) >= 48 && expr.charCodeAt(p) <= 57) {
        num = num * 10 + (expr.charCodeAt(p) - 48);
        p++;
      }
      vals[vtop++] = num;
      continue;
    }
    if (c === 40) { ops[otop++] = c; p++; continue; }
    if (c === 41) {
      while (otop > 0 && ops[otop - 1] !== 40) {
        const op = ops[--otop];
        const b = vals[--vtop], a = vals[--vtop];
        if (op === 43) vals[vtop++] = a + b;
        else if (op === 45) vals[vtop++] = a - b;
        else if (op === 42) vals[vtop++] = a * b;
        else vals[vtop++] = b !== 0 ? Math.trunc(a / b) : 0;
      }
      if (otop > 0) otop--;
      p++;
      continue;
    }
    const prec = (c === 42 || c === 47) ? 2 : 1;
    while (otop > 0 && ops[otop - 1] !== 40) {
      const top_op = ops[otop - 1];
      const top_prec = (top_op === 42 || top_op === 47) ? 2 : 1;
      if (top_prec < prec) break;
      otop--;
      const b = vals[--vtop], a = vals[--vtop];
      if (top_op === 43) vals[vtop++] = a + b;
      else if (top_op === 45) vals[vtop++] = a - b;
      else if (top_op === 42) vals[vtop++] = a * b;
      else vals[vtop++] = b !== 0 ? Math.trunc(a / b) : 0;
    }
    ops[otop++] = c;
    p++;
  }
  while (otop > 0) {
    const op = ops[--otop];
    const b = vals[--vtop], a = vals[--vtop];
    if (op === 43) vals[vtop++] = a + b;
    else if (op === 45) vals[vtop++] = a - b;
    else if (op === 42) vals[vtop++] = a * b;
    else vals[vtop++] = b !== 0 ? Math.trunc(a / b) : 0;
  }
  return vtop > 0 ? vals[0] : 0;
}

function shunting_yard_eval_kernel(n) {
  const exprs = [
    "3 + 4 * 2 / (1 + 1) + (5 - 2) * 7",
    "(12 + 8) * (7 - 3) / 4 + 19 - 6 * 2",
    "100 / (2 + 3) + 4 * (6 + 2 * 3) - 11",
    "((15 + 5) * 3 - 10) / 5 + 8 * 4 - 7",
  ];
  let total = 0;
  for (let i = 0; i < n; i++) total += shunting_yard_eval_one(exprs[i & 3]);
  return total;
}
