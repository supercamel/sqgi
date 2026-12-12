class BrushSample {
  constructor(x, y, p) { this.x = x; this.y = y; this.pressure = p; }
  smooth(x, y, p) {
    return new BrushSample(this.x + (x - this.x) * 0.25, this.y + (y - this.y) * 0.25,
                      this.pressure + (p - this.pressure) * 0.5);
  }
}
class BrushStroke {
  constructor() { this.last = new BrushSample(0, 0, 0); }
  sampleBrush(x, y, p) {
    const prev = this.last;
    this.last = prev.smooth(x, y, p);
    return {start: prev, finish: this.last};
  }
}

function brush_history_kernel(n) {
  const brush = new BrushStroke();
  const history = Array(8).fill(brush.last);
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const segment = brush.sampleBrush((i & 63) / 4, (i * 7 & 127) / 8, (i & 15) / 16);
    const old = history[i & 7];
    history[i & 7] = segment.finish;
    total += (segment.finish.x - old.x) * segment.start.pressure + old.y * segment.finish.pressure;
  }
  return total;
}
