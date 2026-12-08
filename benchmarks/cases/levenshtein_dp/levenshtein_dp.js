function levenshtein_dp_kernel(n) {
  const prev=new Array(13).fill(0),curr=new Array(13).fill(0),a=new Array(12).fill(0),b=new Array(12).fill(0);
  let total=0;
  for(let iter=0;iter<n;iter++) {
    for(let i=0;i<12;i++) { a[i]=(iter+i*5)%6; b[i]=(iter*3+i*7+1)%6; }
    for(let j=0;j<=12;j++) prev[j]=j;
    for(let i=1;i<=12;i++) {
      curr[0]=i;
      const ai=a[i-1];
      for(let j=1;j<=12;j++) {
        const cost=ai===b[j-1]?0:1;
        const del=prev[j]+1,ins=curr[j-1]+1,sub=prev[j-1]+cost;
        let m=del<ins?del:ins;
        if(sub<m) m=sub;
        curr[j]=m;
      }
      for(let j=0;j<=12;j++) prev[j]=curr[j];
    }
    total+=prev[12];
  }
  return total;
}
