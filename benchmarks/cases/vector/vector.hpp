#pragma once

struct Vec3 {
    std::array<double,3> values;
    Vec3(double x,double y,double z):values{{x,y,z}} {}
    double get(Int i) const { return values[i]; }
    void set(Int i,double v) { values[i]=v; }
    Vec3 operator+(const Vec3 &o) const { return {values[0]+o.values[0],values[1]+o.values[1],values[2]+o.values[2]}; }
    Vec3 operator-(const Vec3 &o) const { return {values[0]-o.values[0],values[1]-o.values[1],values[2]-o.values[2]}; }
    Vec3 operator*(double s) const { return {values[0]*s,values[1]*s,values[2]*s}; }
    double dot(const Vec3 &o) const { return values[0]*o.values[0]+values[1]*o.values[1]+values[2]*o.values[2]; }
    Vec3 cross(const Vec3 &o) const {
        return {values[1]*o.values[2]-values[2]*o.values[1],values[2]*o.values[0]-values[0]*o.values[2],values[0]*o.values[1]-values[1]*o.values[0]};
    }
};
BENCH_NOINLINE double vector_kernel(Int n) {
    Vec3 pos(1,-2,0.5),vel(0.125,-0.250,0.375),axis(0.25,0.5,-0.75);
    double checksum=0;
    for(Int i=0;i<n;++i) {
        Vec3 wind(((i%11)-5.0)*0.01,((i%7)-3.0)*0.02,((i%5)-2.0)*0.015);
        Vec3 force=vel.cross(axis)+wind-pos*0.0125;
        pos=pos+force*0.05;
        vel=vel+pos.cross(force)*0.0025;
        Int idx=i%3,next=(idx+1)%3;
        pos.set(next,pos.get(next)*0.75+pos.get(idx)*0.125);
        checksum=checksum+pos.dot(vel)*0.0001;
    }
    return pos.dot(vel)+checksum;
}
using Payload = std::array<Int,3>;
