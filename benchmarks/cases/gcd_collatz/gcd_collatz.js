function gcd_collatz_kernel(n) {
  let total=0;
  for(let i=0;i<n;i++) {
    let a=1000+i*7,b=357+(i%97)*13;
    while(b!==0) { const t=a%b; a=b; b=t; }
    let x=1+(i%127)+(a%16),steps=0;
    while(x>1) {
      if((x%2)===0) x=x/2;
      else x=x*3+1;
      steps++;
    }
    total+=a+steps;
  }
  return total;
}
