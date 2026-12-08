function array_append_kernel(n) {
  const values=[];
  for(let i=0;i<n;i++) values.push(i%251);
  let sum=0;
  for(let i=0;i<n;i++) sum=(sum+values[i]*((i%7)+1))%1000003;
  return sum+values.length*13;
}
