function closure_pipeline_kernel(n) {
  function makeStage(bias) {
    let state = bias;
    return function(v) {
      state = (state * 5 + v + bias) & 4095;
      return state;
    };
  }
  const stages = [makeStage(1), makeStage(3), makeStage(7), makeStage(9)];
  let sum = 0;
  for (let i = 0; i < n; i++) {
    if ((i & 31) === 31) stages[(i >> 5) & 3] = makeStage(sum & 255);
    let v = i & 127;
    for (const stage of stages) v = stage(v);
    sum = (sum + v) & 0x3fffffff;
  }
  return sum;
}
