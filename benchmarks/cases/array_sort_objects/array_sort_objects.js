class OoScoreItem {
  constructor(id, score) {
    this.id = id;
    this.score = score;
  }
}

function oo_score_cmp(a, b) {
  if (a.score !== b.score) return a.score - b.score;
  return a.id - b.id;
}

function array_sort_objects_kernel(n) {
  const items = [];
  for (let k = 0; k < 12; k++) {
    items.push(new OoScoreItem(k, (k * 37 + 11) & 255));
  }
  let total = 0;
  for (let i = 0; i < n; i++) {
    for (let k = 0; k < 3; k++) {
      const item = items[(i + k * 4) % 12];
      item.score = (item.score * 5 + i + k * 13 + 7) & 255;
    }
    items.sort(oo_score_cmp);
    total = (total + items[0].score + items[5].id * 7 + items[11].score * 3) & 0x3fffffff;
  }
  return total;
}
