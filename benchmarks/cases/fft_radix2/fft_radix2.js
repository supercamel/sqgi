function fft_radix2_kernel(n) {
  const re=new Array(16).fill(0.0),im=new Array(16).fill(0.0);
  let total=0.0;
  const pi2=6.283185307179586;
  for(let iter=0;iter<n;iter++) {
    const phase=(iter%19)*0.1;
    for(let k=0;k<16;k++) {
      re[k]=Math.sin(phase+k*0.39269908169872414)+0.5*Math.cos(k*0.7853981633974483);
      im[k]=0.0;
    }
    let j=0;
    for(let i=1;i<16;i++) {
      let bit=8;
      while((j&bit)!==0) { j^=bit; bit>>=1; }
      j^=bit;
      if(i<j) {
        const tr=re[i];re[i]=re[j];re[j]=tr;
        const ti=im[i];im[i]=im[j];im[j]=ti;
      }
    }
    for(let len=2;len<=16;len<<=1) {
      const ang=-pi2/len,wlen_r=Math.cos(ang),wlen_i=Math.sin(ang),half=len>>1;
      for(let i=0;i<16;i+=len) {
        let wr=1.0,wi=0.0;
        for(let k=0;k<half;k++) {
          const u_r=re[i+k],u_i=im[i+k];
          const v_r=re[i+k+half]*wr-im[i+k+half]*wi;
          const v_i=re[i+k+half]*wi+im[i+k+half]*wr;
          re[i+k]=u_r+v_r; im[i+k]=u_i+v_i;
          re[i+k+half]=u_r-v_r; im[i+k+half]=u_i-v_i;
          const nwr=wr*wlen_r-wi*wlen_i;
          wi=wr*wlen_i+wi*wlen_r;
          wr=nwr;
        }
      }
    }
    total+=re[1]*re[1]+im[1]*im[1]+re[3]*0.25;
  }
  return total;
}
