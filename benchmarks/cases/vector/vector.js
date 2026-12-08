class Vec3 {
  constructor(x=0.0,y=0.0,z=0.0) { this.values=[x,y,z]; }
  get(i) { return this.values[i]; }
  set(i,v) { this.values[i]=v; return v; }
  add(o) { return new Vec3(this.values[0]+o.values[0],this.values[1]+o.values[1],this.values[2]+o.values[2]); }
  sub(o) { return new Vec3(this.values[0]-o.values[0],this.values[1]-o.values[1],this.values[2]-o.values[2]); }
  mul(s) { return new Vec3(this.values[0]*s,this.values[1]*s,this.values[2]*s); }
  dot(o) { return this.values[0]*o.values[0]+this.values[1]*o.values[1]+this.values[2]*o.values[2]; }
  cross(o) { return new Vec3(this.values[1]*o.values[2]-this.values[2]*o.values[1],this.values[2]*o.values[0]-this.values[0]*o.values[2],this.values[0]*o.values[1]-this.values[1]*o.values[0]); }
}
function vector_kernel(n) {
  let pos=new Vec3(1.0,-2.0,0.5),vel=new Vec3(0.125,-0.250,0.375),axis=new Vec3(0.25,0.5,-0.75),checksum=0.0;
  for(let i=0;i<n;i++) {
    const wind=new Vec3(((i%11)-5.0)*0.01,((i%7)-3.0)*0.02,((i%5)-2.0)*0.015);
    const force=vel.cross(axis).add(wind).sub(pos.mul(0.0125));
    pos=pos.add(force.mul(0.05));
    vel=vel.add(pos.cross(force).mul(0.0025));
    const idx=i%3,next=(idx+1)%3;
    pos.set(next,pos.get(next)*0.75+pos.get(idx)*0.125);
    checksum=checksum+pos.dot(vel)*0.0001;
  }
  return pos.dot(vel)+checksum;
}
