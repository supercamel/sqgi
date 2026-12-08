function template_render_kernel(n) {
  const tmpl = "GET /{{zone}}/{{user}}?role={{role}}&h={{host}}:{{port}}#{{mode}}";
  const ctx = {
    zone: "ap-se",
    user: "alice",
    role: "admin",
    host: "rk3588",
    port: "8080",
    mode: "fast",
  };
  const modes = ["fast", "safe", "turbo", "debug"];
  const users = ["alice", "bob", "carol", "dave"];
  let total = 0;
  const tlen = tmpl.length;
  for (let i = 0; i < n; i++) {
    ctx.mode = modes[i & 3];
    ctx.user = users[(i >> 2) & 3];
    let out = "";
    let pos = 0;
    while (pos < tlen) {
      const open = tmpl.indexOf("{{", pos);
      if (open < 0) {
        out = out + tmpl.slice(pos);
        break;
      }
      if (open > pos) out = out + tmpl.slice(pos, open);
      const close = tmpl.indexOf("}}", open + 2);
      if (close < 0) {
        out = out + tmpl.slice(open);
        break;
      }
      const key = tmpl.slice(open + 2, close);
      if (key in ctx) out = out + ctx[key];
      pos = close + 2;
    }
    const olen = out.length;
    total = (total + olen + out.charCodeAt(0) + out.charCodeAt(olen >> 1) + out.charCodeAt(olen - 1)) & 0x3fffffff;
  }
  return total;
}
