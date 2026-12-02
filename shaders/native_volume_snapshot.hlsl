[[vk::binding(0,0)]] Texture3D<uint> sourceRadiance;
[[vk::binding(1,0)]] Texture3D<float> sourceVisibility;
[[vk::binding(2,0),vk::image_format("r32ui")]] RWTexture3D<uint> snapshotRadiance;
[[vk::binding(3,0),vk::image_format("r32f")]] RWTexture3D<float> snapshotVisibility;
// Same buffer region consumed by VolumetricFog3ViewVolumePopulate, build 27063612.
[[vk::binding(4,0)]] cbuffer PopulateParameters {
    uint3 outputSize : packoffset(c11);
};
[numthreads(4,4,4)]
void cs_snapshot(uint3 id : SV_DispatchThreadID) {
    uint w,h,d;snapshotRadiance.GetDimensions(w,h,d);
    const uint3 extent=uint3(w,h,d);
    if(any(id>=extent))return;
    const uint3 valid=min(outputSize,extent);
    if(any(valid==0u)){
        snapshotRadiance[id]=0u;
        snapshotVisibility[id]=1.0f;
        return;
    }
    const uint3 srcId=min(id,valid-1u);
    // Preserve RGB9E5 bits; the sampled output view decodes the native format.
    // Visibility retains the existing R32F path. No resampling/filtering here.
    snapshotRadiance[id]=sourceRadiance.Load(int4(srcId,0));
    snapshotVisibility[id]=sourceVisibility.Load(int4(srcId,0));
}
