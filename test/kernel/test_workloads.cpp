#include "workloads.h"
#include <iostream>
#include <map>
using namespace kernel_workloads;
using namespace sqkernel;
static unsigned cases=0;
static void check(bool ok,const std::string &why) {if(!ok)throw std::runtime_error(why);}
// Each row of the matrix and each component of the vector evolves in
// place. Keep the previous vector intact until every row has used it.
static double matrix_model(int n) {
    double a[3][3]={{1,.5,-.25},{-.75,1.25,.375},{.625,-.5,1.5}};
    double v[]={1.,-2.,.75},sum=0;
    for(int i=0;i<n;++i) {
        double next[3];
        for(int j=0;j<3;++j)
            next[j]=(a[j][0]*v[0]+a[j][1]*v[1]+a[j][2]*v[2])*.125;
        v[0]=next[0]+(i%5-2)*.01;
        v[1]=next[1]-(i%7-3)*.015;
        v[2]=next[2]+(i%11-5)*.005;
        double &cell=a[i%3][(i+1)%3];
        cell=cell*.99+v[i%3]*.001;
        sum=sum+v[0]*.25+v[1]*.5-v[2]*.125;
    }
    return sum+v[0]*3+v[1]*5+v[2]*7;
}
static double vector_model(int n) {
    double x[]={1.,-2.,.5},v[]={.125,-.25,.375},sum=0;
    auto dot=[&] {return x[0]*v[0]+x[1]*v[1]+x[2]*v[2];};
    for(int i=0;i<n;++i) {
        const double axis[]={.25,.5,-.75};
        const double drift[]={(i%11-5)*.01,(i%7-3)*.02,(i%5-2)*.015};
        double force[3];
        for(int j=0;j<3;++j) {
            int b=(j+1)%3,c=(j+2)%3;
            force[j]=v[b]*axis[c]-v[c]*axis[b]+drift[j]-x[j]*.0125;
            x[j]+=force[j]*.05;
        }
        for(int j=0;j<3;++j) {
            int b=(j+1)%3,c=(j+2)%3;
            v[j]+=(x[b]*force[c]-x[c]*force[b])*.0025;
        }
        double &next=x[(i+1)%3];
        next=next*.75+x[i%3]*.125;
        sum+=dot()*.0001;
    }
    return dot()+sum;
}
static void check_recurrence(const std::string &root,const char *file,double (*model)(int)) {
    Workload w={file,file,"recurrence",0,true};
    auto m=compile(source(root,w),std::string(file)+".sqk");
    size_t fn=function_index(*m,w);
    auto entry=prepare(*m,fn);
    for(int n:{-1,0,1,2,3,4,5,6,7,8,9,31,32,257,16000}) {
        const uint64_t count=n<0?0:n;
        for(uint64_t budget:{uint64_t(0),uint64_t(1),count,count+1,count+2}) {
            uint64_t arg=(uint64_t)n;
            Call a{&arg,123,budget,0},b=a;
            auto result=execute(entry,a),reference=interpret(*m,fn,b);
            auto expected=n<0?RequirementError:budget<=count?BudgetError:Success;
            std::string label=std::string(file)+" recurrence n="+std::to_string(n)+" fuel="+std::to_string(budget);
            check(result==expected && result==reference && a.fuel==b.fuel && a.result==b.result &&
                  a.error_line==b.error_line && a.error_function==b.error_function,label+" interpreter");
            check(a.result==(result==Success?bits(model(n)):123),label+" independent model");
            ++cases;
        }
    }
}
static void validate_path(const Fixture &f,uint64_t result) {
    int distance=bfs_distance(f);
    check(integer(result)==(distance<0?-1:distance+1),"A* shortest distance differs from BFS");
    if(distance<0)return;
    const auto path=f.data(2);std::vector<bool> seen(256,false);
    check(path[0]==f.arguments[4].value && path[result-1]==f.arguments[3].value,"A* endpoints");
    for(size_t i=0;i<result;++i) {
        check(path[i]<256,"A* path range");int cell=(int)path[i];
        check(!seen[cell]&&!f.data(0)[cell],"A* blocked cell or cycle");seen[cell]=true;
        if(i) {int previous=(int)path[i-1];check(std::abs(cell/16-previous/16)+std::abs(cell%16-previous%16)==1,"A* nonadjacent step");}
    }
}
// Check the index itself as well as the two implementations that walk it.
static void validate_buckets(const Fixture &f,uint64_t total) {
    uint64_t sum=0;
    for(int i=0;i<f.count;++i) {
        int q=int(f.data(3)[i]);
        uint64_t hits=0;
        for(int j=0;j<512;++j) {
            int p=int(f.data(2)[j]);
            int dx=(q%128)-(p%128),dy=(q/128)-(p/128);
            hits+=dx*dx+dy*dy<=9;
        }
        check(f.data(4)[i]==hits,"indexed query differs from exhaustive search");
        sum+=hits;
    }
    check(sum==total,"indexed query total");
}
static void compare(const Module &m,const Workload &w,Fixture fixture,Status expected=Success,uint64_t fuel=1000000) {
    size_t index=function_index(m,w);
    const auto &fn=m.functions[index];
    Fixture oracle=fixture,cpp=fixture;auto args=fixture.args(fn),oracle_args=oracle.args(fn);
    Call native{args.data(),0,fuel,0},reference{oracle_args.data(),0,fuel,0};
    Status actual=execute(m,index,native),wanted=interpret(m,index,reference);
    std::string label=std::string(w.name)+" n="+std::to_string(fixture.count)+" "+fixture.pattern;
    check(actual==expected && actual==wanted,label+" status");
    check(native.result==reference.result && native.fuel==reference.fuel && native.error_line==reference.error_line &&
          native.error_function==reference.error_function,label+" result/fuel/error location");
    check(fixture.buffers==oracle.buffers,label+" interpreter memory mismatch");
    if(actual==Success) {
        uint64_t result=model(w,cpp);
        check(native.result==result && fixture.buffers==cpp.buffers,label+" independent C++ mismatch");
        if(std::string(w.name)=="astar")validate_path(fixture,native.result);
        if(std::string(w.name)=="bucket_walk") validate_buckets(fixture,native.result);
        if(std::string(w.name)=="polygon_probe" && fixture.pattern=="boundary") {
            check(native.result==uint64_t(fixture.count),"polygon edge inclusion");
            for(int i=0;i<fixture.count;++i) check(!fixture.data(2)[i],"polygon edge distance");
        }
    }
    ++cases;
}
int main(int argc,char **argv) {
    if(!supported())return 77;
    try {
        std::string root=argc>1?argv[1]:".";std::map<std::string,std::shared_ptr<Module>> modules;
        check_recurrence(root,"matrix",matrix_model);
        check_recurrence(root,"vector",vector_model);
        for(auto w:workloads()) {
            auto &m=modules[w.file];if(!m)m=compile(source(root,w),std::string(w.file)+".sqk");
            // Every timed input also runs against the interpreter in CTest.
            for(auto batch:batches(w,false)) compare(*m,w,make(w,batch.size,42,batch.pattern));
            if(std::string(w.name)=="astar") {
                for(auto pattern:{"blocked-start","blocked-goal"})compare(*m,w,make(w,256,42,pattern));
                for(unsigned seed=0;seed<40;++seed)compare(*m,w,make(w,256,seed,"random"));
                // Adjacent linear indices 15/16 are on different rows.
                auto row=make(w,256,1,"open");row.arguments[3].value=15;row.arguments[4].value=16;compare(*m,w,row);
                for(uint64_t fuel:{0,1,255,256,257,1000,10000})compare(*m,w,make(w,256,42,"maze"),BudgetError,fuel);
                auto bad=make(w,256);bad.arguments[3].value=256;compare(*m,w,bad,RequirementError);
                bad=make(w,256);bad.data(0)[127]=2;compare(*m,w,bad,RequirementError);
            } else {
                for(int n:{0,1,2,7,w.capacity-1,w.capacity})for(unsigned seed=0;seed<4;++seed)compare(*m,w,make(w,n,seed));
                for(int n:{-1,w.capacity+1})compare(*m,w,make(w,n),RequirementError);
                for(uint64_t fuel:{0,1,3})compare(*m,w,make(w,w.capacity),BudgetError,fuel);
                std::string name=w.name;
                if(name=="span_copy" || name=="span_fill") {
                    // Move each span one cell past the end of its own view.
                    auto dst=make(w,9);
                    if(name=="span_copy") {
                        auto src=dst;
                        src.arguments[2].value=src.cells(0)-8;
                        compare(*m,w,src,RequirementError);
                        dst.arguments[3].value=dst.cells(1)-8;
                    } else dst.arguments[1].value=dst.cells(0)-8;
                    compare(*m,w,dst,RequirementError);
                    for(uint64_t fuel:{7,8,9,10})
                        compare(*m,w,make(w,9),fuel<10?BudgetError:Success,fuel);
                }
                if(name=="grid_cost") {
                    auto blocked=make(w,32,42,"open");
                    blocked.data(0)[0]=0;
                    compare(*m,w,blocked);
                }
                if(name=="image"||name=="histogram")for(int index:{0,7,1023}) {
                    auto bad=make(w,w.capacity);bad.data(0)[index]=name=="image"?256:16;compare(*m,w,bad,RequirementError);
                }
                if(name=="particles"||name=="stencil"||name=="wide_filter") {
                    auto f=make(w,w.capacity);
                    for(int step=0;step<30;++step){compare(*m,w,f);model(w,f);if(name=="stencil")std::swap(f.buffers[0],f.buffers[1]);}
                }
            }
        }
        std::cout<<cases<<" workload cases passed ("<<backend_name()<<")\n";return 0;
    } catch(const std::exception &e){std::cerr<<e.what()<<"\n";return 1;}
}
