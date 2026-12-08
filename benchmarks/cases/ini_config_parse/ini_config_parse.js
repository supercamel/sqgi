function ini_config_parse_kernel(n) {
  const configs = [
    "# server config\n[server]\nhost = localhost\nport = 8080\n[jit]\nenabled = true\nthreshold = 16\n",
    "[app]\nname = sqgi\n# comment line\nmode = release\n[cache]\nsize = 1024\nttl = 60\n",
  ];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const text = configs[i & 1];
    const len = text.length;
    let pos = 0, sec = "", entries = 0, acc = 0;
    while (pos < len) {
      const nl = text.indexOf("\n", pos);
      const end = nl === -1 ? len : nl;
      let a = pos;
      while (a < end && text.charCodeAt(a) === 32) a++;
      let b = end;
      while (b > a && text.charCodeAt(b - 1) === 32) b--;
      if (b > a && text.charCodeAt(a) !== 35) {
        if (text.charCodeAt(a) === 91 && text.charCodeAt(b - 1) === 93) {
          sec = text.slice(a + 1, b - 1);
        } else {
          const eq = text.indexOf("=", a);
          if (eq !== -1 && eq < b) {
            let ke = eq;
            while (ke > a && text.charCodeAt(ke - 1) === 32) ke--;
            let vs = eq + 1;
            while (vs < b && text.charCodeAt(vs) === 32) vs++;
            const key = text.slice(a, ke);
            const val = text.slice(vs, b);
            entries++;
            acc += sec.length * 3 + key.length * 5 + val.length * 7 + key.charCodeAt(0) + val.charCodeAt(0);
          }
        }
      }
      pos = end + 1;
    }
    total += acc + entries * 11;
  }
  return total;
}
