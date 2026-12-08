function array_float_kernel(n) {
  const a=[0.5,1.5,2.5,3.5]; let sum=0.0;
  for(let i=0;i<n;i++) sum+=a[i%4];
  return sum;
}
