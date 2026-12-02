#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include "sha256.hpp"
#include <vector>

namespace evrm {
namespace detail {
// A trusted, build-specific factual location, rather than a search for a
// brightness value in arbitrary shaders. The override can only write float 0.
struct SpirvFloatZeroProfile {
    std::size_t bytes=0,instruction_word=0;
    std::uint32_t float_type=0,constant_id=0,literal=0;
    Sha256Digest digest{};
};
inline constexpr SpirvFloatZeroProfile native_player_light_profile{
    17532,1499,167,210,0x3c75c28fu,
    {0x56,0xec,0x3c,0xd4,0xbd,0x36,0x26,0x71,0x33,0x09,0x6f,0x9a,0x44,0x92,0x2c,0x17,
     0xb2,0xb7,0x4a,0xd6,0x04,0x4d,0x0d,0x64,0x20,0xb8,0x32,0x06,0x8c,0xd2,0xa0,0x03}};
}

// Owns an effective create request for exactly this call. Caller memory and
// extension chains are never edited. Unknown inputs/allocation failure retain
// the original request. No game shader payload is distributed with this code.
class NativePlayerLightShader {
public:
    explicit NativePlayerLightShader(const VkShaderModuleCreateInfo* original,bool enabled=true,
        const detail::SpirvFloatZeroProfile& profile=detail::native_player_light_profile)noexcept
        :original_(original){
        if(!enabled||!original||original->sType!=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO||
           original->pNext||original->flags||!original->pCode||original->codeSize!=profile.bytes||
           profile.bytes<20||profile.bytes>1024*1024||profile.bytes%4||!profile.literal)return;
        const auto* words=original->pCode;const auto count=profile.bytes/4;
        if(words[0]!=0x07230203u||words[4]!=0||words[3]<=profile.float_type||words[3]<=profile.constant_id||
           !profile.float_type||!profile.constant_id||profile.instruction_word<5||
           profile.instruction_word>=count||count-profile.instruction_word<4||
           detail::sha256(words,profile.bytes)!=profile.digest)return;
        bool float32=false,constant=false;
        for(std::size_t at=5;at<count;){
            const auto length=words[at]>>16,operation=words[at]&65535u;
            if(!length||length>count-at)return;
            if(operation==22u&&length==3u&&words[at+1]==profile.float_type)
                float32=words[at+2]==32u;
            if(at==profile.instruction_word){
                if(!float32||operation!=43u||length!=4u||words[at+1]!=profile.float_type||
                   words[at+2]!=profile.constant_id||words[at+3]!=profile.literal)return;
                constant=true;
            }
            at+=length;
        }
        if(!constant)return;
        try{
            owned_.assign(words,words+count);
            owned_[profile.instruction_word+3]=0;
            effective_=*original;effective_.pCode=owned_.data();
        }catch(...){owned_.clear();}
    }
    NativePlayerLightShader(const NativePlayerLightShader&)=delete;
    NativePlayerLightShader& operator=(const NativePlayerLightShader&)=delete;
    NativePlayerLightShader(NativePlayerLightShader&&)=delete;
    NativePlayerLightShader& operator=(NativePlayerLightShader&&)=delete;
    bool changed()const noexcept{return !owned_.empty();}
    const VkShaderModuleCreateInfo* info()const noexcept{return changed()?&effective_:original_;}
private:
    const VkShaderModuleCreateInfo* original_;
    VkShaderModuleCreateInfo effective_{};
    std::vector<std::uint32_t> owned_;
};
}
