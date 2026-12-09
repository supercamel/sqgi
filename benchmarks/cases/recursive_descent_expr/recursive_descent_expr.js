function rd_parse_expr(s, st) {
  let v = rd_parse_term(s, st);
  const slen = s.length;
  while (st[0] < slen) {
    const ch = s.charCodeAt(st[0]);
    if (ch === 43) {
      st[0] = st[0] + 1;
      v = v + rd_parse_term(s, st);
    } else if (ch === 45) {
      st[0] = st[0] + 1;
      v = v - rd_parse_term(s, st);
    } else {
      break;
    }
  }
  return v;
}

function rd_parse_term(s, st) {
  let v = rd_parse_factor(s, st);
  const slen = s.length;
  while (st[0] < slen && s.charCodeAt(st[0]) === 42) {
    st[0] = st[0] + 1;
    v = v * rd_parse_factor(s, st);
  }
  return v;
}

function rd_parse_factor(s, st) {
  const slen = s.length;
  if (st[0] < slen && s.charCodeAt(st[0]) === 40) {
    st[0] = st[0] + 1;
    const v = rd_parse_expr(s, st);
    if (st[0] < slen && s.charCodeAt(st[0]) === 41) st[0] = st[0] + 1;
    return v;
  }
  let num = 0;
  while (st[0] < slen) {
    const ch = s.charCodeAt(st[0]);
    if (ch < 48 || ch > 57) break;
    num = num * 10 + (ch - 48);
    st[0] = st[0] + 1;
  }
  return num;
}

function recursive_descent_expr_kernel(n) {
  const exprs = [
    "(12+34)*5-(6+7)*8",
    "3*(4+5*(6-2))+19",
    "((2+3)*(4+5)-(6+1)*3)*2",
    "100-(3+4*5)*(2+1)+17",
  ];
  const st = [0];
  let total = 0;
  for (let i = 0; i < n; i++) {
    st[0] = 0;
    const v = rd_parse_expr(exprs[i & 3], st);
    total = (total + v) & 0x3fffffff;
  }
  return total;
}
