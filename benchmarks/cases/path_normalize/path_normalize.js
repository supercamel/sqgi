function path_normalize_kernel(n) {
  const paths = ["/a/./b/../cat", "/usr//lib/./x", "/../../top/", "/tmp/../a/b/c"];
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const s = paths[i & 3], parts = [];
    let start = 1;
    for (let j = 1; j <= s.length; j++) {
      if (j < s.length && s.charCodeAt(j) !== 47) continue;
      const part = s.slice(start, j);
      start = j + 1;
      if (part === "..") {
        if (parts.length) parts.pop();
      } else if (part !== "" && part !== ".") {
        parts.push(part);
      }
    }
    let path = "";
    for (const part of parts) path += "/" + part;
    sum = (sum + path.length * 31 + path.charCodeAt(path.length-1)) & 0x3fffffff;
  }
  return sum;
}
