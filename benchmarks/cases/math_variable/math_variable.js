function math_variable_kernel(n) {
  let total=0.0;
  for(let i=0;i<n;i++) {
    const x=((i%97)+1)*0.01;
    total+=Math.sqrt(x)+Math.sin(x)+Math.cos(x)+Math.log(x)+Math.atan2(x,0.75)+Math.pow(x,1.125);
  }
  return total;
}
