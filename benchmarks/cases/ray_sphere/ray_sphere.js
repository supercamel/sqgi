function ray_sphere_kernel(n) {
  const sx=[-1.2,0.0,1.3,0.2],sy=[0.3,-0.4,0.5,1.1],sz=[4.0,3.2,4.5,5.0],sr=[0.8,0.7,0.9,0.6];
  const lx=0.5773502691896258,ly=0.5773502691896258,lz=-0.5773502691896258;
  let total=0.0;
  for(let i=0;i<n;i++) {
    let dx=((i%23)-11)*0.08,dy=(((i*7)%19)-9)*0.08,dz=1.0;
    const inv=1.0/Math.sqrt(dx*dx+dy*dy+dz*dz);
    dx*=inv; dy*=inv; dz*=inv;
    let best_t=1e9,best_s=-1;
    for(let s=0;s<4;s++) {
      const ocx=-sx[s],ocy=-sy[s],ocz=-sz[s];
      const b=ocx*dx+ocy*dy+ocz*dz;
      const c=ocx*ocx+ocy*ocy+ocz*ocz-sr[s]*sr[s];
      const disc=b*b-c;
      if(disc>0.0) {
        const t=-b-Math.sqrt(disc);
        if(t>0.001&&t<best_t) { best_t=t; best_s=s; }
      }
    }
    if(best_s>=0) {
      const nx=(dx*best_t-sx[best_s])/sr[best_s];
      const ny=(dy*best_t-sy[best_s])/sr[best_s];
      const nz=(dz*best_t-sz[best_s])/sr[best_s];
      const ndl=nx*lx+ny*ly+nz*lz;
      total+=ndl>0.0?ndl:0.05;
    }
  }
  return total;
}
