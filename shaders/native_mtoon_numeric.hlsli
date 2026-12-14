// Private opt-in numerical observation. Existing owned packet descriptor only.
// No native destination, borrowed resource or rendering authority is created.
bool evrm_numeric_block(out uint tail,out uint draws){
    tail=draws=0;if((control.extra.z&4u)==0u||control.draw.y==1u)return false;
#if EVRM_MTOON_FORWARD
    const uint capacity=packets.Load(8u);if(!capacity||capacity>262144u)return false;
    tail=16u+capacity*128u; // after the 16-byte packets and 112-byte owned records
    const uint path=1u;
#else
    tail=16u+control.domain.x*control.domain.y*16u;
    const uint path=0u;
#endif
    uint bytes;packets.GetDimensions(bytes);if(bytes<tail||bytes-tail<832u)return false;
    const uint4 h=packets.Load4(tail),shape=packets.Load4(tail+16u),layout=packets.Load4(tail+32u);
    draws=shape.z;
    return all(h==uint4(0x4d544e43u,1u,control.domain.z,path))&&all(shape.xy==control.domain.xy)&&
        draws>0u&&draws<=32u&&shape.w==16u&&layout.x==384u&&layout.z==832u+draws*16u*1536u&&
        layout.z<=bytes-tail&&control.draw.x<draws;
}
void evrm_numeric_material(uint record){
    uint at=record+16u*4u;
    packets.Store4(at,asuint(mtoonMaterial.base));packets.Store4(at+16u,asuint(mtoonMaterial.shade));
    packets.Store4(at+32u,asuint(mtoonMaterial.emission));packets.Store4(at+48u,asuint(mtoonMaterial.matcap));
    packets.Store4(at+64u,asuint(mtoonMaterial.rim));packets.Store4(at+80u,asuint(mtoonMaterial.outline));
    packets.Store4(at+96u,asuint(mtoonMaterial.shading));packets.Store4(at+112u,asuint(mtoonMaterial.indirect));
    packets.Store4(at+128u,asuint(mtoonMaterial.rim_settings));packets.Store4(at+144u,asuint(mtoonMaterial.outline_settings));
    packets.Store4(at+160u,asuint(mtoonMaterial.animation));packets.Store4(at+176u,mtoonMaterial.modes);
    packets.Store4(at+192u,mtoonMaterial.flags);packets.Store4(at+208u,asuint(mtoonMaterial.queue));
    [unroll]for(uint slot=0u;slot<11u;++slot){const uint t=at+224u+slot*48u;
        packets.Store4(t,asuint(mtoonMaterial.textures[slot].offset_scale));packets.Store4(t+16u,asuint(mtoonMaterial.textures[slot].rotation));packets.Store4(t+32u,mtoonMaterial.textures[slot].info);}
}
void evrm_numeric_samples(uint record,EvrmMToonSamples s){
    packets.Store4(record+252u*4u,asuint(s.base));packets.Store3(record+256u*4u,asuint(s.shade));
    packets.Store3(record+259u*4u,asuint(s.emission));packets.Store3(record+262u*4u,asuint(s.matcap));
    packets.Store3(record+265u*4u,asuint(s.rim));packets.Store3(record+268u*4u,asuint(float3(s.receive_shadow,s.grade,s.shift)));
}
void evrm_numeric_light(uint record,EvrmMToonLighting light,float exposure){
    packets.Store3(record+238u*4u,asuint(light.direction));packets.Store3(record+241u*4u,asuint(light.color));
    packets.Store(record+244u*4u,asuint(light.attenuation));packets.Store3(record+245u*4u,asuint(light.indirect));
    packets.Store3(record+248u*4u,asuint(light.equalized));packets.Store(record+251u*4u,asuint(exposure));
}
void evrm_numeric_reference(uint record){
    packets.Store3(record+297u*4u,asuint(float3(evrm_numeric_trace.direct_rate,evrm_numeric_trace.rate,evrm_numeric_trace.ndl)));
    packets.Store3(record+300u*4u,asuint(evrm_numeric_trace.direct));packets.Store3(record+303u*4u,asuint(evrm_numeric_trace.indirect));
    packets.Store3(record+306u*4u,asuint(evrm_numeric_trace.before));packets.Store3(record+309u*4u,asuint(evrm_numeric_trace.ceiling));
    packets.Store3(record+312u*4u,asuint(evrm_numeric_trace.after));packets.Store3(record+318u*4u,asuint(evrm_numeric_trace.source));
    packets.Store3(record+321u*4u,asuint(evrm_numeric_trace.ambient));
}
uint evrm_numeric_begin(uint2 pixel,uint key,NativeMToonReconstructedSurface surface,float3 view,
    NativeMToonScenePosition position,NativeMToonScenePixelLight sampled,NativeMToonSceneRadiance state,float depth){
    uint tail,draws;if(!evrm_numeric_block(tail,draws))return 0u;
    [loop]for(uint probe=0u;probe<16u;++probe){
        const uint4 q=packets.Load4(tail+64u+probe*16u);
        if(any(q.xy>65535u)||q.z==0u||q.z>64u||q.w==0u||q.w>16u)continue;
        const uint2 target=(q.xy*(control.domain.xy-1u)+32767u)/65535u;
        const int2 delta=int2(pixel)-int2(target);if(dot(delta,delta)>int(q.z*q.z))continue;
        const uint index=control.draw.x*16u+probe,record=tail+832u+index*1536u;
        uint old;packets.InterlockedCompareExchange(record,0u,key,old);if(old!=0u)continue;
        const uint4 labels=packets.Load4(tail+320u+control.draw.x*16u);
#if EVRM_MTOON_FORWARD
        const uint path=1u;
#else
        const uint path=0u;
#endif
        packets.Store3(record+4u,uint3(0u,control.domain.z,control.draw.x));
        packets.Store4(record+16u,uint4(path,probe,pixel));packets.Store4(record+32u,uint4(key,path!=0u?control.draw.w:0u,raster.domain.z,asuint(raster.time.x)));
        packets.Store4(record+48u,uint4(labels.xy,0x4d544e43u,1u));
        evrm_numeric_material(record);
        [unroll]for(uint uv=0u;uv<11u;++uv)packets.Store2(record+(204u+uv*2u)*4u,asuint(surface.raw_uv[uv]));
        packets.Store3(record+226u*4u,asuint(surface.normal));packets.Store3(record+229u*4u,asuint(surface.relative_position));
        packets.Store3(record+232u*4u,asuint(surface.camera_up));packets.Store3(record+235u*4u,asuint(view));
        // Existing reserved words retain the geometry normal footprint without
        // changing the384-word record or the synthetic replay flag words.
        packets.Store(record+324u*4u,asuint(surface.normal_dx.x));packets.Store2(record+330u*4u,asuint(surface.normal_dx.yz));
        packets.Store2(record+348u*4u,asuint(surface.normal_dy.xy));packets.Store(record+359u*4u,asuint(surface.normal_dy.z));
        evrm_numeric_light(record,state.toon.main_light,state.toon.exposure);evrm_numeric_samples(record,state.toon.samples);
        packets.Store4(record+272u*4u,asuint(float4(state.toon.color,state.toon.alpha)));
        packets.Store(record+288u*4u,asuint(sampled.sun_visibility));packets.Store(record+289u*4u,asuint(sampled.fog_shadow));
        packets.Store(record+290u*4u,asuint(sampled.ssao));packets.Store(record+291u*4u,asuint(sampled.material_occlusion));
        packets.Store3(record+292u*4u,asuint(sampled.sunlight_modulation));packets.Store(record+295u*4u,asuint(sampled.gi_modulation));
        packets.Store(record+327u*4u,state.flags);packets.Store(record+328u*4u,asuint(depth));packets.Store(record+329u*4u,asuint(state.toon.exposure));
        packets.Store4(record+332u*4u,scene.words[0]);packets.Store4(record+336u*4u,scene.words[1]);
        packets.Store4(record+340u*4u,scene.words[110]);packets.Store4(record+344u*4u,scene.words[111]);
        packets.Store3(record+350u*4u,asuint(evrm_numeric_raw_indirect));packets.Store3(record+353u*4u,asuint(evrm_numeric_raw_equalized));
        packets.Store3(record+356u*4u,asuint(state.diffuse_response));packets.Store3(record+360u*4u,asuint(position.world));
        [unroll]for(uint row=0u;row<4u;++row)packets.Store4(record+(368u+row*4u)*4u,asuint(frame.currentRows[row]));
        evrm_numeric_reference(record);return index+1u;
    }
    return 0u;
}
bool evrm_numeric_record(uint id,uint2 pixel,uint key,out uint record){
    record=0;uint tail,draws;if(!id||!evrm_numeric_block(tail,draws)||id>draws*16u)return false;
    record=tail+832u+(id-1u)*1536u;
    const uint4 h=packets.Load4(record),p=packets.Load4(record+16u);
    return h.x==key&&h.z==control.domain.z&&h.w==control.draw.x&&p.z==pixel.x&&p.w==pixel.y&&packets.Load(record+32u)==key;
}
void evrm_numeric_opaque_end(uint id,uint2 pixel,uint key,NativeMToonSceneRadiance state,float4 hdr,float grey,float emission){
    uint record;if(!evrm_numeric_record(id,pixel,key,record))return;
    const float3 main=asfloat(packets.Load3(record+272u*4u));
    packets.Store3(record+276u*4u,asuint(state.toon.color-main));packets.Store4(record+279u*4u,asuint(hdr));
    packets.Store3(record+315u*4u,asuint(state.toon.color));
    packets.Store2(record+283u*4u,asuint(float2(grey,emission)));packets.Store(record+4u,1u);
}
void evrm_numeric_prepare_end(uint id,uint2 pixel,uint key,float3 points,float visibility,float gap,float opaqueVisibility,bool sameActorShadow=false){
    uint record;if(!evrm_numeric_record(id,pixel,key,record))return;
    packets.Store3(record+276u*4u,asuint(points));packets.Store(record+285u*4u,asuint(visibility));
    packets.Store(record+325u*4u,sameActorShadow?1u:0u);
    packets.Store(record+287u*4u,asuint(gap));packets.Store(record+288u*4u,asuint(opaqueVisibility));packets.Store(record+4u,2u);
}
void evrm_numeric_forward_end(uint id,uint2 pixel,uint key,EvrmMToonLighting light,EvrmMToonSamples samples,float exposure,float3 main,float4 hdr,float volume){
    uint record;if(!evrm_numeric_record(id,pixel,key,record))return;
    evrm_numeric_light(record,light,exposure);evrm_numeric_samples(record,samples);evrm_numeric_reference(record);
    packets.Store3(record+272u*4u,asuint(main));packets.Store4(record+279u*4u,asuint(hdr));
    packets.Store3(record+315u*4u,asuint(hdr.rgb/exposure));
    packets.Store(record+286u*4u,asuint(volume));packets.Store(record+4u,3u);
}
