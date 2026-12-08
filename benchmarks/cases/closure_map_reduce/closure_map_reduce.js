function make_affine_closure(scale,bias) {
  return (x)=>x*scale+bias;
}
function apply_sum16(offset,fn) {
  let s=0;
  for(let k=0;k<16;k++) s+=fn(offset+k);
  return s;
}
function closure_map_reduce_kernel(n) {
  const f1=make_affine_closure(3,7),f2=make_affine_closure(5,-2);
  let total=0;
  for(let i=0;i<n;i++) total+=apply_sum16(i%11,(i&1)===0?f1:f2);
  return total;
}
