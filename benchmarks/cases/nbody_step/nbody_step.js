function nbody_step_kernel(n) {
  const px=[0.0,1.0,-1.0,0.25],py=[0.0,0.5,-0.5,1.25],pz=[0.0,-0.25,0.75,-0.5];
  const vx=[0.0,-0.1,0.1,0.05],vy=[0.0,0.2,-0.15,-0.05],vz=[0.0,0.05,-0.05,0.1];
  const m=[1.0,0.25,0.125,0.0625];
  for(let s=0;s<n;s++) {
    for(let i=0;i<4;i++) {
      for(let j=i+1;j<4;j++) {
        const dx=px[j]-px[i],dy=py[j]-py[i],dz=pz[j]-pz[i];
        const d2=dx*dx+dy*dy+dz*dz+0.01;
        const inv=0.005/(d2*Math.sqrt(d2));
        const fi=m[j]*inv,fj=m[i]*inv;
        vx[i]+=dx*fi;vy[i]+=dy*fi;vz[i]+=dz*fi;
        vx[j]-=dx*fj;vy[j]-=dy*fj;vz[j]-=dz*fj;
      }
    }
    for(let i=0;i<4;i++) {
      px[i]+=vx[i]*0.005;py[i]+=vy[i]*0.005;pz[i]+=vz[i]*0.005;
    }
  }
  let total=0.0;
  for(let i=0;i<4;i++) total+=px[i]+py[i]*2.0+pz[i]*3.0+vx[i]*0.5+vy[i]*0.25+vz[i]*0.125;
  return total;
}
