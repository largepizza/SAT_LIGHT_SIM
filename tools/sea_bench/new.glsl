//COMMON
//CUT seaLostVar
layout(binding=3) uniform sampler2D uMap; uniform float uSide; uniform int uRip;
const float kFootL = 0.7;       // the lights' own footprint filter (x a pixel)
// The lights about w, blurred by a tall ellipse: sigma ra (rad) in the plane of w and the vertical, rc across it.
vec3 mapAt(vec3 w, float ra, float rc){
  w.z=max(w.z,0.0); vec2 q=w.xy/(1.0+w.z); float px=uSide*0.5*(1.0+dot(q,q))*0.5;   // texels a radian
  float lq=length(q); vec2 r=lq>1e-5?q/lq:vec2(1.0,0.0); float a=max(ra*px*1.25,1.0), b=max(rc*px*1.25,max(1.0,a/16.0));
  return textureGrad(uMap,q*0.5+0.5,r*(a/uSide),vec2(-r.y,r.x)*(b/uSide)).rgb;
}
uint hsh(uint h){ h^=h>>16; h*=0x7feb352du; h^=h>>15; h*=0x846ca68bu; h^=h>>16; return h; }
// Ripples the eye can resolve: slopes, and the variance that is left over.
vec2 ripSlope(vec2 p,float fx,float fa,vec2 hz,out float left){
  vec2 s=vec2(0); left=0.0;
  for(int i=0;i<uNR;++i){ vec4 r=rip[i]; float ka=dot(r.xy,hz)*fa, kx=dot(r.xy,vec2(-hz.y,hz.x))*fx;
    float w=exp(-0.5*(ka*ka+kx*kx)*0.16), v=0.5*r.z*r.z*dot(r.xy,r.xy);
    left+=v*(1.0-w*w); if(w>0.02) s+=r.xy*(w*r.z*cos(dot(r.xy,p)+r.w-rip[uNR+i].x*uTime)); }
  return s;
}
void main(){
  ivec2 p=ivec2(gl_GlobalInvocationID.xy)+uOff; if(any(greaterThanEqual(p,uRes))) return;
  setSea(); vec3 d=ray(vec2(p)+0.5); if(d.z>-1e-3){ imageStore(outImg,p,vec4(0,0,0,1)); return; }
  float st=1.0+uTime*kSeaSpeed, top=2.0*kSeaHeight*gSeaAmp*1.28, t0=max((uEye-top)/-d.z,0.05), t1=uEye/-d.z, t=t1;
  if(t1<5000.0){ float a=t0,ha=uEye+d.z*a-seaHeight(uPos+d.xy*a,st,3);
    for(int i=1;i<=6;++i){ float b=mix(t0,t1,float(i)/6.0),hb=uEye+d.z*b-seaHeight(uPos+d.xy*b,st,3);
      if(hb<0.0){ for(int k=0;k<3;++k){ float m=mix(a,b,ha/(ha-hb)),hm=uEye+d.z*m-seaHeight(uPos+d.xy*m,st,3); if(hm<0.0){b=m;hb=hm;}else{a=m;ha=hm;} } t=mix(a,b,ha/(ha-hb)); break; }
      a=b;ha=hb; } }
  vec2 q=uPos+d.xy*t; float pix=2.0*uTanH/float(uRes.y), fx=pix*t, fa=fx/max(-d.z,0.02);
  vec2 hz=normalize(d.xy);
  float foot=fa*kFootL; gSeaFootM=foot; float e=max(0.06,0.5*foot), h0=seaHeight(q,st,5);
  vec2 sl=vec2(seaHeight(q+vec2(e,0),st,5)-h0,seaHeight(q+vec2(0,e),st,5)-h0)/e; gSeaFootM=0.0;
  float lost=seaLostVar(foot,e,0.0), rl=cmVar();
  if(uRip>0){ sl+=ripSlope(q,fx,fa,hz,rl); }
  float s2=max(lost+rl,0.0)+1e-6;
  vec3 n=normalize(vec3(-sl,1.0)); float nv=-dot(n,d); if(nv<0.03) { n=normalize(n-(nv-0.03)*d*1.0); sl=-n.xy/n.z; nv=max(-dot(n,d),0.03); }
  // The lobe: facets N(sl, s2/2 per axis). Along the view a slope turns the mirrored ray by 2, across it by 2 sin(depression).
  float sg=sqrt(0.5*s2), nu=n.z; vec2 cr=vec2(-hz.y,hz.x); vec3 mean=vec3(0); float wm=0.0;
  const int K=9;
  for(int k=0;k<K;++k){ float z=(float(k)-4.0)*0.85, g=exp(-0.69*z*z)+0.16*exp(-0.20*z*z);   // (this sea's slopes: a peaked middle, long tails)
     vec2 tt=sl+hz*(z*sg); float ln=sqrt(1.0+dot(tt,tt)); vec3 f=vec3(-tt,1.0)/ln; float c=-dot(f,d); wm+=g; if(c<=0.0) continue;
    vec3 w=d+2.0*c*f; if(w.z<=0.0) continue;
    mean+=mapAt(w,max(2.0*sg*0.45,pix),max(2.0*sg*c,pix))*(g*fres(c)*c*ln); }
  mean/=wm;
  // The same lobe as facets on the sea: a lattice of cells two pixels wide, each with one slope that leans round.
  float az=atan(hz.y,hz.x)/0.39269908, o0=floor(az), fo=az-o0; vec3 sp=vec3(0);
  for(int j=0;j<4;++j){ float oj=o0+float(j&1), th=oj*0.39269908; vec2 ax=vec2(cos(th),sin(th)); float cd=abs(dot(ax,hz)), sd=sqrt(max(1.0-cd*cd,0.0));
    float lu=log2(max(8.0*sqrt(fa*fa*cd*cd+fx*fx*sd*sd),0.03125)), lv=log2(max(8.0*sqrt(fa*fa*sd*sd+fx*fx*cd*cd),0.03125)), fl=0.5*(fract(lu)+fract(lv));
    float ku=floor(lu)+float(j>>1), kv=floor(lv)+float(j>>1); ivec2 id=ivec2(floor(vec2(dot(q,ax),dot(q,vec2(-ax.y,ax.x)))/(0.25*exp2(vec2(ku,kv)))));
    uint hh=hsh(uint(id.x)*0x8da6b343u^uint(id.y)*0xd8163841u^(uint(ku+7.0)*0xcb1ab31fu+uint(kv+7.0)*0x165667b1u+uint(int(oj)&15)*0x27d4eb2du)), h2=hsh(hh*0x9e3779b9u+0x632be5abu);
    vec4 u=(vec4(hh&0xFFFFu,hh>>16,h2&0xFFFFu,h2>>16)+0.5)/65536.0; float ph=6.2831853*u.y+(0.6+1.8*u.z)*(u.w<0.5?-1.0:1.0)*uTime; vec3 ac=vec3(0);
    for(int k=0;k<2;++k){ float a=ph+PI*float(k)+2.0*fract(u.w*2.0); vec2 tt=sl+sqrt(-s2*0.8*log(1.0-0.5*(float(k)+u.x)*0.99999))*vec2(cos(a),sin(a)); float ln=sqrt(1.0+dot(tt,tt)); vec3 f=vec3(-tt,1.0)/ln; float c=-dot(f,d); if(c<=0.0) continue;
      vec3 w=d+2.0*c*f; if(w.z<=0.0) continue; ac+=mapAt(w,max(2.0*sg*0.447,pix),max(2.0*sg*0.447*c,pix))*(fres(c)*c*ln); }
    sp+=ac*((j&1)==0?1.0-fo:fo)*((j>>1)==0?1.0-fl:fl)*0.5; }
  float av=nv/sqrt(max(1.2*s2*(1.0-nv*nv),1e-8)), gv=av<1.6?(3.535*av+2.181*av*av)/(1.0+2.276*av+2.577*av*av):1.0;
  imageStore(outImg,p,vec4(mix(mean,sp,0.6)*(gv*nu/nv),1.0));
}
