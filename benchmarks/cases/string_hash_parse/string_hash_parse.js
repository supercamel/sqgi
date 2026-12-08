function string_hash_parse_kernel(n) {
  const words=['alpha123','beta4567','gamma89','delta0123','eps9999','zeta42','eta1024','theta777'];
  let total=0;
  for(let i=0;i<n;i++) {
    const s=words[i&7];
    let h=2166136261|0,num=0;
    for(let k=0;k<s.length;k++) {
      const ch=s.charCodeAt(k);
      h=Math.imul(h^ch,16777619)&0x7FFFFFFF;
      if(ch>=48&&ch<=57) num=num*10+(ch-48);
    }
    total+=(h&65535)+num;
  }
  return total;
}
