#pragma once

BENCH_NOINLINE double nbody_step(Int n) {
    double px[4]={0.0,1.0,-1.0,0.25},py[4]={0.0,0.5,-0.5,1.25},pz[4]={0.0,-0.25,0.75,-0.5};
    double vx[4]={0.0,-0.1,0.1,0.05},vy[4]={0.0,0.2,-0.15,-0.05},vz[4]={0.0,0.05,-0.05,0.1};
    const double m[4]={1.0,0.25,0.125,0.0625};
    for(Int s=0;s<n;++s) {
        for(Int i=0;i<4;++i) {
            for(Int j=i+1;j<4;++j) {
                double dx=px[j]-px[i],dy=py[j]-py[i],dz=pz[j]-pz[i];
                double d2=dx*dx+dy*dy+dz*dz+0.01;
                double inv=0.005/(d2*std::sqrt(d2));
                double fi=m[j]*inv,fj=m[i]*inv;
                vx[i]+=dx*fi;vy[i]+=dy*fi;vz[i]+=dz*fi;
                vx[j]-=dx*fj;vy[j]-=dy*fj;vz[j]-=dz*fj;
            }
        }
        for(Int i=0;i<4;++i) {
            px[i]+=vx[i]*0.005;py[i]+=vy[i]*0.005;pz[i]+=vz[i]*0.005;
        }
    }
    double total=0.0;
    for(Int i=0;i<4;++i) total+=px[i]+py[i]*2.0+pz[i]*3.0+vx[i]*0.5+vy[i]*0.25+vz[i]*0.125;
    return total;
}
