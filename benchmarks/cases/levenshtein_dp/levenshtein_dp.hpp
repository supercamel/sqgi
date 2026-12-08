#pragma once

BENCH_NOINLINE Int levenshtein_dp(Int n) {
    Int prev[13]={},curr[13]={},a[12]={},b[12]={};
    Int total=0;
    for(Int iter=0;iter<n;++iter) {
        for(int i=0;i<12;++i) { a[i]=(iter+i*5)%6; b[i]=(iter*3+i*7+1)%6; }
        for(int j=0;j<=12;++j) prev[j]=j;
        for(int i=1;i<=12;++i) {
            curr[0]=i;
            Int ai=a[i-1];
            for(int j=1;j<=12;++j) {
                Int cost=ai==b[j-1]?0:1;
                Int del=prev[j]+1,ins=curr[j-1]+1,sub=prev[j-1]+cost;
                Int m=del<ins?del:ins;
                if(sub<m) m=sub;
                curr[j]=m;
            }
            for(int j=0;j<=12;++j) prev[j]=curr[j];
        }
        total+=prev[12];
    }
    return total;
}
