#pragma once

BENCH_NOINLINE double matrix(Int n) {
    double a[3][3]={{1,0.5,-0.25},{-0.75,1.25,0.375},{0.625,-0.5,1.5}},v[]={1,-2,0.75};
    double checksum=0;
    for(Int i=0;i<n;++i) {
        double x=a[0][0]*v[0]+a[0][1]*v[1]+a[0][2]*v[2];
        double y=a[1][0]*v[0]+a[1][1]*v[1]+a[1][2]*v[2];
        double z=a[2][0]*v[0]+a[2][1]*v[1]+a[2][2]*v[2];
        v[0]=x*0.125+((i%5)-2.0)*0.01;
        v[1]=y*0.125-((i%7)-3.0)*0.015;
        v[2]=z*0.125+((i%11)-5.0)*0.005;
        a[i%3][(i+1)%3]=a[i%3][(i+1)%3]*0.99+v[i%3]*0.001;
        checksum=checksum+v[0]*0.25+v[1]*0.5-v[2]*0.125;
    }
    return checksum+v[0]*3+v[1]*5+v[2]*7;
}
