#pragma once

BENCH_NOINLINE double fft_radix2(Int n) {
    double re[16]={},im[16]={};
    double total=0.0;
    const double pi2=6.283185307179586;
    for(Int iter=0;iter<n;++iter) {
        double phase=static_cast<double>(iter%19)*0.1;
        for(int k=0;k<16;++k) {
            re[k]=std::sin(phase+k*0.39269908169872414)+0.5*std::cos(k*0.7853981633974483);
            im[k]=0.0;
        }
        int j=0;
        for(int i=1;i<16;++i) {
            int bit=8;
            while((j&bit)!=0) { j^=bit; bit>>=1; }
            j^=bit;
            if(i<j) {
                double tr=re[i];re[i]=re[j];re[j]=tr;
                double ti=im[i];im[i]=im[j];im[j]=ti;
            }
        }
        for(int len=2;len<=16;len<<=1) {
            double ang=-pi2/static_cast<double>(len);
            double wlen_r=std::cos(ang),wlen_i=std::sin(ang);
            int half=len>>1;
            for(int i=0;i<16;i+=len) {
                double wr=1.0,wi=0.0;
                for(int k=0;k<half;++k) {
                    double u_r=re[i+k],u_i=im[i+k];
                    double v_r=re[i+k+half]*wr-im[i+k+half]*wi;
                    double v_i=re[i+k+half]*wi+im[i+k+half]*wr;
                    re[i+k]=u_r+v_r; im[i+k]=u_i+v_i;
                    re[i+k+half]=u_r-v_r; im[i+k+half]=u_i-v_i;
                    double nwr=wr*wlen_r-wi*wlen_i;
                    wi=wr*wlen_i+wi*wlen_r;
                    wr=nwr;
                }
            }
        }
        total+=re[1]*re[1]+im[1]*im[1]+re[3]*0.25;
    }
    return total;
}
