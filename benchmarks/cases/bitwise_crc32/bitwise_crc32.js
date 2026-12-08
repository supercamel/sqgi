function bitwise_crc32_kernel(n) {
  let state=2463534242>>>0,total=0;
  for(let i=0;i<n;i++) {
    let crc=0xFFFFFFFF>>>0;
    for(let b=0;b<8;b++) {
      state=(state^((state<<13)>>>0))>>>0;
      state=(state^(state>>>17))>>>0;
      state=(state^((state<<5)>>>0))>>>0;
      crc=(crc^(state&255))>>>0;
      for(let bit=0;bit<8;bit++) {
        if((crc&1)!==0) crc=((crc>>>1)^0xEDB88320)>>>0;
        else crc=crc>>>1;
      }
    }
    crc=(crc^0xFFFFFFFF)>>>0;
    total+=crc&65535;
  }
  return total;
}
