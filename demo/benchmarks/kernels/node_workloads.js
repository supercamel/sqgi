'use strict';
// Numeric counterparts to the demo kernels. Fixtures and expected outputs are
// exported by the native suite, so both runtimes use precisely the same data.
const fs = require('node:fs');
const assert = require('node:assert/strict');
const operations = {
    geometry(b,n) {
        const a=b[0],o=b[1];
        for(let i=0;i<n;++i){o[3*i]=a[3*i]*1.5+2;o[3*i+1]=a[3*i+1]*1.5-1;o[3*i+2]=a[3*i+2]*1.5+0.5;}
        return 0;
    },
    sum(b,n) {const a=b[0];let sum=0;for(let i=0;i<n;++i)sum+=a[i];return sum;},
    dot(b,n) {const a=b[0],c=b[1];let sum=0;for(let i=0;i<n;++i)sum+=a[i]*c[i];return sum;},
    prefix(b,n) {const a=b[0],o=b[1];let sum=0;for(let i=0;i<n;++i){sum+=a[i];o[i]=sum;}return 0;},
    particles(b,n) {
        const p=b[0];
        for(let i=0;i<n;++i)if(p[5*i+4]!==0){
            let x=p[5*i],y=p[5*i+1],vx=p[5*i+2],vy=p[5*i+3];
            vy-=9*0.125;x+=vx*0.125;y+=vy*0.125;
            if(x<0){x=0;vx=-vx;}if(x>10){x=10;vx=-vx;}if(y<0){y=0;vy=-vy*0.8;}
            p[5*i]=x;p[5*i+1]=y;p[5*i+2]=vx;p[5*i+3]=vy;
        }
        return 0;
    },
    image(b,n) {
        const a=b[0],o=b[1];
        for(let i=0;i<n;++i)o[i]=Math.min(255,Math.max(0,a[i]+16))>=128?255:0;
        return 0;
    },
    matrix(b,n) {
        const a=b[0],c=b[1],o=b[2];
        for(let r=0;r<n;++r)for(let col=0;col<n;++col){let sum=0;for(let k=0;k<n;++k)sum+=a[r*16+k]*c[k*16+col];o[r*16+col]=sum;}
        return 0;
    },
    routing(b,n) {
        const a=b[0],o=b[1];let total=0;
        for(let i=0;i<n;++i){const hit=a[4*i+2]>=4&&a[4*i]<=8&&a[4*i+3]>=4&&a[4*i+1]<=8;o[i]=hit?1:0;total+=hit?1:0;}
        return total;
    },
    histogram(b,n) {
        const a=b[0],o=b[1];
        for(let i=0;i<16;++i)o[i]=0;
        for(let i=0;i<n;++i)++o[a[i]];
        return 0;
    },
    stencil(b,n) {
        const a=b[0],o=b[1];
        for(let i=0;i<n*n;++i)o[i]=a[i];
        for(let r=1;r<n-1;++r)for(let c=1;c<n-1;++c){const i=r*n+c;o[i]=(a[i-1]+a[i+1]+a[i-n]+a[i+n])*0.25;}
        return 0;
    },
    span_fill(b,n) {
        const dst=b[0];
        for(let i=3;i<3+n;++i)dst[i]=-23;
        return 0;
    },
    span_copy(b,n) {
        const src=b[0],dst=b[1];
        for(let i=0;i<n;++i)dst[i+5]=src[i+2];
        return 0;
    },
    bucket_walk(b,n) {
        const [head,links,samples,queries,hits]=b;
        let total=0;
        for(let i=0;i<n;++i) {
            const x=queries[i]%128,y=Math.trunc(queries[i]/128);
            const row=Math.trunc(y/8),col=Math.trunc(x/8);
            let found=0;
            for(let r=row-1;r<=row+1;++r)for(let c=col-1;c<=col+1;++c) {
                if(r<0||r>=16||c<0||c>=16)continue;
                for(let j=head[16*r+c];j>=0;j=links[j]) {
                    const dx=samples[j]%128-x,dy=Math.trunc(samples[j]/128)-y;
                    if(dx*dx+dy*dy<=9)++found;
                }
            }
            hits[i]=found;
            total+=found;
        }
        return total;
    },
    polygon_probe(b,n) {
        const [vertices,points,out]=b;
        let inside=0;
        for(let i=0;i<n;++i) {
            const x=points[2*i],y=points[2*i+1];
            let ax=vertices[12],ay=vertices[13],best=Infinity,odd=false;
            for(let j=0;j<14;j+=2) {
                const bx=vertices[j],by=vertices[j+1],dx=bx-ax,dy=by-ay;
                if((ay>y)!==(by>y) && x<ax+(y-ay)*dx/dy)odd=!odd;
                const length=dx*dx+dy*dy;
                const t=length===0?0:Math.max(0,Math.min(1,((x-ax)*dx+(y-ay)*dy)/length));
                const ex=x-(ax+t*dx),ey=y-(ay+t*dy);
                best=Math.min(best,ex*ex+ey*ey);
                ax=bx;ay=by;
            }
            if(odd||best===0)++inside;
            out[i]=odd&&best>0?-best:best;
        }
        return inside;
    },
    grid_cost(b,n) {
        const [toll,cost]=b;
        for(let y=0;y<n;++y)for(let x=0;x<n;++x) {
            const i=y*n+x;
            let best=i===0?0:-1;
            if(x>0)best=cost[i-1];
            if(y>0 && cost[i-n]>=0 && (best<0||cost[i-n]<best))best=cost[i-n];
            cost[i]=toll[i]>0&&best>=0?best+toll[i]:-1;
        }
        return 0;
    },
    masked_sum(b,n) {
        const [mask,values]=b;
        let sum=0;
        for(let i=0;i<n;++i)if(mask[i]!==0)sum+=values[i];
        return sum;
    },
    wide_filter(b,n) {
        const [samples,state]=b;
        for(let i=0;i<n;++i)for(let j=0;j<32;++j)
            state[j]=state[j]*0.5+samples[i*32+j];
        let energy=0;
        for(let j=0;j<32;++j)energy+=state[j]*state[j];
        return energy;
    }
};
// Only these buffers contain integer cells. Keep coordinates and filter
// inputs in Float64Array even during the separate integer storage trial.
const integerBuffers={image:[0,1],histogram:[0,1],routing:[1],span_fill:[0],
    bucket_walk:[0,1,2,3,4],grid_cost:[0,1],masked_sum:[0]};
let sink=0;
const fixtures=JSON.parse(fs.readFileSync(process.argv[2],'utf8'));
const cases=[];
const integers32=process.argv[3]==='int32';
for(const test of fixtures.cases) {
    if(integers32&&!integerBuffers[test.workload])continue;
    if(test.workload==='astar')continue; // Separate A* runner includes BFS.
    const operation=operations[test.workload];assert.ok(operation);
    let buffers;
    const storage=index=>integers32&&integerBuffers[test.workload].includes(index)?Int32Array:Float64Array;
    const reset=()=>{buffers=test.initial.map((b,i)=>storage(i).from(b));};
    const check=expected=>{
        for(let b=0;b<buffers.length;++b)for(let i=0;i<buffers[b].length;++i)
            assert.equal(buffers[b][i],storage(b)===Int32Array?(expected[b][i]|0):expected[b][i],`${test.workload}/${test.size}/${test.pattern} buffer ${b} cell ${i}`);
    };
    reset();assert.equal(operation(buffers,test.size),test.result);check(test.expected);
    reset();for(let i=0;i<test.repetitions;++i)operation(buffers,test.size);check(test.repeated_expected);
    function batch(repetitions) {
        reset(); // Same starting state for each sample; allocation is untimed.
        const start=process.hrtime.bigint();
        for(let i=0;i<repetitions;++i)sink=operation(buffers,test.size)+buffers[buffers.length-1][0];
        return Number(process.hrtime.bigint()-start)/repetitions;
    }
    const repetitions=test.timing_repetitions;
    assert.ok(Number.isInteger(repetitions)&&repetitions>0);
    const warmStart=process.hrtime.bigint();
    do {batch(repetitions);} while(process.hrtime.bigint()-warmStart<100000000n);
    const samples=Array.from({length:9},()=>batch(repetitions)).sort((a,b)=>a-b);
    cases.push({workload:test.workload,size:test.size,pattern:test.pattern,repetitions,
        node_ns:samples[4],min_ns:samples[0],max_ns:samples[8],samples:9});
}
console.log(JSON.stringify({node:process.version,v8:process.versions.v8,storage:integers32?'Int32Array integer buffers':'Float64Array',cases,sink},null,2));
