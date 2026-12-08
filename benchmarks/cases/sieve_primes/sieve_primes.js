function sieve_primes_kernel(n) {
  const flags=new Array(64).fill(0);
  let total=0;
  for(let i=0;i<n;i++) {
    const limit=48+(i%17);
    for(let k=0;k<limit;k++) flags[k]=1;
    flags[0]=0;flags[1]=0;
    for(let p=2;p*p<limit;p++) {
      if(flags[p]) {
        for(let m=p*p;m<limit;m+=p) flags[m]=0;
      }
    }
    for(let k=2;k<limit;k++) if(flags[k]) total+=k;
  }
  return total;
}
