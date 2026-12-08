#pragma once

BENCH_NOINLINE double ray_sphere(Int n) {
    const double sx[4]={-1.2,0.0,1.3,0.2},sy[4]={0.3,-0.4,0.5,1.1},sz[4]={4.0,3.2,4.5,5.0},sr[4]={0.8,0.7,0.9,0.6};
    const double lx=0.5773502691896258,ly=0.5773502691896258,lz=-0.5773502691896258;
    double total=0.0;
    for(Int i=0;i<n;++i) {
        double dx=static_cast<double>((i%23)-11)*0.08;
        double dy=static_cast<double>(((i*7)%19)-9)*0.08;
        double dz=1.0;
        double inv=1.0/std::sqrt(dx*dx+dy*dy+dz*dz);
        dx*=inv; dy*=inv; dz*=inv;
        double best_t=1e9;
        int best_s=-1;
        for(int s=0;s<4;++s) {
            double ocx=-sx[s],ocy=-sy[s],ocz=-sz[s];
            double b=ocx*dx+ocy*dy+ocz*dz;
            double c=ocx*ocx+ocy*ocy+ocz*ocz-sr[s]*sr[s];
            double disc=b*b-c;
            if(disc>0.0) {
                double t=-b-std::sqrt(disc);
                if(t>0.001&&t<best_t) { best_t=t; best_s=s; }
            }
        }
        if(best_s>=0) {
            double nx=(dx*best_t-sx[best_s])/sr[best_s];
            double ny=(dy*best_t-sy[best_s])/sr[best_s];
            double nz=(dz*best_t-sz[best_s])/sr[best_s];
            double ndl=nx*lx+ny*ly+nz*lz;
            total+=ndl>0.0?ndl:0.05;
        }
    }
    return total;
}
