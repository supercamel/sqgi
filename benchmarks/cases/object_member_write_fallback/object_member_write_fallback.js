function object_member_write_fallback_kernel(n) {
  const state={active:[1,2,3],spare:[4,5,6],label:'init'}; let sum=0;
  for(let i=0;i<n;i++) {
    const previous=state.active; state.active=state.spare; state.spare=previous;
    state.label=(i%2)===0?'even':'odd';
    state.active[i%3]=(state.active[i%3]+i+state.label.length)%997;
    sum=(sum+state.active[(i+1)%3]+state.spare[(i+2)%3])%1000003;
  }
  return sum+state.active[0]*3+state.active[1]*5+state.spare[2]*7+state.label.length;
}
