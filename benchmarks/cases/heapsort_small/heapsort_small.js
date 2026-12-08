function heapsort_small_kernel(n) {
  const a=new Array(32).fill(0);
  let seed=13579,total=0;
  for(let i=0;i<n;i++) {
    for(let k=0;k<32;k++) {
      seed=(Math.imul(seed,1103515245)+12345)&0x7FFFFFFF;
      a[k]=seed%10000;
    }
    for(let start=15;start>=0;start--) {
      let root=start;
      while(root*2+1<32) {
        let child=root*2+1;
        if(child+1<32 && a[child]<a[child+1]) child++;
        if(a[root]<a[child]) {
          const tmp=a[root];a[root]=a[child];a[child]=tmp;root=child;
        } else break;
      }
    }
    for(let end=31;end>0;end--) {
      const tmp=a[end];a[end]=a[0];a[0]=tmp;
      let root=0;
      while(root*2+1<end) {
        let child=root*2+1;
        if(child+1<end && a[child]<a[child+1]) child++;
        if(a[root]<a[child]) {
          const t2=a[root];a[root]=a[child];a[child]=t2;root=child;
        } else break;
      }
    }
    total+=a[0]+a[15]*3+a[31]*7;
  }
  return total;
}
