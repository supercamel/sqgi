function array_read_kernel(n) {
  const a=[1,2,3,4]; let sum=0;
  for(let i=0;i<n;i++) sum+=a[i%4];
  return sum;
}
