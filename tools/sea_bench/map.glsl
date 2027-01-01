//COMMON
// Bench version of the map of the lights: stereographic (conformal) disc of the upper hemisphere, level uLev blurred to its own texel.
uniform int uSide; uniform float uSig;
vec3 mapDir(vec2 q){ float r2=dot(q,q); return vec3(2.0*q,1.0-r2)/(1.0+r2); }
void main(){
  ivec2 p=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(p,ivec2(uSide)))) return;
  vec2 q=(vec2(p)+0.5)/float(uSide)*2.0-1.0; vec3 D=mapDir(q), a=vec3(0);
  float sg=uSig*(2.0/float(uSide))*2.0/(1.0+dot(q,q)), inv=1.0/(sg*sg);      // a texel's angle here x uSig
  for(int i=0;i<uN;++i){ float x=(1.0-dot(src[i].dE.xyz,D))*inv; if(x<12.0) a+=src[i].col.rgb*(src[i].dE.w*exp(-x)); }
  imageStore(outImg,p,vec4(a*inv/(2.0*PI),1.0));
}
