function array_write_kernel(n) {
  const values=[0,0,0,0,0,0,0,0];
  for(let i=0;i<n;i++) { const slot=i%8; values[slot]=(values[slot]+i*5+slot)%1000003; }
  let sum=0;
  for(let i=0;i<8;i++) sum=(sum+values[i]*(i+3))%1000003;
  return sum;
}
