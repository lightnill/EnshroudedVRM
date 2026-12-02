#ifndef EVRM_NATIVE_MOTION
#define EVRM_NATIVE_MOTION
// The previous SNORM attachment saturated each component. Keep that bound
// when writing FP16, including when a finite quotient overflows float32.
float2 evrm_native_motion(float3 previousUvW,float2 currentUv){
    if(!(previousUvW.z>0.f)||!all(isfinite(previousUvW))||!all(isfinite(currentUv)))return 0.f;
    const float2 delta=previousUvW.xy/previousUvW.z-currentUv;
    if(any(isnan(delta)))return 0.f;
    return clamp(delta,-1.f,1.f);
}
#endif
