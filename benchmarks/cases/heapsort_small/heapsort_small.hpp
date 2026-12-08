#pragma once

BENCH_NOINLINE Int heapsort_small(Int n) {
    Int a[32]={};
    Int seed=13579,total=0;
    for(Int i=0;i<n;++i) {
        for(int k=0;k<32;++k) {
            seed=(seed*1103515245+12345)&0x7FFFFFFF;
            a[k]=seed%10000;
        }
        for(int start=15;start>=0;--start) {
            int root=start;
            while(root*2+1<32) {
                int child=root*2+1;
                if(child+1<32 && a[child]<a[child+1]) ++child;
                if(a[root]<a[child]) {
                    Int tmp=a[root];a[root]=a[child];a[child]=tmp;root=child;
                } else break;
            }
        }
        for(int end=31;end>0;--end) {
            Int tmp=a[end];a[end]=a[0];a[0]=tmp;
            int root=0;
            while(root*2+1<end) {
                int child=root*2+1;
                if(child+1<end && a[child]<a[child+1]) ++child;
                if(a[root]<a[child]) {
                    Int t2=a[root];a[root]=a[child];a[child]=t2;root=child;
                } else break;
            }
        }
        total+=a[0]+a[15]*3+a[31]*7;
    }
    return total;
}
