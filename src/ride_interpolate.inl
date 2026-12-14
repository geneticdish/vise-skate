// Included inside rideclip. Render samples have their own clock. Never feed
// interpolated coordinates back into the collision solver or respawn checks.
inline float mix(float a,float b,float t){return a+(b-a)*t;}
inline float angle(float a,float b,float t,float period){
    return a+std::remainder(b-a,period)*t;
}
inline SvVec3 vec(SvVec3 a,SvVec3 b,float t){
    return {mix(a.x,b.x,t),mix(a.y,b.y,t),mix(a.z,b.z,t)};
}
inline SvQuat rotation(SvQuat a,SvQuat b,float t){
    if(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w<0) b={-b.x,-b.y,-b.z,-b.w};
    // Shortest-arc spherical interpolation keeps angular speed constant
    // through flips. Avoid trigonometry for very small rotations.
    float cosine=a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w;
    float na=a.x*a.x+a.y*a.y+a.z*a.z+a.w*a.w;
    float nb=b.x*b.x+b.y*b.y+b.z*b.z+b.w*b.w;
    if(cosine<.9995f && cosine>=0 && std::abs(na-1)<.0001f && std::abs(nb-1)<.0001f){
        float theta=std::acos(cosine),inv=1.f/std::sin(theta);
        float l=std::sin((1-t)*theta)*inv,r=std::sin(t*theta)*inv;
        return {l*a.x+r*b.x,l*a.y+r*b.y,l*a.z+r*b.z,l*a.w+r*b.w};
    }
    SvQuat q{mix(a.x,b.x,t),mix(a.y,b.y,t),mix(a.z,b.z,t),mix(a.w,b.w,t)};
    float n=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w);
    if(!(n>.001f))return a;
    return {q.x/n,q.y/n,q.z/n,q.w/n};
}
// Shape-preserving Hermite interpolation. Uneven tick spacing is common
// when multiple simulation ticks complete between host presentations.
struct Segment {
    int left,right;
    float before,after,u;
    float scalar(float p,float a,float b,float n)const{
        float d=b-a;
        if(!d)return a;
        auto tangent=[&](float h){
            return d*h>0 ? 2*d*h/(d+h):0.f;
        };
        float leftSlope=before?tangent((a-p)*before):d;
        float rightSlope=after?tangent((n-b)*after):d;
        return a+u*(d+(1-u)*((1-u)*(leftSlope-d)-u*(rightSlope-d)));
    }
    float wrapped(float p,float a,float b,float n,float period)const{
        float turn=std::remainder(b-a,period);
        return a+scalar(std::remainder(p-a,period),0,turn,
                        turn+std::remainder(n-b,period));
    }
    SvVec3 path(SvVec3 p,SvVec3 a,SvVec3 b,SvVec3 n)const{
        return {scalar(p.x,a.x,b.x,n.x),scalar(p.y,a.y,b.y,n.y),scalar(p.z,a.z,b.z,n.z)};
    }
};
inline Segment segment{};
inline bool adjacent(int i,int j){
    float dt=buffer[j].time-buffer[i].time;
    auto a=buffer[i].out.skater_position,b=buffer[j].out.skater_position;
    float dx=a.x-b.x,dy=a.y-b.y,dz=a.z-b.z;
    return dt>0 && dt<.12f && dx*dx+dy*dy+dz*dz<25;
}
inline void sample(int i,float t){
    from=i; to=i==last()?i:(i+1)%capacity;
    auto& a=buffer[from]; auto& b=buffer[to];
    float span=b.time-a.time;
    weight=span>0 && span<.12f ? std::clamp((t-a.time)/span,0.f,1.f):0;
    auto& o=display.out;
    o=a.out;display.heading=a.heading;visual=true;
    if(!weight)return;
    auto& end=b.out;
    auto v=o.skater_position,w=end.skater_position;
    float dx=w.x-v.x,dy=w.y-v.y,dz=w.z-v.z;
    if(!(dx*dx+dy*dy+dz*dz<25)){weight=0;return;}
    float u=weight;
    int l=i==first()?i:(i+capacity-1)%capacity;
    int r=to==last()?to:(to+1)%capacity;
    if(!adjacent(l,i))l=i;
    if(!adjacent(to,r))r=to;
    segment={l,r,l==i?0:span/(a.time-buffer[l].time),
                r==to?0:span/(buffer[r].time-b.time),u};
    auto& prev=buffer[l].out;
    auto& nextOut=buffer[r].out;
    o.skater_position=segment.path(prev.skater_position,v,w,nextOut.skater_position);
    display.heading=segment.wrapped(buffer[l].heading,a.heading,b.heading,buffer[r].heading,6.283185307f);
    o.skater_heading_degrees=segment.wrapped(prev.skater_heading_degrees,o.skater_heading_degrees,
                                             end.skater_heading_degrees,nextOut.skater_heading_degrees,360);
    o.skater_rotation=rotation(o.skater_rotation,end.skater_rotation,u);
    o.board_position=segment.path(prev.board_position,o.board_position,end.board_position,nextOut.board_position);
    o.board_rotation=rotation(o.board_rotation,end.board_rotation,u);
    o.velocity=vec(o.velocity,end.velocity,u);
    if(o.camera_valid && end.camera_valid){
        auto cam=segment;
        if(!prev.camera_valid)cam.before=0;
        if(!nextOut.camera_valid)cam.after=0;
        o.camera_position=cam.path(prev.camera_position,o.camera_position,end.camera_position,nextOut.camera_position);
        auto startRot=o.camera_rotation,s=end.camera_rotation;
        auto pre=prev.camera_rotation,post=nextOut.camera_rotation;
        o.camera_rotation={cam.wrapped(pre.x,startRot.x,s.x,post.x,360),
                           cam.wrapped(pre.y,startRot.y,s.y,post.y,360),
                           cam.wrapped(pre.z,startRot.z,s.z,post.z,360)};
        o.camera_fov=cam.scalar(prev.camera_fov,o.camera_fov,end.camera_fov,nextOut.camera_fov);
    }
}
inline void live(const SvOutput& o,float heading,float dt){
    // Tick spacing is 1/60 s. Sample each unique publication once, including
    // when multiple physics steps finished during one host frame.
    if(count && o.tick<buffer[last()].out.tick) clear();
    auto diff=count ? o.tick-buffer[last()].out.tick : 1;
    if(diff) record(o,heading,diff<=12?float(diff)/60.f:std::max(dt,.15f));
    else capturing=false;
    if(!count || !smoothing.load()){visual=false;return;}
    const float newest=buffer[last()].time;
    // Extra runway for missed publications at downhill speeds.
    const float speed=std::hypot(o.velocity.x,o.velocity.y);
    const float delay=(2.f+2.f*std::clamp((speed-6.f)/10.f,0.f,1.f))/60.f;
    float desired=std::max(buffer[first()].time,newest-delay);
    float predicted=draw_time+std::clamp(dt,0.f,.1f);
    if(count==1 || diff>7 || std::abs(predicted-desired)>.10f) draw_time=newest;
    else {
        // Bound the clock correction per second so one late sample cannot
        // force a visible surge on the next frame.
        const float limit=std::clamp(dt,0.f,.1f)*.08f;
        float correction=std::clamp((desired-predicted)*(1.f-std::exp(-2.f*dt)),-limit,limit);
        draw_time=std::clamp(predicted+correction,draw_time,newest);
    }
    int i=last();
    while(i!=first() && buffer[i].time>draw_time) i=(i+capacity-1)%capacity;
    sample(i,draw_time);
}
// Only persist matrices consumed by the pose pass. Keep their mapping
// with each sample so different skeleton layouts never get blended.
inline void capture_pose(const std::vector<float>& in,const std::vector<uint32_t>& slots){
    auto& f=buffer[last()];
    f.slots=slots;
    f.bones.resize(slots.size()*16);
    for(size_t j=0;j<slots.size();++j)
        std::copy_n(in.data()+16*slots[j],16,f.bones.data()+16*j);
}
inline bool pose_sample(std::vector<float>& out,const std::vector<uint32_t>* slots=nullptr){
    if(!visual || !count)return false;
    auto& a=buffer[from];auto& b=buffer[to];
    if(slots){
        if(a.slots!=*slots || slots->empty() || slots->back()>=out.size()/16 ||
           a.bones.size()!=slots->size()*16)return false;
    }else if(a.bones.size()!=out.size())return false;
    if(weight<=0){
        if(!slots)out=a.bones;
        else for(size_t j=0;j<slots->size();++j)
            std::copy_n(a.bones.data()+16*j,16,out.data()+16*(*slots)[j]);
        return true;
    }
    bool blend=weight>0 && b.bones.size()==a.bones.size() && b.slots==a.slots;
    Segment seg=segment;
    auto valid=[&](int i){return buffer[i].bones.size()==a.bones.size() && buffer[i].slots==a.slots;};
    if(!valid(seg.left)){seg.left=from;seg.before=0;}
    if(!valid(seg.right)){seg.right=to;seg.after=0;}
    using namespace DirectX;
    for(size_t i=0;i+15<a.bones.size();i+=16){
        auto* dst=out.data()+(slots?16*(*slots)[i/16]:i);
        const auto* m=a.bones.data()+i;
        std::copy_n(m,16,dst);
        if(!blend)continue;
        const auto* n=b.bones.data()+i;
        for(int j=12;j<15;++j)
            dst[j]=seg.scalar(buffer[seg.left].bones[i+j],m[j],n[j],buffer[seg.right].bones[i+j]);
        // Convert normalized axes to quaternions before blending. A matrix
        // lerp collapses at a half turn and can flip limbs in slow motion.
        XMMATRIX A=XMMatrixIdentity(),B=A;
        float scale[3];bool ok=true;
        for(int j=0;j<3;++j){
            auto axisA=XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(m+j*4));
            auto axisB=XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(n+j*4));
            scale[j]=XMVectorGetX(XMVector3Length(axisA));
            float len=XMVectorGetX(XMVector3Length(axisB));
            if(!(scale[j]>.0001f && len>.0001f)){ok=false;break;}
            A.r[j]=XMVectorScale(axisA,1/scale[j]);
            B.r[j]=XMVectorScale(axisB,1/len);
        }
        if(!ok || !(XMVectorGetX(XMMatrixDeterminant(A))>.9f && XMVectorGetX(XMMatrixDeterminant(B))>.9f))continue;
        auto q=XMQuaternionSlerp(XMQuaternionRotationMatrix(A),XMQuaternionRotationMatrix(B),weight);
        auto rot=XMMatrixRotationQuaternion(XMQuaternionNormalize(q));
        for(int j=0;j<3;++j)
            XMStoreFloat3(reinterpret_cast<XMFLOAT3*>(dst+j*4),XMVectorScale(rot.r[j],scale[j]));
    }
    return true;
}
