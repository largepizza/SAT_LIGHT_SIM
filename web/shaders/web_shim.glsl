// GLSL built-ins Slang does not translate to WGSL, written as intrinsics. web/tools/build_shaders.py puts this include
// at the top of every shader it converts; the desktop build never sees it.
#ifndef WEB_SHIM
#define WEB_SHIM
ivec2 webImgSize(readonly writeonly image2D t){uint w,h;t.GetDimensions(w,h);return ivec2(int(w),int(h));}
ivec2 webImgSize(readonly writeonly uimage2D t){uint w,h;t.GetDimensions(w,h);return ivec2(int(w),int(h));}
ivec3 webImgSize(readonly writeonly image3D t){uint w,h,d;t.GetDimensions(w,h,d);return ivec3(int(w),int(h),int(d));}
ivec3 webImgSize(readonly writeonly image2DArray t){uint w,h,d;t.GetDimensions(w,h,d);return ivec3(int(w),int(h),int(d));}
uint webAtomicAdd(__ref uint d,uint v){uint o;InterlockedAdd(d,v,o);return o;}
int webAtomicAdd(__ref int d,int v){int o;InterlockedAdd(d,v,o);return o;}
uint webAtomicMax(__ref uint d,uint v){uint o;InterlockedMax(d,v,o);return o;}
uint webAtomicMin(__ref uint d,uint v){uint o;InterlockedMin(d,v,o);return o;}
uint webAtomicOr(__ref uint d,uint v){uint o;InterlockedOr(d,v,o);return o;}
void webImgStore(readonly writeonly image2D t,ivec2 p,vec4 v){__target_switch{case wgsl: __intrinsic_asm "textureStore($0, $1, $2)";}}
vec4 webImgLoad(readonly writeonly image2D t,ivec2 p){__target_switch{case wgsl: __intrinsic_asm "textureLoad($0, $1)";}}
void webImgStore(readonly writeonly uimage2D t,ivec2 p,uvec4 v){__target_switch{case wgsl: __intrinsic_asm "textureStore($0, $1, $2)";}}
uvec4 webImgLoad(readonly writeonly uimage2D t,ivec2 p){__target_switch{case wgsl: __intrinsic_asm "textureLoad($0, $1)";}}
void webImgStore(readonly writeonly image3D t,ivec3 p,vec4 v){__target_switch{case wgsl: __intrinsic_asm "textureStore($0, $1, $2)";}}
vec4 webImgLoad(readonly writeonly image3D t,ivec3 p){__target_switch{case wgsl: __intrinsic_asm "textureLoad($0, $1)";}}
void webImgStore(readonly writeonly image2DArray t,ivec3 p,vec4 v){__target_switch{case wgsl: __intrinsic_asm "textureStore($0, ($1).xy, ($1).z, $2)";}}
vec4 webImgLoad(readonly writeonly image2DArray t,ivec3 p){__target_switch{case wgsl: __intrinsic_asm "textureLoad($0, ($1).xy, ($1).z)";}}
#define imageLoad webImgLoad
#define imageStore webImgStore
ivec2 webTexSize(sampler2D t,int l){__target_switch{case wgsl: __intrinsic_asm "vec2<i32>(textureDimensions($0, $2))";}}
ivec2 webTexSize(samplerCube t,int l){__target_switch{case wgsl: __intrinsic_asm "vec2<i32>(textureDimensions($0, $2))";}}
ivec3 webTexSize(sampler3D t,int l){__target_switch{case wgsl: __intrinsic_asm "vec3<i32>(textureDimensions($0, $2))";}}
ivec3 webTexSize(sampler2DArray t,int l){__target_switch{case wgsl: __intrinsic_asm "vec3<i32>(vec2<i32>(textureDimensions($0, $2)), i32(textureNumLayers($0)))";}}
ivec2 webTexSize(sampler2DMS t){__target_switch{case wgsl: __intrinsic_asm "vec2<i32>(textureDimensions($0))";}}
vec4 webFetch(sampler2D t,ivec2 p,int l){__target_switch{case wgsl: __intrinsic_asm "textureLoad($0, $2, $3)";}}
vec4 webFetch(sampler3D t,ivec3 p,int l){__target_switch{case wgsl: __intrinsic_asm "textureLoad($0, $2, $3)";}}
vec4 webFetch(sampler2DArray t,ivec3 p,int l){__target_switch{case wgsl: __intrinsic_asm "textureLoad($0, ($2).xy, ($2).z, $3)";}}
vec4 webFetch(sampler2DMS t,ivec2 p,int s){__target_switch{case wgsl: __intrinsic_asm "textureLoad($0, $2, $3)";}}
int webTexLevels(sampler2D t){__target_switch{case wgsl: __intrinsic_asm "i32(textureNumLevels($0))";}}
int webTexLevels(samplerCube t){__target_switch{case wgsl: __intrinsic_asm "i32(textureNumLevels($0))";}}
int webTexLevels(sampler3D t){__target_switch{case wgsl: __intrinsic_asm "i32(textureNumLevels($0))";}}
int webTexLevels(sampler2DArray t){__target_switch{case wgsl: __intrinsic_asm "i32(textureNumLevels($0))";}}
uint webUniformLoad(__ref uint v){__target_switch{case wgsl: __intrinsic_asm "workgroupUniformLoad(&($0))";}}
#define textureQueryLevels webTexLevels
#define imageSize webImgSize
#define texelFetch webFetch
#define textureSize webTexSize
#define atomicAdd webAtomicAdd
#define atomicMax webAtomicMax
#define atomicMin webAtomicMin
#define atomicOr webAtomicOr
#define barrier() GroupMemoryBarrierWithGroupSync()
#define memoryBarrierShared() GroupMemoryBarrier()
#define memoryBarrierBuffer() DeviceMemoryBarrier()
// WGSL has no 64-bit integers: the 32x32 -> 64 product from 16-bit halves.
void webUmulExtended(uint a,uint b,out uint hi,out uint lo){
    uint al=a&0xFFFFu,ah=a>>16,bl=b&0xFFFFu,bh=b>>16;
    uint ll=al*bl,lh=al*bh,hl=ah*bl;
    uint mid=(ll>>16)+(lh&0xFFFFu)+(hl&0xFFFFu);
    lo=(mid<<16)|(ll&0xFFFFu);
    hi=ah*bh+(lh>>16)+(hl>>16)+(mid>>16);
}
#define umulExtended webUmulExtended
#endif
