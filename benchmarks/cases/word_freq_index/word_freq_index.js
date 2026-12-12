function word_freq_index_kernel(n) {
  const words = [];
  for (let j = 0; j < 512; j++) words.push("tag" + ((j * 37) % 193));
  const corpus = words.join(" ") + " ";
  const counts = Object.create(null);
  let start = 0, sum = 0;
  for (let i = 0; i < n; i++) {
    let stop = start;
    while (corpus.charCodeAt(stop) !== 32) stop++;
    const word = corpus.slice(start, stop);
    const count = word in counts ? counts[word] + 1 : 1;
    counts[word] = count;
    sum = (sum + count * word.length) & 0x3fffffff;
    start = stop + 1;
    if (start === corpus.length) start = 0;
  }
  return sum;
}
