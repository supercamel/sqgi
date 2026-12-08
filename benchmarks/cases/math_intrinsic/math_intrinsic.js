function math_intrinsic_kernel(n) {
  let total=0.0;
  for(let i=0;i<n;i++) {
    const x=(i%97)+1;
    total+=Math.sqrt(x)+Math.sin(0.0)+Math.cos(0.0);
    total+=Math.abs(-3.5)+Math.floor(1.75)+Math.ceil(1.25);
    total+=Math.pow(1.0001,i%5);
  }
  return total;
}
