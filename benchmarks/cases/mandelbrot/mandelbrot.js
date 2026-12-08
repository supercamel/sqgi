function mandelbrot_kernel(n) {
  let total=0;
  for(let i=0;i<n;i++) {
    const cx=-2.0+(i%64)*0.046875;
    const cy=-1.2+(Math.floor(i/64)%64)*0.0375;
    let zx=0.0,zy=0.0,k=0;
    while(k<32 && zx*zx+zy*zy<=4.0) {
      const nx=zx*zx-zy*zy+cx;
      zy=2.0*zx*zy+cy;
      zx=nx;
      k++;
    }
    total+=k;
  }
  return total;
}
