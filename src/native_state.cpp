#include "native_state.hpp"
#include "native_binding_table.hpp"
#include "runtime_log.hpp"
#include "native_cube_upload.hpp"
#include "sha256.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <sstream>
#include <utility>
#include <unordered_map>
#include <stdexcept>
#include <type_traits>

namespace evrm {
bool NativeRasterState::matches(VkExtent2D extent)const noexcept{
    return viewport_known&&scissor_known&&extent.width&&extent.height&&extent.width<=16384&&extent.height<=16384&&
        std::isfinite(viewport.x)&&std::isfinite(viewport.y)&&std::isfinite(viewport.width)&&std::isfinite(viewport.height)&&
        std::isfinite(viewport.minDepth)&&std::isfinite(viewport.maxDepth)&&viewport.x==0&&viewport.y==0&&
        viewport.width==static_cast<float>(extent.width)&&viewport.height==static_cast<float>(extent.height)&&
        viewport.minDepth==0&&viewport.maxDepth==1&&scissor.offset.x==0&&scissor.offset.y==0&&
        scissor.extent.width==extent.width&&scissor.extent.height==extent.height;
}
bool native_state_command_unobserved(const char* name) noexcept {
    if(!name)return true;
    if(!std::strcmp(name,"vkCmdBindPipeline")||!std::strcmp(name,"vkCmdBindDescriptorSets"))return false;
    for(const auto* prefix:{"vkCmdBindDescriptor","vkCmdPushDescriptor","vkCmdSetDescriptor","vkCmdBindShaders","vkCmdBindPipeline","vkCmdSetDeviceMask","vkCmdExecuteGeneratedCommands","vkCmdPreprocessGeneratedCommands"})
        if(!std::strncmp(name,prefix,std::strlen(prefix)))return true;
    return false;
}
namespace {
constexpr std::size_t cap=4096,opaque_cap=1024*1024,command_cap=512,binding_cap=256,template_cap=16*1024*1024;
// Native 3D lighting views can outlive a stream of unrelated world volumes.
// Preserve their lifetime records up to the image-backing census bound; cache
// eviction is not a resource destruction event. Exhaustion still fails closed.
constexpr std::size_t volume_lifetime_cap=65536;
constexpr std::array<VkFormat,2> vis_formats{VkFormat(98),VkFormat(101)};
constexpr std::array<VkFormat,6> gbuf_formats{VkFormat(43),VkFormat(64),VkFormat(41),VkFormat(98),VK_FORMAT_R16G16_SFLOAT,VkFormat(9)};
bool buffer_type(VkDescriptorType t){return t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;}
bool dynamic_buffer_type(VkDescriptorType t){return t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || t==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;}
bool descriptor_type(VkDescriptorType t){return (t>=VK_DESCRIPTOR_TYPE_SAMPLER && t<=VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) ||
    t==VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR || t==VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_NV;}
std::size_t descriptor_size(VkDescriptorType t){
    if(buffer_type(t) || t==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)return sizeof(VkDescriptorBufferInfo);
    if(t==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || t==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)return sizeof(VkBufferView);
    if(t==VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)return sizeof(VkAccelerationStructureKHR);
    if(t==VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_NV)return sizeof(VkAccelerationStructureNV);
    return sizeof(VkDescriptorImageInfo);
}
bool point(VkPipelineBindPoint p){return p==VK_PIPELINE_BIND_POINT_GRAPHICS || p==VK_PIPELINE_BIND_POINT_COMPUTE;}
bool sampled_layout(VkImageLayout l){return l==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL||l==VK_IMAGE_LAYOUT_GENERAL;}
bool sampled_color_format(VkFormat f){return f!=VK_FORMAT_UNDEFINED&&f!=VK_FORMAT_D16_UNORM&&f!=VK_FORMAT_X8_D24_UNORM_PACK32&&
    f!=VK_FORMAT_D32_SFLOAT&&f!=VK_FORMAT_S8_UINT&&f!=VK_FORMAT_D16_UNORM_S8_UINT&&f!=VK_FORMAT_D24_UNORM_S8_UINT&&f!=VK_FORMAT_D32_SFLOAT_S8_UINT;}
bool same_view(const NativeSampledImageView& a,const NativeSampledImageView& b){
    return a.view==b.view&&a.image==b.image&&a.image_type==b.image_type&&a.samples==b.samples&&a.view_type==b.view_type&&a.format==b.format&&
        a.extent.width==b.extent.width&&a.extent.height==b.extent.height&&a.extent.depth==b.extent.depth&&a.usage==b.usage&&
        a.image_generation==b.image_generation&&a.view_generation==b.view_generation&&a.subresource.aspectMask==b.subresource.aspectMask&&
        a.subresource.baseMipLevel==b.subresource.baseMipLevel&&a.subresource.levelCount==b.subresource.levelCount&&
        a.subresource.baseArrayLayer==b.subresource.baseArrayLayer&&a.subresource.layerCount==b.subresource.layerCount&&
        a.image_flags==b.image_flags&&a.image_usage==b.image_usage&&a.image_format_count==b.image_format_count&&a.image_formats==b.image_formats&&
        a.image_format==b.image_format&&a.mip_levels==b.mip_levels&&a.array_layers==b.array_layers;
}
std::size_t pi(VkPipelineBindPoint p){return p==VK_PIPELINE_BIND_POINT_COMPUTE?1:0;}
template<class T>bool simple(const T& v,VkStructureType type){return v.sType==type && !v.pNext && !v.flags;}
std::array<bool,2> inherited_raster_declaration(const VkGraphicsPipelineCreateInfo& p){
    // Binding lifetime depends on the dynamic declaration, not on whether the
    // observer recognizes a shader/layout. Do not inspect ignored fixed state.
    if(p.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO||p.flags||!p.stageCount||p.stageCount>32)return {};
    if(p.pNext){const auto& rendering=*static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);
        if(rendering.sType!=VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO||rendering.pNext)return {};}
    if(!p.pDynamicState||!simple(*p.pDynamicState,VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO)||
       p.pDynamicState->dynamicStateCount>5||(p.pDynamicState->dynamicStateCount&&!p.pDynamicState->pDynamicStates))return {};
    std::array<bool,5> seen{};
    for(std::uint32_t i=0;i<p.pDynamicState->dynamicStateCount;++i){unsigned index=5;
        switch(p.pDynamicState->pDynamicStates[i]){
            case VK_DYNAMIC_STATE_VIEWPORT:index=0;break;case VK_DYNAMIC_STATE_SCISSOR:index=1;break;
            case VK_DYNAMIC_STATE_STENCIL_REFERENCE:index=2;break;case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:index=3;break;
            case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:index=4;break;default:return {};}
        if(seen[index])return {};
        seen[index]=true;
    }
    return {seen[0],seen[1]};
}
std::array<bool,2> raster_dynamic(const VkGraphicsPipelineCreateInfo& p){
    // Preserve scalar evidence only across an ordinary, fully observed dynamic
    // declaration. Unknown states can make the viewport structure ignored.
    if(p.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO||p.flags||(p.stageCount!=1&&p.stageCount!=2)||p.pTessellationState)return {};
    if(p.pNext){const auto& rendering=*static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);
        if(rendering.sType!=VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO||rendering.pNext)return {};
    }
    if(!p.pDynamicState||!simple(*p.pDynamicState,VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO)||
       p.pDynamicState->dynamicStateCount>5||
       (p.pDynamicState->dynamicStateCount&&!p.pDynamicState->pDynamicStates))return {};
    std::array<bool,5> seen{};
    for(std::uint32_t i=0;i<p.pDynamicState->dynamicStateCount;++i){unsigned index=5;
        switch(p.pDynamicState->pDynamicStates[i]){
            case VK_DYNAMIC_STATE_VIEWPORT:index=0;break;
            case VK_DYNAMIC_STATE_SCISSOR:index=1;break;
            case VK_DYNAMIC_STATE_STENCIL_REFERENCE:index=2;break;
            case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:index=3;break;
            case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:index=4;break;
            default:return {};
        }
        if(seen[index])return {};
        seen[index]=true;
    }
    if(!p.pRasterizationState||!simple(*p.pRasterizationState,VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO)||
       p.pRasterizationState->rasterizerDiscardEnable||!p.pViewportState||
       !simple(*p.pViewportState,VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO))return {};
    return {seen[0]&&p.pViewportState->viewportCount==1,seen[1]&&p.pViewportState->scissorCount==1};
}
bool digest(const detail::Sha256Digest& value,const char* expected){
    constexpr char hex[]="0123456789abcdef";
    for(std::size_t i=0;i<value.size();++i)if(hex[value[i]>>4]!=expected[i*2] || hex[value[i]&15]!=expected[i*2+1])return false;
    return true;
}
NativePipelineKind classify(std::size_t size,const detail::Sha256Digest& value){
    if(size==26928 && digest(value,"b03b19480b45cdde956cf36d1fe591d68465bda7dbe97b4a454477b5c2b2c86d"))return NativePipelineKind::visibility;
    if(size==48504 && digest(value,"e68043b76b025782c798105809be0f3e30635a1fb73bcabdbccb6828dfed9f64"))return NativePipelineKind::gbuffer;
    if((size==74592 && digest(value,"3546b745569bc60cfecf493e4b1babdc41cd51279c07b025ea5dcc06f7e29e34")) ||
       (size==86552 && digest(value,"bbf3e750800225a6f711c4fbf38ab150f368e255b26c5618502469a577048539")))return NativePipelineKind::lighting;
    return NativePipelineKind::other;
}
bool stage(const VkPipelineShaderStageCreateInfo& s,VkShaderStageFlagBits type,const char* entry=nullptr){
    return simple(s,VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO) && s.stage==type && s.module &&
           s.pName && s.pName[0] && (!entry || std::strcmp(s.pName,entry)==0) && !s.pSpecializationInfo;
}
bool graphics_contract(const VkGraphicsPipelineCreateInfo& p,NativePipelineKind kind){
    if((kind!=NativePipelineKind::visibility && kind!=NativePipelineKind::gbuffer) ||
       p.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO || p.flags || p.renderPass || p.subpass ||
       p.basePipelineHandle || p.pTessellationState || !p.pNext || p.stageCount!=2 || !p.pStages)return false;
    const auto& render=*static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);
    if(render.sType!=VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO || render.pNext)return false;
    if(!p.pDynamicState || !simple(*p.pDynamicState,VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO) ||
       p.pDynamicState->dynamicStateCount!=5 || !p.pDynamicState->pDynamicStates)return false;
    const std::array<VkDynamicState,5> expected{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK};
    for(const auto state:expected)if(std::count(p.pDynamicState->pDynamicStates,p.pDynamicState->pDynamicStates+5,state)!=1)return false;
    if(!p.pRasterizationState || !simple(*p.pRasterizationState,VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO))return false;
    const auto& r=*p.pRasterizationState;
    if(r.depthClampEnable || r.rasterizerDiscardEnable || r.depthBiasEnable || r.polygonMode!=VK_POLYGON_MODE_FILL ||
       r.lineWidth!=1 || (r.cullMode&~VK_CULL_MODE_FRONT_AND_BACK) || r.frontFace>VK_FRONT_FACE_CLOCKWISE)return false;
    if(render.viewMask ||
       render.stencilAttachmentFormat!=VK_FORMAT_UNDEFINED || render.depthAttachmentFormat!=VK_FORMAT_D32_SFLOAT || !render.pColorAttachmentFormats)return false;
    if(kind==NativePipelineKind::visibility){
        if(render.colorAttachmentCount!=vis_formats.size() || !std::equal(vis_formats.begin(),vis_formats.end(),render.pColorAttachmentFormats))return false;
    }else if(render.colorAttachmentCount!=gbuf_formats.size() || !std::equal(gbuf_formats.begin(),gbuf_formats.end(),render.pColorAttachmentFormats))return false;
    if(!p.pVertexInputState || !simple(*p.pVertexInputState,VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO) ||
       p.pVertexInputState->vertexBindingDescriptionCount || p.pVertexInputState->vertexAttributeDescriptionCount ||
       !p.pInputAssemblyState || !simple(*p.pInputAssemblyState,VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO) ||
       p.pInputAssemblyState->topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || p.pInputAssemblyState->primitiveRestartEnable ||
       !p.pViewportState || !simple(*p.pViewportState,VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO) ||
       p.pViewportState->viewportCount!=1 || p.pViewportState->scissorCount!=1)return false;
    if(!p.pMultisampleState || !simple(*p.pMultisampleState,VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO))return false;
    const auto& m=*p.pMultisampleState;
    if(m.rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT || m.sampleShadingEnable || m.alphaToCoverageEnable || m.alphaToOneEnable ||
       (m.pSampleMask && !(*m.pSampleMask&1)))return false;
    if(!p.pDepthStencilState || !simple(*p.pDepthStencilState,VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO))return false;
    const auto& d=*p.pDepthStencilState;
    if(!d.depthTestEnable || d.depthBoundsTestEnable || d.stencilTestEnable ||
       d.depthCompareOp!=(kind==NativePipelineKind::visibility?VK_COMPARE_OP_GREATER:VK_COMPARE_OP_EQUAL) ||
       d.depthWriteEnable!=(kind==NativePipelineKind::visibility?VK_TRUE:VK_FALSE))return false;
    if(!p.pColorBlendState || !simple(*p.pColorBlendState,VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO) ||
       p.pColorBlendState->logicOpEnable || p.pColorBlendState->attachmentCount!=render.colorAttachmentCount || !p.pColorBlendState->pAttachments)return false;
    for(std::uint32_t i=0;i<p.pColorBlendState->attachmentCount;++i)if(p.pColorBlendState->pAttachments[i].blendEnable)return false;
    return true;
}
bool shadow_contract(const VkGraphicsPipelineCreateInfo& p){
    if(p.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO||p.flags||p.renderPass||p.subpass||
       p.basePipelineHandle||p.pTessellationState||p.stageCount!=1||!p.pNext)return false;
    const auto& render=*static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);
    if(render.sType!=VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO||render.pNext||render.viewMask||
       render.colorAttachmentCount||render.stencilAttachmentFormat!=VK_FORMAT_UNDEFINED||render.depthAttachmentFormat!=VK_FORMAT_D32_SFLOAT)return false;
    const auto dynamic=raster_dynamic(p);if(!dynamic[0]||!dynamic[1])return false;
    const auto& raster=*p.pRasterizationState;
    if(raster.depthClampEnable||raster.depthBiasEnable||raster.polygonMode!=VK_POLYGON_MODE_FILL||raster.lineWidth!=1||
       (raster.cullMode&~VK_CULL_MODE_FRONT_AND_BACK)||raster.frontFace>VK_FRONT_FACE_CLOCKWISE)return false;
    if(!p.pVertexInputState||!simple(*p.pVertexInputState,VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO)||
       p.pVertexInputState->vertexBindingDescriptionCount||p.pVertexInputState->vertexAttributeDescriptionCount||
       !p.pInputAssemblyState||!simple(*p.pInputAssemblyState,VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO)||
       p.pInputAssemblyState->topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST||p.pInputAssemblyState->primitiveRestartEnable)return false;
    if(!p.pMultisampleState||!simple(*p.pMultisampleState,VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO))return false;
    const auto& ms=*p.pMultisampleState;
    if(ms.rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT||ms.sampleShadingEnable||ms.alphaToCoverageEnable||ms.alphaToOneEnable||
       (ms.pSampleMask&&!(*ms.pSampleMask&1u)))return false;
    if(!p.pDepthStencilState||!simple(*p.pDepthStencilState,VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO))return false;
    const auto& depth=*p.pDepthStencilState;
    // Blend state is ignored for zero color attachments and is never read.
    return depth.depthTestEnable&&depth.depthWriteEnable&&depth.depthCompareOp==VK_COMPARE_OP_GREATER&&
        !depth.depthBoundsTestEnable&&!depth.stencilTestEnable;
}
std::string pipeline_observation(VkPipeline handle,const VkGraphicsPipelineCreateInfo& p,NativePipelineKind kind,
                                 bool layout_known,const VkPipelineShaderStageCreateInfo* vertex,const VkPipelineShaderStageCreateInfo* fragment){
    const auto name=[](const char* value){std::string out;if(!value)return std::string("null");for(unsigned i=0;i<32&&value[i];++i){const char c=value[i];out+=c>=' '&&c<='~'&&c!='|'?c:'?';}return out;};
    std::ostringstream s;s<<"pipeline="<<handle<<" kind="<<static_cast<unsigned>(kind)<<" layout="<<p.layout<<" layoutKnown="<<layout_known
        <<" stages="<<p.stageCount<<":"<<(vertex?name(vertex->pName):"absent")<<","<<(fragment?name(fragment->pName):"absent")
        <<" stageValid="<<(vertex&&stage(*vertex,VK_SHADER_STAGE_VERTEX_BIT,"vs_main"))<<","<<(fragment&&stage(*fragment,VK_SHADER_STAGE_FRAGMENT_BIT,"fs_main"))
        <<" contract="<<graphics_contract(p,kind)<<" create="<<p.sType<<","<<p.flags<<","<<p.renderPass<<","<<p.subpass<<","<<bool(p.basePipelineHandle)<<","<<p.basePipelineIndex<<","<<bool(p.pTessellationState);
    if(vertex)s<<" VS="<<vertex->sType<<","<<vertex->flags<<","<<bool(vertex->pNext)<<","<<bool(vertex->pSpecializationInfo);
    if(fragment)s<<" FS="<<fragment->sType<<","<<fragment->flags<<","<<bool(fragment->pNext)<<","<<bool(fragment->pSpecializationInfo);
    // Dependent fixed state may legally be ignored, with unreadable pointers,
    // outside this complete observed rendering shell. Log presence only there.
    const auto* rendering=static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);
    bool inspect=p.sType==VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO && !p.flags && !p.renderPass && !p.subpass &&
        !p.basePipelineHandle && !p.pTessellationState && p.stageCount==2 && vertex && fragment &&
        rendering && rendering->sType==VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO && !rendering->pNext &&
        p.pDynamicState && simple(*p.pDynamicState,VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO) &&
        p.pDynamicState->dynamicStateCount==5 && p.pDynamicState->pDynamicStates;
    const std::array<VkDynamicState,5> expected{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK};
    if(inspect)for(const auto state:expected)inspect=inspect&&std::count(p.pDynamicState->pDynamicStates,p.pDynamicState->pDynamicStates+5,state)==1;
    inspect=inspect && p.pRasterizationState && simple(*p.pRasterizationState,VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO) && !p.pRasterizationState->rasterizerDiscardEnable;
    if(inspect){const auto* render=static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);
        inspect=render && render->sType==VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO && !render->pNext && !render->viewMask &&
            render->depthAttachmentFormat==VK_FORMAT_D32_SFLOAT && render->stencilAttachmentFormat==VK_FORMAT_UNDEFINED && render->pColorAttachmentFormats;
        if(inspect)inspect=kind==NativePipelineKind::visibility?
            render->colorAttachmentCount==vis_formats.size()&&std::equal(vis_formats.begin(),vis_formats.end(),render->pColorAttachmentFormats):
            render->colorAttachmentCount==gbuf_formats.size()&&std::equal(gbuf_formats.begin(),gbuf_formats.end(),render->pColorAttachmentFormats);}
    if(!inspect){s<<" scalarSnapshot=unsupported-or-ignored statePointers="<<bool(p.pVertexInputState)<<","<<bool(p.pInputAssemblyState)<<","<<bool(p.pViewportState)<<","<<bool(p.pRasterizationState)<<","<<bool(p.pMultisampleState)<<","<<bool(p.pDepthStencilState)<<","<<bool(p.pColorBlendState)<<","<<bool(p.pDynamicState);return s.str().substr(0,1650);}
    const auto group=[&](const char* label,const auto* v){s<<" "<<label<<"=";if(v)s<<v->sType<<","<<v->flags<<","<<bool(v->pNext)<<":";else s<<"null";};
    const auto* vi=p.pVertexInputState;group("VI",vi);if(vi)s<<vi->vertexBindingDescriptionCount<<","<<vi->vertexAttributeDescriptionCount;
    const auto* ia=p.pInputAssemblyState;group("IA",ia);if(ia)s<<ia->topology<<","<<ia->primitiveRestartEnable;
    const auto* vp=p.pViewportState;group("VP",vp);if(vp)s<<vp->viewportCount<<","<<vp->scissorCount;
    const auto* r=p.pRasterizationState;group("R",r);if(r)s<<r->depthClampEnable<<","<<r->rasterizerDiscardEnable<<","<<r->polygonMode<<","<<r->cullMode<<","<<r->frontFace<<","<<r->depthBiasEnable<<","<<r->lineWidth<<","<<r->depthBiasConstantFactor<<","<<r->depthBiasClamp<<","<<r->depthBiasSlopeFactor;
    const auto* m=p.pMultisampleState;group("MS",m);if(m)s<<m->rasterizationSamples<<","<<m->sampleShadingEnable<<","<<m->minSampleShading<<","<<m->alphaToCoverageEnable<<","<<m->alphaToOneEnable<<","<<bool(m->pSampleMask)<<","<<(m->pSampleMask?*m->pSampleMask:0);
    const auto* d=p.pDepthStencilState;group("D",d);if(d)s<<d->depthTestEnable<<","<<d->depthWriteEnable<<","<<d->depthCompareOp<<","<<d->depthBoundsTestEnable<<","<<d->stencilTestEnable<<","<<d->minDepthBounds<<","<<d->maxDepthBounds;
    const auto* b=p.pColorBlendState;group("B",b);if(b){s<<b->logicOpEnable<<","<<b->logicOp<<","<<b->attachmentCount<<","<<bool(b->pAttachments);if(b->pAttachments)for(unsigned i=0;i<std::min(b->attachmentCount,6u);++i){const auto& a=b->pAttachments[i];s<<"["<<a.blendEnable<<","<<a.colorWriteMask<<","<<a.srcColorBlendFactor<<","<<a.dstColorBlendFactor<<","<<a.colorBlendOp<<","<<a.srcAlphaBlendFactor<<","<<a.dstAlphaBlendFactor<<","<<a.alphaBlendOp<<"]";}}
    const auto* dy=p.pDynamicState;group("DY",dy);if(dy){s<<dy->dynamicStateCount<<","<<bool(dy->pDynamicStates);if(dy->pDynamicStates)for(unsigned i=0;i<std::min(dy->dynamicStateCount,8u);++i)s<<","<<dy->pDynamicStates[i];}
    s<<" render="<<bool(p.pNext);if(p.pNext){const auto* render=static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);s<<","<<render->sType;if(render->sType==VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO){s<<","<<bool(render->pNext)<<","<<render->viewMask<<","<<render->depthAttachmentFormat<<","<<render->stencilAttachmentFormat<<","<<render->colorAttachmentCount<<","<<bool(render->pColorAttachmentFormats);if(render->pColorAttachmentFormats)for(unsigned i=0;i<std::min(render->colorAttachmentCount,6u);++i)s<<","<<render->pColorAttachmentFormats[i];}}
    return s.str().substr(0,1650);
}
}
NativeBufferBinding::operator bool()const noexcept{
    return info.buffer && generation && size && info.range && info.offset<size && info.range!=VK_WHOLE_SIZE &&
           info.range<=size-info.offset && (!set || (set_generation && set_version));
}
// Test builds may start the registry-state counter elsewhere (0 leaves the front table unused; a value near the
// top spends the counter early) and may count the table's hits and the lookups that asked the registries.
#ifndef EVRM_NATIVE_VIEW_FRONT_FIRST_STATE
#define EVRM_NATIVE_VIEW_FRONT_FIRST_STATE 1
#endif
#ifdef EVRM_NATIVE_VIEW_FRONT_STATISTICS
std::uint64_t native_view_front_statistics[2]{};
#define EVRM_NATIVE_VIEW_FRONT_COUNT(which) (++native_view_front_statistics[which])
#else
#define EVRM_NATIVE_VIEW_FRONT_COUNT(which) ((void)0)
#endif
struct NativeState::Impl{
    struct Buffer{VkDeviceSize size=0;VkBufferUsageFlags usage=0;std::uint64_t generation=0;};
    struct HandleHash{
        template<class H>std::size_t operator()(H h)const noexcept{
            // Fold high product bits down for aligned handles and MSVC's low-bit bucket mask.
            const auto mixed=std::uint64_t(reinterpret_cast<std::uintptr_t>(h))*0x9E3779B97F4A7C15ULL;
            return static_cast<std::size_t>(mixed^(mixed>>32));
        }
    };
    template<class H,class T>using Handles=std::unordered_map<H,T,HandleHash>;
    struct BindingEntry{VkDescriptorSetLayoutBinding decl;VkDescriptorBindingFlags flags;};
    struct Layout{
        std::uint64_t generation=0;
        std::uint32_t dynamic_count=0;
        bool sampler_bindings_complete=true;
        NativeBindingTable<NativeSamplerToken> immutable_samplers;
        std::vector<BindingEntry> bindings;
        std::array<std::int16_t,64> index{};
        bool index_bindings(){
            static_assert(binding_cap<=INT16_MAX);
            index.fill(-1);
            std::sort(bindings.begin(),bindings.end(),[](const auto& a,const auto& b){return a.decl.binding<b.decl.binding;});
            for(std::size_t i=0;i<bindings.size();++i){
                const auto key=bindings[i].decl.binding;
                if(i && bindings[i-1].decl.binding==key)return false;
                if(key<index.size())index[key]=static_cast<std::int16_t>(i);
            }
            return true;
        }
        const BindingEntry* find(std::uint32_t key)const noexcept{
            if(key<index.size())return index[key]<0?nullptr:&bindings[index[key]];
            const auto it=std::lower_bound(bindings.begin(),bindings.end(),key,
                [](const auto& entry,std::uint32_t value){return entry.decl.binding<value;});
            return it!=bindings.end() && it->decl.binding==key?&*it:nullptr;
        }
        const VkDescriptorSetLayoutBinding& declaration(std::uint32_t key)const{
            if(const auto* entry=find(key))return entry->decl;
            throw std::out_of_range("undeclared descriptor binding");
        }
        bool immutable(std::uint32_t key)const noexcept{return immutable_samplers.find(key)!=immutable_samplers.end();}
    };
    struct LayoutRef{VkDescriptorSetLayout handle{};std::uint64_t generation=0;};
    struct PipelineLayout{std::array<LayoutRef,32> layouts{};std::uint8_t count=0;std::uint64_t generation=0;bool compute_word_root=false;std::uint32_t dynamic_count=0;};
    struct Cell{VkDescriptorBufferInfo info{};std::uint64_t generation=0;};
    struct Content{std::vector<Cell> cells;bool known=false,poisoned=false;};
    // raw_known means an exact scalar payload was observed, not usable image provenance.
    struct SampledCell{VkDescriptorImageInfo info{};NativeSampledImageView view;bool known=false,poisoned=false,raw_known=false,storage_known=false,storage_poisoned=false;};
    struct SamplerCell{NativeSamplerToken identity;bool known=false,poisoned=false;};
    struct SceneCell{VkDescriptorImageInfo info{};NativeSceneImageToken image;VkDescriptorType type=VK_DESCRIPTOR_TYPE_MAX_ENUM;bool known=false,poisoned=false;};
    struct Set{VkDescriptorPool pool{};std::size_t pool_index=0;LayoutRef layout;std::uint64_t generation=0,version=1;bool poisoned=false,scene_poisoned=false,sampler_poisoned=false;NativeBindingTable<SamplerCell> samplers;NativeBindingTable<Content> contents;NativeBindingTable<SampledCell> sampled;NativeBindingTable<SceneCell> scene;std::array<std::uint32_t,6> rejected_update{};};
    struct Template{LayoutRef layout;std::vector<VkDescriptorUpdateTemplateEntry> entries;};
    struct Shader{
        NativePipelineKind kind=NativePipelineKind::other;
        std::uint32_t bytes=0;
        detail::Sha256Digest digest{};
        NativeVolumeProducerContract volume_producer{};
    };
    struct Pipeline{NativePipelineState state;VkPipelineBindPoint point{};std::uint64_t layout_generation=0,generation=0;std::array<bool,2> raster_dynamic{};};
    struct Image{VkImageCreateInfo info{};std::uint64_t generation=0;std::vector<VkFormat> view_formats;};
    struct View{VkImageViewCreateInfo info{};std::uint64_t image_generation=0;VkImageUsageFlags usage=0;std::uint64_t generation=0;};
    struct SampledImage{VkImageType type{};VkFormat format{};VkExtent3D extent{};std::uint32_t mips=0,layers=0;VkImageUsageFlags usage=0;std::uint64_t generation=0;VkImageCreateFlags flags=0;std::uint32_t format_count=0;std::array<VkFormat,16> formats{};};
    struct Bind{
        VkPipeline pipeline{};std::uint64_t pipeline_generation=0;
        VkPipelineLayout layout{};std::uint64_t layout_generation=0;
        std::array<std::pair<VkDescriptorSet,std::uint64_t>,32> sets{};
        std::uint8_t count=0;
        bool complete=false;
        std::vector<std::uint32_t> dynamic_offsets;
        void clear_sets()noexcept{
            complete=false;count=0;layout=VK_NULL_HANDLE;layout_generation=0;dynamic_offsets.clear();
        }
    };
    struct Command{std::array<Bind,2> points;std::array<VkPipeline,2> observed_pipeline{};std::array<VkPipelineLayout,2> observed_layout{};std::array<std::array<std::uint32_t,3>,2> observed_sets{};NativeRasterState raster;NativeComputeRootValue compute_root;NativeDispatchObservation dispatch;};
    mutable std::mutex mutex;
    std::atomic<bool> available{true};
    std::uint64_t next_generation=1;
    std::uint64_t buffers_epoch=1;
    NativeSamplerMetadata samplers{NativeSamplerMetadata::capacity,log_event};
    bool sampler_descriptors_available=true;
    std::size_t sampler_cell_count=0,sampler_layout_count=0;
    NativeTableUsage sampler_cells_usage{"native-state.sampler-cells",65536};
    NativeTableUsage immutable_samplers_usage{"native-state.immutable-samplers",32768};
    NativeSceneImageMetadata scene_images{NativeSceneImageMetadata::image_capacity,NativeSceneImageMetadata::view_capacity,log_event};
    NativeCubeUpload cube_upload;
    // Negative filter only: collisions cause a bounded lookup, never admission.
    // Ordinary non-cube copy/barrier hooks do not acquire the metadata mutex.
    std::array<std::atomic<std::uint64_t>,16> cube_bits{},cube_command_bits{},cube_fence_bits{};
    std::atomic<bool> cube_completion_pending{false};
    template<class H>static std::uint32_t cube_hash(H h)noexcept{auto v=reinterpret_cast<std::uintptr_t>(h);v^=v>>17;v*=0xed5ad4bbU;v^=v>>11;return std::uint32_t(v&1023);}
    template<class H>static bool maybe(const std::array<std::atomic<std::uint64_t>,16>& bits,H h)noexcept{const auto hash=cube_hash(h);return (bits[hash>>6].load(std::memory_order_acquire)&(std::uint64_t(1)<<(hash&63)))!=0;}
    bool maybe_cube(VkImage h)const noexcept{return maybe(cube_bits,h);}
    bool maybe_cube_command(VkCommandBuffer h)const noexcept{return maybe(cube_command_bits,h);}
    template<class H>static void mark(std::array<std::atomic<std::uint64_t>,16>& bits,H h)noexcept{const auto hash=cube_hash(h);bits[hash>>6].fetch_or(std::uint64_t(1)<<(hash&63),std::memory_order_release);}
    void rebuild_cube_completion_filter()noexcept{
        std::array<std::uint64_t,16> bits{};cube_upload.each_pending_fence([&](VkFence f){const auto hash=cube_hash(f);bits[hash>>6]|=std::uint64_t(1)<<(hash&63);});
        for(std::size_t n=0;n<bits.size();++n)cube_fence_bits[n].store(bits[n],std::memory_order_release);
        cube_completion_pending.store(cube_upload.completion_pending(),std::memory_order_release);
    }
    void rebuild_cube_filters()noexcept{
        std::array<std::uint64_t,16> image_bits{},command_bits{};
        cube_upload.each_image([&](VkImage h){const auto hash=cube_hash(h);image_bits[hash>>6]|=std::uint64_t(1)<<(hash&63);});
        cube_upload.each_command([&](VkCommandBuffer h){const auto hash=cube_hash(h);command_bits[hash>>6]|=std::uint64_t(1)<<(hash&63);});
        for(std::size_t i=0;i<16;++i){cube_bits[i].store(image_bits[i],std::memory_order_release);cube_command_bits[i].store(command_bits[i],std::memory_order_release);}
    }
    bool scene_descriptors_available=true;
    std::size_t scene_cell_count=0;
    NativeTableUsage scene_cells_usage{"native-state.scene-cells",131072};
    Handles<VkBuffer,Buffer> buffers;
    Handles<VkDescriptorSetLayout,Layout> layouts;
    Handles<VkPipelineLayout,PipelineLayout> pipeline_layouts;
    Handles<VkDescriptorSet,Set> sets;
    Handles<VkDescriptorPool,std::vector<VkDescriptorSet>> pool_sets;
    std::map<VkDescriptorUpdateTemplate,Template> templates;
    std::map<VkShaderModule,Shader> shaders;
    Handles<VkPipeline,Pipeline> pipelines;
    Handles<VkPipeline,std::array<bool,2>> raster_declarations;
    std::map<VkImage,Image> images;
    std::map<VkImageView,View> views;
    std::map<VkImageView,View> attachment_views;
    // Separate bounded candidate caches: ordinary2D textures never evict3D
    // volume facts or exhaust the old attachment registry. Eviction only
    // makes sampled certificates unavailable; generations are never recycled.
    std::array<std::map<VkImage,SampledImage>,2> sampled_images;
    std::array<std::map<VkImageView,NativeSampledImageView>,2> sampled_views;
    // Front table for the two answers a descriptor write stores about its image view: the scene registry's token
    // and the sampled-image cache's view. Each is a function of the handle and of those two registries alone, and
    // the registries change only inside the four image and view lifetime calls, each of which calls
    // views_changing() before anything else. An entry answers for one handle under one registry state and is
    // ignored under any other. Entries hold values, never references, and own nothing; the table has a fixed
    // size, so it allocates nothing and has no eviction of its own beyond overwriting a row. Only writes consult
    // it: every read still asks the registries, so what a caller is told is checked against them as before.
    struct ViewAnswers{NativeSceneImageToken scene;NativeSampledImageView sampled;};
    struct ViewFront{
        static constexpr unsigned row_bits=9; // 512 rows of two entries
        static constexpr std::size_t rows=std::size_t(1)<<row_bits;
        struct Key{VkImageView view{};std::uint64_t state=0;};
        std::array<std::array<Key,2>,rows> keys{};
        std::array<std::array<ViewAnswers,2>,rows> answers{};
        std::array<std::uint8_t,rows> replace{}; // the entry of a row to overwrite next: the one not used last
    };
    ViewFront view_front;
    // The registries' state, counted. 0 once the counter is spent: from then on every write asks the registries
    // itself, exactly as it did before there was a table.
    std::uint64_t views_state=EVRM_NATIVE_VIEW_FRONT_FIRST_STATE;
    void views_changing()noexcept{if(views_state)views_state=views_state==std::numeric_limits<std::uint64_t>::max()?0:views_state+1;}
    // Called only while views_state is not 0. A miss asks both registries once and keeps both answers.
    const ViewAnswers& view_answers(VkImageView h)noexcept{
        const auto row=static_cast<std::size_t>((static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(h))*0x9E3779B97F4A7C15ull)>>(64-ViewFront::row_bits));
        auto& keys=view_front.keys[row];
        for(unsigned n=0;n<2;++n)if(keys[n].view==h&&keys[n].state==views_state){
            view_front.replace[row]=static_cast<std::uint8_t>(1-n);EVRM_NATIVE_VIEW_FRONT_COUNT(0);return view_front.answers[row][n];}
        const unsigned n=view_front.replace[row]&1u;view_front.replace[row]=static_cast<std::uint8_t>(1-n);
        auto& out=view_front.answers[row][n];keys[n]={};
        out.scene=scene_images.token(h);out.sampled=sampled_view(h);keys[n]={h,views_state};
        EVRM_NATIVE_VIEW_FRONT_COUNT(1);return out;
    }
    Handles<VkCommandBuffer,Command> commands;
    std::array<std::string,2> native_pipeline_observations;
    NativeTableUsage buffers_usage{"native-state.buffers",cap};
    NativeTableUsage layouts_usage{"native-state.layouts",cap};
    NativeTableUsage pipeline_layouts_usage{"native-state.pipeline-layouts",cap};
    NativeTableUsage sets_usage{"native-state.sets",16384};
    NativeTableUsage templates_usage{"native-state.templates",cap};
    NativeTableUsage shaders_usage{"native-state.shaders",cap};
    NativeTableUsage pipelines_usage{"native-state.pipelines",cap};
    NativeTableUsage raster_declarations_usage{"native-state.raster-declarations",cap};
    NativeTableUsage images_usage{"native-state.images",cap};
    NativeTableUsage views_usage{"native-state.views",cap};
    NativeTableUsage attachment_views_usage{"native-state.attachment-views",cap};
    NativeTableUsage commands_usage{"native-state.commands",command_cap};
    NativeTableUsage volume_images_usage{"native-state.volume-images",volume_lifetime_cap};
    NativeTableUsage volume_views_usage{"native-state.volume-views",volume_lifetime_cap};
    void log_table_peaks()const noexcept{
        for(const auto* usage:{&buffers_usage,&layouts_usage,&pipeline_layouts_usage,&sets_usage,
                              &templates_usage,&shaders_usage,&pipelines_usage,&raster_declarations_usage,
                              &images_usage,&views_usage,&attachment_views_usage,&commands_usage,
                              &volume_images_usage,&volume_views_usage,&scene_cells_usage,&sampler_cells_usage,&immutable_samplers_usage})
            usage->log_peak(log_event);
        scene_images.log_table_peaks();
        samplers.log_table_peaks();
    }
    std::uint64_t generation(){if(next_generation==std::numeric_limits<std::uint64_t>::max())throw std::bad_alloc();return next_generation++;}
    void retire_buffer(VkBuffer handle){
        const auto found=buffers.find(handle);
        if(found==buffers.end())return;
        // Skin, mesh and instance data are storage bindings. A fresh handle
        // cannot retire a captured pose, but replacement must check the old usage.
        if(found->second.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT){
            if(buffers_epoch==std::numeric_limits<std::uint64_t>::max())throw std::bad_alloc();
            ++buffers_epoch;
        }
        buffers.erase(found);
    }
    template<class Map,class Key,class Value>void store(Map& map,NativeTableUsage& usage,Key key,Value&& value){
        const auto at=map.find(key);
        if(at!=map.end()){
            at->second=std::forward<Value>(value);
            return;
        }
        if(!usage.has_room(map.size(),log_event))return;
        map.emplace(key,std::forward<Value>(value));
        usage.observed(map.size());
    }
    template<class F>void write(F&& f)noexcept{
        try{std::lock_guard<std::mutex> lock(mutex);if(available)f();}catch(...){available=false;}
    }
    template<class R,class F>R read(F&& f,bool diagnostic=false)const noexcept{
        try{std::lock_guard<std::mutex> lock(mutex);if(available||diagnostic)return f();}catch(...){return {};}
        return {};
    }
    const Layout* layout(LayoutRef ref)const{
        const auto it=layouts.find(ref.handle);return it!=layouts.end() && it->second.generation==ref.generation?&it->second:nullptr;
    }
    const PipelineLayout* pipeline_layout(VkPipelineLayout handle)const{
        const auto it=pipeline_layouts.find(handle);if(it==pipeline_layouts.end())return nullptr;
        for(std::size_t i=0;i<it->second.count;++i)if(!layout(it->second.layouts[i]))return nullptr;
        return &it->second;
    }
    // One locked write's current declaration, never retained across operations.
    // Validators may poison/repair metadata, but cannot retire this set/layout.
    struct DirectTarget{Set* set=nullptr;const Layout* declaration=nullptr;const VkDescriptorSetLayoutBinding* binding=nullptr;};
    static const VkDescriptorSetLayoutBinding* declared_span(const Layout* l,std::uint32_t binding,std::uint32_t first,std::uint32_t count,VkDescriptorType type){
        if(!l || !count || count>(buffer_type(type)?cap:opaque_cap))return nullptr;
        const auto it=l->find(binding);
        return it && it->decl.descriptorType==type && descriptor_type(type) &&
            first<=it->decl.descriptorCount && count<=it->decl.descriptorCount-first?&it->decl:nullptr;
    }
    DirectTarget direct_target(VkDescriptorSet handle,std::uint32_t binding,std::uint32_t first,std::uint32_t count,VkDescriptorType type){
        const auto it=sets.find(handle);if(it==sets.end())return {};
        const auto* l=layout(it->second.layout);return {&it->second,l,declared_span(l,binding,first,count,type)};
    }
    bool set_valid(const Set& s)const{return layout(s.layout)!=nullptr;}
    void bump(Set& s){if(s.version==std::numeric_limits<std::uint64_t>::max())throw std::bad_alloc();++s.version;}
    void poison(Set& s){bump(s);s.poisoned=true;for(auto& pair:s.contents){pair.second.known=false;pair.second.poisoned=true;}for(auto& pair:s.sampled){pair.second.known=false;pair.second.poisoned=true;pair.second.raw_known=false;pair.second.storage_known=false;pair.second.storage_poisoned=true;}}
    template<class M,class K,class V>void sampled_store(M& map,K key,V&& value,std::size_t limit){
        if(map.size()>=limit&&map.find(key)==map.end())map.erase(map.begin());
        map.insert_or_assign(key,std::forward<V>(value));
    }
    void sampled_image(VkImage h,const VkImageCreateInfo& i){
        for(auto& m:sampled_images)m.erase(h);
        if(!h||i.sType!=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO||!(i.usage&VK_IMAGE_USAGE_SAMPLED_BIT)||
           (i.imageType!=VK_IMAGE_TYPE_2D&&i.imageType!=VK_IMAGE_TYPE_3D)||!sampled_color_format(i.format)||
           !i.extent.width||!i.extent.height||!i.extent.depth||i.extent.width>32768||i.extent.height>32768||i.extent.depth>32768||
           !i.mipLevels||i.mipLevels>16||!i.arrayLayers||i.arrayLayers>2048||i.samples!=VK_SAMPLE_COUNT_1_BIT||
           i.tiling!=VK_IMAGE_TILING_OPTIMAL||(i.imageType==VK_IMAGE_TYPE_2D&&i.extent.depth!=1)||(i.imageType==VK_IMAGE_TYPE_3D&&i.arrayLayers!=1))return;
        const bool plain=!i.flags&&!i.pNext;
        const bool radiance=i.imageType==VK_IMAGE_TYPE_3D&&i.format==VK_FORMAT_R32_UINT&&i.flags==VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT&&i.pNext;
        if(!plain&&!radiance)return; // Reject unsupported shells before reading extension data.
        SampledImage out{i.imageType,i.format,i.extent,i.mipLevels,i.arrayLayers,i.usage,0};out.flags=i.flags;
        if(radiance){const auto& list=*static_cast<const VkImageFormatListCreateInfo*>(i.pNext);
            if(list.sType!=VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO||list.pNext||!list.viewFormatCount||list.viewFormatCount>out.formats.size()||!list.pViewFormats)return;
            for(std::uint32_t n=0;n<list.viewFormatCount;++n){if(list.pViewFormats[n]==VK_FORMAT_UNDEFINED)return;out.formats[n]=list.pViewFormats[n];}
            out.format_count=list.viewFormatCount;
            if(std::find(out.formats.begin(),out.formats.begin()+out.format_count,i.format)==out.formats.begin()+out.format_count)return;
        }
        const auto index=i.imageType==VK_IMAGE_TYPE_3D?1u:0u;out.generation=generation();
        if(index)store(sampled_images[index],volume_images_usage,h,std::move(out));
        else sampled_store(sampled_images[index],h,std::move(out),1024);
    }
    NativeSampledImageView sampled_view(VkImageView h)const{
        for(unsigned n=0;n<2;++n){const auto v=sampled_views[n].find(h);if(v==sampled_views[n].end())continue;
            const auto i=sampled_images[n].find(v->second.image);if(i!=sampled_images[n].end()&&i->second.generation==v->second.image_generation)return v->second;}
        return {};
    }
    void sampled_view(VkImageView h,const VkImageViewCreateInfo& i){
        for(auto& m:sampled_views)m.erase(h);
        if(!h||i.sType!=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO||i.flags||i.components.r!=VK_COMPONENT_SWIZZLE_IDENTITY||
           i.components.g!=VK_COMPONENT_SWIZZLE_IDENTITY||i.components.b!=VK_COMPONENT_SWIZZLE_IDENTITY||i.components.a!=VK_COMPONENT_SWIZZLE_IDENTITY)return;
        const auto index=i.viewType==VK_IMAGE_VIEW_TYPE_3D?1u:0u;
        const auto found=sampled_images[index].find(i.image);if(found==sampled_images[index].end())return;const auto& image=found->second;
        const bool radiance=image.type==VK_IMAGE_TYPE_3D&&image.format==VK_FORMAT_R32_UINT&&image.flags==VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT&&image.format_count;
        const bool format=radiance?((i.format==VK_FORMAT_R32_UINT||i.format==VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)&&
            std::find(image.formats.begin(),image.formats.begin()+image.format_count,i.format)!=image.formats.begin()+image.format_count):i.format==image.format;
        if((i.viewType!=VK_IMAGE_VIEW_TYPE_2D&&i.viewType!=VK_IMAGE_VIEW_TYPE_3D)||!format||
           i.subresourceRange.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT||i.subresourceRange.levelCount!=1||i.subresourceRange.layerCount!=1||
           i.subresourceRange.baseMipLevel>=image.mips||i.subresourceRange.baseArrayLayer>=image.layers||
           (index&&i.subresourceRange.baseArrayLayer))return;
        auto usage=image.usage;
        if(i.pNext){const auto& u=*static_cast<const VkImageViewUsageCreateInfo*>(i.pNext);
            if(u.sType!=VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO||u.pNext||!u.usage||(u.usage&~usage))return;
            usage=u.usage;}
        if(!(usage&VK_IMAGE_USAGE_SAMPLED_BIT)&&!radiance)return;
        NativeSampledImageView out;out.view=h;out.image=i.image;out.image_type=image.type;out.samples=VK_SAMPLE_COUNT_1_BIT;
        out.view_type=i.viewType;out.format=i.format;out.extent={std::max(1u,image.extent.width>>i.subresourceRange.baseMipLevel),
            std::max(1u,image.extent.height>>i.subresourceRange.baseMipLevel),std::max(1u,image.extent.depth>>i.subresourceRange.baseMipLevel)};
        out.subresource=i.subresourceRange;out.usage=usage;out.image_generation=image.generation;out.view_generation=generation();
        out.image_flags=image.flags;out.image_usage=image.usage;out.image_format_count=image.format_count;out.image_formats=image.formats;
        out.image_format=image.format;out.mip_levels=image.mips;out.array_layers=image.layers;
        if(index)store(sampled_views[index],volume_views_usage,h,std::move(out));
        else sampled_store(sampled_views[index],h,std::move(out),1024);
    }
    bool sampled_current(const SampledCell& cell)const{return cell.known&&(cell.view.usage&VK_IMAGE_USAGE_SAMPLED_BIT)&&cell.info.imageView&&sampled_layout(cell.info.imageLayout)&&same_view(cell.view,sampled_view(cell.info.imageView));}
    bool storage_current(const SampledCell& cell)const{
        return cell.storage_known&&!cell.storage_poisoned&&cell.raw_known&&!cell.poisoned&&cell.info.imageView&&cell.info.imageLayout==VK_IMAGE_LAYOUT_GENERAL&&
            cell.view.view&&(cell.view.usage&VK_IMAGE_USAGE_STORAGE_BIT)&&same_view(cell.view,sampled_view(cell.info.imageView));
    }
    void sampled_direct(VkDescriptorSet h,std::uint32_t binding,std::uint32_t first,std::uint32_t count,const VkDescriptorImageInfo* value,bool valid,std::uint32_t op=1,VkDescriptorType type=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,const DirectTarget* context=nullptr){
        const auto target=context?*context:direct_target(h,binding,first,count,type);if(!target.set)return;auto& s=*target.set;
        if(!valid||!target.binding){reject(s,op,binding,first,count,type,!valid?1:2);return;}
        if(target.binding->descriptorCount!=1){s.sampled.erase(binding);bump(s);return;}
        if(!value){reject(s,op,binding,first,count,type,3);return;}
        auto& cell=s.sampled[binding];const bool storage_poisoned=cell.storage_poisoned;cell={};cell.info={VK_NULL_HANDLE,value->imageView,value->imageLayout};if(views_state)cell.view=view_answers(value->imageView).sampled;else{EVRM_NATIVE_VIEW_FRONT_COUNT(1);cell.view=sampled_view(value->imageView);}
        cell.raw_known=true;cell.known=type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE&&cell.view.view&&(cell.view.usage&VK_IMAGE_USAGE_SAMPLED_BIT)&&sampled_layout(cell.info.imageLayout);
        cell.poisoned=type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE&&!cell.known;
        if(type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){const bool current=cell.view.view&&(cell.view.usage&VK_IMAGE_USAGE_STORAGE_BIT)&&cell.info.imageLayout==VK_IMAGE_LAYOUT_GENERAL;
            cell.storage_known=current&&(op==1||(!storage_poisoned&&!s.poisoned));cell.storage_poisoned=!cell.storage_known;}
        bump(s);
    }
    // Diagnostic POD only: operation,binding,first,count,type,reason. Never retain caller data pointers.
    void reject(Set& s,std::uint32_t op,std::uint32_t binding,std::uint32_t first,std::uint32_t count,std::uint32_t type,std::uint32_t reason){s.rejected_update={op,binding,first,count,type,reason};poison(s);}
    void poison_all(){for(auto& pair:sets){sampler_poison(pair.second);scene_poison(pair.second);reject(pair.second,4,0,0,0,UINT32_MAX,9);}}
    // Independent descriptor-at-write facts. Legacy unsupported-view poison is
    // not evidence of an unobserved image update; neither census can grant use.
    static bool scene_type(VkDescriptorType type){return type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE||type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;}
    void scene_forget(Set& s)noexcept{sampler_forget(s);scene_cell_count-=s.scene.size();s.scene.clear();}
    void unlink_pool(const Set& set)noexcept{
        const auto pool=pool_sets.find(set.pool);
        auto& members=pool->second;
        if(set.pool_index!=members.size()-1){
            members[set.pool_index]=members.back();
            sets.find(members.back())->second.pool_index=set.pool_index;
        }
        members.pop_back();
        if(members.empty())pool_sets.erase(pool);
    }
    void erase_set(VkDescriptorSet handle)noexcept{
        const auto old=sets.find(handle);
        if(old==sets.end())return;
        unlink_pool(old->second);
        scene_forget(old->second);
        sets.erase(old);
    }
    void allocate_set(VkDescriptorSet handle,VkDescriptorPool pool,LayoutRef ref){
        const auto serial=generation();
        // Replacements have a free slot even at the limit. Avoid probing twice below it.
        const auto live=sets.size();
        const bool replacing_at_limit=live>=sets_usage.limit && sets.find(handle)!=sets.end();
        if(!sets_usage.has_room(live-replacing_at_limit,log_event))return;
        const auto [at,inserted]=sets.try_emplace(handle);
        auto& set=at->second;
        auto slot=set.pool_index;
        if(set.pool!=pool){
            // Finish all throwing work before unlinking the old identity. A failed
            // append must leave neither an empty pool nor a provisional set.
            try{
                auto& members=pool_sets[pool];
                slot=members.size();
                members.push_back(handle);
            }catch(...){
                const auto failed=pool_sets.find(pool);
                if(failed!=pool_sets.end() && failed->second.empty())pool_sets.erase(failed);
                if(inserted)sets.erase(at);
                throw;
            }
            if(!inserted)unlink_pool(set);
        }
        if(!inserted){
            scene_forget(set);
            static_assert(std::is_nothrow_move_assignable_v<Set>);
            set=Set{};
        }
        set.pool=pool;set.pool_index=slot;set.layout=ref;set.generation=serial;
        sets_usage.observed(sets.size());
    }
    void scene_disable()noexcept{scene_descriptors_available=false;for(auto& pair:sets)scene_forget(pair.second);}
    template<class F>void scene_observe(F&& f)noexcept{
        if(!scene_descriptors_available)return;
        try{f();}catch(...){scene_disable();}
    }
    void scene_poison(Set& s)noexcept{s.scene_poisoned=true;for(auto& pair:s.scene){pair.second.known=false;pair.second.poisoned=true;}}
    SceneCell* scene_slot(Set& s,std::uint32_t binding){
        const auto found=s.scene.find(binding);if(found!=s.scene.end())return &found->second;
        // A dropped write leaves absent bindings unknown until a direct repair.
        if(!scene_cells_usage.has_room(scene_cell_count,log_event)){s.scene_poisoned=true;return nullptr;}
        auto inserted=s.scene.emplace(binding,SceneCell{});scene_cells_usage.observed(++scene_cell_count);return &inserted.first->second;
    }
    bool scene_current(const SceneCell& c)const{return c.known&&!c.poisoned&&scene_type(c.type)&&
        c.info.imageView==c.image.view&&!c.info.sampler&&scene_images.current(c.image);}
    bool scene_damaged(const Set& s,std::uint32_t binding)const{
        const auto old=s.scene.find(binding);return old==s.scene.end()?s.scene_poisoned:old->second.poisoned||!scene_current(old->second);
    }
    void scene_direct(VkDescriptorSet h,std::uint32_t binding,std::uint32_t first,std::uint32_t count,VkDescriptorType type,
                      const VkDescriptorImageInfo* value,bool valid,bool repair=true,const DirectTarget* context=nullptr){
        const auto target=context?*context:direct_target(h,binding,first,count,type);if(!target.set)return;auto& s=*target.set;
        if(!valid||!target.binding){scene_poison(s);return;}
        if(!scene_type(type))return;
        if(target.binding->descriptorCount!=1){const auto old=s.scene.find(binding);
            if(old!=s.scene.end()){s.scene.erase(old);--scene_cell_count;}return;}
        const bool damaged=!repair&&scene_damaged(s,binding);auto* c=scene_slot(s,binding);if(!c)return;
        *c={};c->type=type;
        if(value){c->info={VK_NULL_HANDLE,value->imageView,value->imageLayout};if(views_state)c->image=view_answers(value->imageView).scene;else{EVRM_NATIVE_VIEW_FRONT_COUNT(1);c->image=scene_images.token(value->imageView);}}
        c->known=!damaged&&bool(c->image);c->poisoned=!c->known;
    }
    void scene_copy(const VkCopyDescriptorSet& c){
        const auto dst=sets.find(c.dstSet);if(dst==sets.end())return;auto& target=dst->second;const auto src=sets.find(c.srcSet);
        if(c.sType!=VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET||c.pNext||src==sets.end()||!set_valid(src->second)||!set_valid(target)){scene_poison(target);return;}
        const auto* l=layout(src->second.layout);const auto declaration=l->find(c.srcBinding);
        if(!declaration||!span(src->second,c.srcBinding,c.srcArrayElement,c.descriptorCount,declaration->decl.descriptorType)||
           !span(target,c.dstBinding,c.dstArrayElement,c.descriptorCount,declaration->decl.descriptorType)||
           (c.srcSet==c.dstSet&&c.srcBinding==c.dstBinding&&c.srcArrayElement<c.dstArrayElement+c.descriptorCount&&c.dstArrayElement<c.srcArrayElement+c.descriptorCount)){
            scene_poison(target);return;}
        const auto type=declaration->decl.descriptorType;if(!scene_type(type))return;
        if(layout(target.layout)->declaration(c.dstBinding).descriptorCount!=1)return;
        const auto source=src->second.scene.find(c.srcBinding);
        const bool known=source!=src->second.scene.end()&&scene_current(source->second)&&!scene_damaged(target,c.dstBinding);
        const auto retained=known?source->second:SceneCell{};auto* out=scene_slot(target,c.dstBinding);if(!out)return;
        *out=retained;out->type=type;out->known=known;out->poisoned=!known;
    }
    void scene_template(VkDescriptorSet h,VkDescriptorUpdateTemplate update,const void* data){
        const auto s=sets.find(h);if(s==sets.end())return;const auto t=templates.find(update);
        if(t==templates.end()||!data||!layout(t->second.layout)||s->second.layout.handle!=t->second.layout.handle||
           s->second.layout.generation!=t->second.layout.generation){scene_poison(s->second);return;}
        for(const auto& e:t->second.entries){if(!scene_type(e.descriptorType))continue;
            if(layout(s->second.layout)->declaration(e.dstBinding).descriptorCount!=1)continue;
            VkDescriptorImageInfo value{};std::memcpy(&value,static_cast<const unsigned char*>(data)+e.offset,sizeof(value));
            scene_direct(h,e.dstBinding,e.dstArrayElement,e.descriptorCount,e.descriptorType,&value,true,false);}
    }
    NativeSceneImageDescriptor scene_source(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const{
        if(!scene_descriptors_available||!scene_images.available())return {};const auto* s=current_set(state,index,false);if(!s)return {};
        for(std::uint32_t n=0;n<state.sets.size();++n)if(!current_set(state,n,false))return {};
        const auto* l=layout(s->layout);const auto d=l->find(binding);
        if(!d||!scene_type(d->decl.descriptorType)||d->decl.descriptorCount!=1)return {};
        const auto c=s->scene.find(binding);if(c==s->scene.end()||!scene_current(c->second)||c->second.type!=d->decl.descriptorType)return {};
        return {c->second.info,c->second.image,state.sets[index],d->decl.descriptorType,binding,s->generation,s->version,d->flags};
    }
    void sampler_forget(Set& s)noexcept{sampler_cell_count-=s.samplers.size();s.samplers.clear();}
    void sampler_forget_layout(VkDescriptorSetLayout h)noexcept{
        const auto l=layouts.find(h);if(l!=layouts.end()){sampler_layout_count-=l->second.immutable_samplers.size();l->second.immutable_samplers.clear();}
    }
    void sampler_disable()noexcept{
        sampler_descriptors_available=false;for(auto& s:sets)sampler_forget(s.second);
        for(auto& l:layouts)l.second.immutable_samplers.clear();sampler_layout_count=0;
    }
    template<class F>void sampler_observe(F&& f)noexcept{
        if(!sampler_descriptors_available)return;try{f();}catch(...){sampler_disable();}
    }
    void sampler_poison(Set& s)noexcept{s.sampler_poisoned=true;for(auto& c:s.samplers){c.second.known=false;c.second.poisoned=true;}}
    void sampler_layout(Layout& l,const VkDescriptorSetLayoutCreateInfo& info){
        for(std::uint32_t n=0;n<info.bindingCount;++n){const auto& b=info.pBindings[n];
            if(b.descriptorType!=VK_DESCRIPTOR_TYPE_SAMPLER||b.descriptorCount!=1||!b.pImmutableSamplers)continue;
            if(!immutable_samplers_usage.has_room(sampler_layout_count,log_event)){
                // Without every immutable declaration, a write could appear to override one.
                l.sampler_bindings_complete=false;
                sampler_layout_count-=l.immutable_samplers.size();l.immutable_samplers.clear();return;
            }
            l.immutable_samplers.emplace(b.binding,samplers.token(b.pImmutableSamplers[0]));immutable_samplers_usage.observed(++sampler_layout_count);
        }
    }
    SamplerCell sampler_cell(const Set& s,std::uint32_t binding)const{
        const auto* l=layout(s.layout);if(!l||!l->sampler_bindings_complete)return {};const auto i=l->immutable_samplers.find(binding);
        if(i!=l->immutable_samplers.end())return {i->second,samplers.current(i->second),false};
        const auto c=s.samplers.find(binding);return c==s.samplers.end()?SamplerCell{}:c->second;
    }
    bool sampler_current(const SamplerCell& c)const{return c.known&&!c.poisoned&&samplers.current(c.identity);}
    bool sampler_damaged(const Set& s,std::uint32_t binding)const{
        const auto c=s.samplers.find(binding);return c==s.samplers.end()?s.sampler_poisoned:!sampler_current(c->second);
    }
    SamplerCell* sampler_slot(Set& s,std::uint32_t binding){
        const auto c=s.samplers.find(binding);if(c!=s.samplers.end())return &c->second;
        if(!sampler_cells_usage.has_room(sampler_cell_count,log_event)){s.sampler_poisoned=true;return nullptr;}
        auto inserted=s.samplers.emplace(binding,SamplerCell{});sampler_cells_usage.observed(++sampler_cell_count);return &inserted.first->second;
    }
    void sampler_direct(VkDescriptorSet h,std::uint32_t binding,std::uint32_t first,std::uint32_t count,VkDescriptorType type,
                        const VkDescriptorImageInfo* value,bool valid,bool repair=true,const DirectTarget* context=nullptr){
        const auto target=context?*context:direct_target(h,binding,first,count,type);if(!target.set)return;auto& s=*target.set;
        if(!valid||!target.binding){sampler_poison(s);return;}
        if(type!=VK_DESCRIPTOR_TYPE_SAMPLER)return;const auto* l=target.declaration;
        if(!l->sampler_bindings_complete||target.binding->descriptorCount!=1||l->immutable(binding))return;
        const bool damaged=!repair&&sampler_damaged(s,binding);const auto token=value?samplers.token(value->sampler):NativeSamplerToken{};
        auto* c=sampler_slot(s,binding);if(!c)return;*c={token,!damaged&&bool(token),damaged||!token};
    }
    void sampler_copy(const VkCopyDescriptorSet& c){
        const auto dst=sets.find(c.dstSet);if(dst==sets.end())return;auto& target=dst->second;const auto src=sets.find(c.srcSet);
        if(c.sType!=VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET||c.pNext||src==sets.end()||!set_valid(src->second)||!set_valid(target)){sampler_poison(target);return;}
        const auto* l=layout(src->second.layout);const auto d=l->find(c.srcBinding);
        if(!d||!span(src->second,c.srcBinding,c.srcArrayElement,c.descriptorCount,d->decl.descriptorType)||
           !span(target,c.dstBinding,c.dstArrayElement,c.descriptorCount,d->decl.descriptorType)||
           (c.srcSet==c.dstSet&&c.srcBinding==c.dstBinding&&c.srcArrayElement<c.dstArrayElement+c.descriptorCount&&c.dstArrayElement<c.srcArrayElement+c.descriptorCount)){
            sampler_poison(target);return;
        }
        if(d->decl.descriptorType!=VK_DESCRIPTOR_TYPE_SAMPLER)return;const auto* out_layout=layout(target.layout);
        if(!out_layout->sampler_bindings_complete||out_layout->declaration(c.dstBinding).descriptorCount!=1||out_layout->immutable(c.dstBinding))return;
        const auto retained=d->decl.descriptorCount==1?sampler_cell(src->second,c.srcBinding):SamplerCell{};
        const bool valid=sampler_current(retained)&&!sampler_damaged(target,c.dstBinding);auto* out=sampler_slot(target,c.dstBinding);
        if(out)*out={retained.identity,valid,!valid};
    }
    void sampler_template(VkDescriptorSet h,VkDescriptorUpdateTemplate update,const void* data){
        const auto s=sets.find(h);if(s==sets.end())return;const auto t=templates.find(update);
        if(t==templates.end()||!data||!layout(t->second.layout)||s->second.layout.handle!=t->second.layout.handle||
           s->second.layout.generation!=t->second.layout.generation){sampler_poison(s->second);return;}
        if(!layout(s->second.layout)->sampler_bindings_complete)return;
        for(const auto& e:t->second.entries){if(e.descriptorType!=VK_DESCRIPTOR_TYPE_SAMPLER||layout(s->second.layout)->declaration(e.dstBinding).descriptorCount!=1||layout(s->second.layout)->immutable(e.dstBinding))continue;
            VkDescriptorImageInfo value{};std::memcpy(&value,static_cast<const unsigned char*>(data)+e.offset,sizeof(value));
            sampler_direct(h,e.dstBinding,e.dstArrayElement,e.descriptorCount,e.descriptorType,&value,true,false);
        }
    }
    NativeSamplerDescriptor sampler_source(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const{
        if(!sampler_descriptors_available||!samplers.available())return {};const auto* s=current_set(state,index,false);if(!s)return {};
        for(std::uint32_t n=0;n<state.sets.size();++n)if(!current_set(state,n,false))return {};
        const auto* l=layout(s->layout);const auto d=l->find(binding);
        if(!d||d->decl.descriptorType!=VK_DESCRIPTOR_TYPE_SAMPLER||d->decl.descriptorCount!=1)return {};
        const auto c=sampler_cell(*s,binding);if(!sampler_current(c))return {};
        return {c.identity,state.sets[index],binding,s->generation,s->version,d->flags,l->immutable(binding)};
    }
    bool cell(VkDescriptorType type,const VkDescriptorBufferInfo& input,Cell& output)const{
        const auto it=buffers.find(input.buffer);if(it==buffers.end() || !buffer_type(type))return false;
        const auto& b=it->second;const auto usage=type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER?VK_BUFFER_USAGE_STORAGE_BUFFER_BIT:VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        if(!(b.usage&usage) || input.offset>=b.size)return false;
        const auto range=input.range==VK_WHOLE_SIZE?b.size-input.offset:input.range;
        if(!range || range>b.size-input.offset)return false;
        output={{input.buffer,input.offset,range},b.generation};return true;
    }
    bool span(const Set& set,std::uint32_t binding,std::uint32_t first,std::uint32_t count,VkDescriptorType type)const{
        return declared_span(layout(set.layout),binding,first,count,type)!=nullptr;
    }
    void direct(VkDescriptorSet handle,std::uint32_t binding,std::uint32_t first,std::uint32_t count,VkDescriptorType type,const VkDescriptorBufferInfo* values,bool valid,std::uint32_t operation=1,const DirectTarget* context=nullptr){
        const auto target=context?*context:direct_target(handle,binding,first,count,type);if(!target.set)return;auto& s=*target.set;
        if(!valid || !target.binding){reject(s,operation,binding,first,count,type,!valid?1:2);return;}
        // Opaque descriptors are restored through their original native sets.
        // Exact, nonspilling writes cannot modify any tracked buffer binding.
        if(!buffer_type(type)){bump(s);return;}
        if(!values){reject(s,operation,binding,first,count,type,3);return;}
        std::vector<Cell> incoming;incoming.reserve(count);
        for(std::uint32_t i=0;i<count;++i){Cell c;if(!cell(type,values[i],c)){
            // The exact declared span cannot alter neighboring bindings. The
            // target array remains unknown until a full known direct repair.
            s.rejected_update={operation,binding,first,count,static_cast<std::uint32_t>(type),buffers.find(values[i].buffer)==buffers.end()?4u:5u};
            auto& rejected=s.contents[binding];rejected.known=false;rejected.poisoned=true;bump(s);return;
        }incoming.push_back(c);}
        const auto total=target.binding->descriptorCount;auto& content=s.contents[binding];
        if(first==0 && count==total){content.cells=std::move(incoming);content.known=true;content.poisoned=false;}
        else if(content.known && content.cells.size()==total)std::copy(incoming.begin(),incoming.end(),content.cells.begin()+first);
        else{content.known=false;content.poisoned=true;s.rejected_update={operation,binding,first,count,static_cast<std::uint32_t>(type),6};}
        bump(s);
    }
    bool pipeline_valid(const Pipeline& p,bool require_supported=true)const{
        const auto* l=pipeline_layout(p.state.layout);return (!require_supported||p.state.supported) && l && l->generation==p.layout_generation;
    }
    NativeBoundState bound(const Bind& b,VkPipelineBindPoint bind_point,bool require_supported=true,bool with_offsets=false)const{
        if(!with_offsets&&!b.dynamic_offsets.empty())return {};
        const auto p=pipelines.find(b.pipeline);
        if(p==pipelines.end() || p->second.generation!=b.pipeline_generation || p->second.point!=bind_point || !pipeline_valid(p->second,require_supported) ||
           !b.complete || b.layout!=p->second.state.layout)return {};
        const auto* pl=pipeline_layout(b.layout);
        if(!pl || pl->generation!=b.layout_generation || b.count!=pl->count)return {};
        NativeBoundState result;result.pipeline=p->second.state;
        result.sets.resize(b.count);result.set_generations.resize(b.count);result.set_versions.resize(b.count);
        for(std::size_t i=0;i<b.count;++i){
            const auto s=sets.find(b.sets[i].first);
            if(s==sets.end() || s->second.generation!=b.sets[i].second || !set_valid(s->second) || s->second.layout.handle!=pl->layouts[i].handle ||
               s->second.layout.generation!=pl->layouts[i].generation)return {};
            result.sets[i]=s->first;
            result.set_generations[i]=s->second.generation;result.set_versions[i]=s->second.version;
        }
        result.dynamic_offsets=b.dynamic_offsets;
        result.valid=true;return result;
    }
    const Set* current_set(const NativeBoundState& state,std::uint32_t index,bool require_supported)const{
        if(!state.valid || (require_supported&&!state.pipeline.supported) || index>=state.sets.size())return nullptr;
        const auto p=pipelines.find(state.pipeline.pipeline);
        if(p==pipelines.end() || !pipeline_valid(p->second,require_supported) || p->second.state.layout!=state.pipeline.layout ||
           p->second.state.kind!=state.pipeline.kind || p->second.state.set_count!=state.pipeline.set_count ||
           p->second.state.generation!=state.pipeline.generation || p->second.state.supported!=state.pipeline.supported ||
           p->second.state.vertex_bytes!=state.pipeline.vertex_bytes || p->second.state.vertex_digest!=state.pipeline.vertex_digest ||
           p->second.state.mesh_bytes!=state.pipeline.mesh_bytes || p->second.state.mesh_digest!=state.pipeline.mesh_digest ||
           p->second.state.fragment_bytes!=state.pipeline.fragment_bytes || p->second.state.fragment_digest!=state.pipeline.fragment_digest ||
           p->second.state.graphics_stage_count!=state.pipeline.graphics_stage_count ||
           p->second.state.tess_control_bytes!=state.pipeline.tess_control_bytes || p->second.state.tess_control_digest!=state.pipeline.tess_control_digest ||
           p->second.state.tess_evaluation_bytes!=state.pipeline.tess_evaluation_bytes || p->second.state.tess_evaluation_digest!=state.pipeline.tess_evaluation_digest ||
           p->second.state.oit_compatible!=state.pipeline.oit_compatible || p->second.state.shadow_compatible!=state.pipeline.shadow_compatible || p->second.state.compute_bytes!=state.pipeline.compute_bytes ||
           p->second.state.compute_digest!=state.pipeline.compute_digest ||
           p->second.state.volume_producer.stage!=state.pipeline.volume_producer.stage ||
           p->second.state.volume_producer.populate_writes!=state.pipeline.volume_producer.populate_writes)return {};
        const auto* pl=pipeline_layout(state.pipeline.layout);if(!pl || state.sets.size()!=pl->count ||
            state.set_generations.size()!=state.sets.size() || state.set_versions.size()!=state.sets.size())return {};
        const auto set=sets.find(state.sets[index]);if(set==sets.end() || !set_valid(set->second) ||
            set->second.layout.handle!=pl->layouts[index].handle || set->second.layout.generation!=pl->layouts[index].generation ||
            set->second.generation!=state.set_generations[index] || set->second.version!=state.set_versions[index])return {};
        return &set->second;
    }
    NativeBufferBinding source(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding,bool require_supported=true,bool allow_dynamic=false)const{
        const auto* current=current_set(state,index,require_supported);if(!current)return {};const auto& s=*current;
        const auto set=sets.find(state.sets[index]);const auto content=s.contents.find(binding);
        if(content==s.contents.end() || !content->second.known || content->second.cells.empty())return {};
        const auto* l=layout(s.layout);const auto decl=l->find(binding);
        if(!decl || !buffer_type(decl->decl.descriptorType) || content->second.cells.size()!=decl->decl.descriptorCount)return {};
        if(!allow_dynamic&&decl->decl.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)return {};
        for(const auto& c:content->second.cells){const auto b=buffers.find(c.info.buffer);if(b==buffers.end() || b->second.generation!=c.generation)return {};}
        const auto& c=content->second.cells.front();const auto& b=buffers.at(c.info.buffer);
        return {c.info,b.size,b.usage,b.generation,s.generation,s.version,set->first,binding,decl->flags};
    }
    NativeStorageImageBinding storage_source(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const{
        const auto* s=current_set(state,index,false);if(!s||s->poisoned)return {};
        // A query requires the complete observed prefix to remain current;
        // the returned token itself certifies only its selected set/resource.
        for(std::uint32_t n=0;n<state.sets.size();++n)if(!current_set(state,n,false))return {};
        const auto* l=layout(s->layout);const auto d=l->find(binding);
        if(!d||d->decl.descriptorType!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE||d->decl.descriptorCount!=1)return {};
        const auto c=s->sampled.find(binding);if(c==s->sampled.end()||!storage_current(c->second))return {};
        return {c->second.info,c->second.view,state.sets[index],binding,s->generation,s->version,d->flags};
    }
    NativeSampledImageBinding sampled_source(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const{
        const auto* s=current_set(state,index,false);if(!s)return {};const auto* l=layout(s->layout);const auto d=l->find(binding);
        if(!d||d->decl.descriptorType!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE||d->decl.descriptorCount!=1)return {};
        const auto c=s->sampled.find(binding);if(c==s->sampled.end()||!sampled_current(c->second))return {};
        return {c->second.info,c->second.view,state.sets[index],binding,s->generation,s->version,d->flags};
    }
};

NativeState::NativeState():impl_(new(std::nothrow) Impl){}
NativeState::~NativeState()=default;
void NativeState::log_table_peaks()const noexcept{
    if(!impl_)return;
    try{std::lock_guard<std::mutex> lock(impl_->mutex);impl_->log_table_peaks();}catch(...){}
}
NativeSampledImageBinding::operator bool()const noexcept{
    return set&&set_generation&&set_version&&!info.sampler&&info.imageView&&info.imageView==view.view&&sampled_layout(info.imageLayout)&&
        view.image&&view.image_generation&&view.view_generation&&(view.usage&VK_IMAGE_USAGE_SAMPLED_BIT)&&view.samples==VK_SAMPLE_COUNT_1_BIT&&
        ((view.image_type==VK_IMAGE_TYPE_2D&&view.view_type==VK_IMAGE_VIEW_TYPE_2D&&view.extent.depth==1)||
         (view.image_type==VK_IMAGE_TYPE_3D&&view.view_type==VK_IMAGE_VIEW_TYPE_3D))&&view.extent.width&&view.extent.height&&view.extent.depth&&
        view.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&view.subresource.levelCount==1&&view.subresource.layerCount==1;
}
NativeStorageImageBinding::operator bool()const noexcept{
    return set&&set_generation&&set_version&&!info.sampler&&info.imageView&&info.imageView==view.view&&info.imageLayout==VK_IMAGE_LAYOUT_GENERAL&&
        view.image&&view.image_generation&&view.view_generation&&(view.usage&VK_IMAGE_USAGE_STORAGE_BIT)&&view.samples==VK_SAMPLE_COUNT_1_BIT&&
        ((view.image_type==VK_IMAGE_TYPE_2D&&view.view_type==VK_IMAGE_VIEW_TYPE_2D&&view.extent.depth==1)||
         (view.image_type==VK_IMAGE_TYPE_3D&&view.view_type==VK_IMAGE_VIEW_TYPE_3D))&&view.extent.width&&view.extent.height&&view.extent.depth&&
        view.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&view.subresource.levelCount==1&&view.subresource.layerCount==1;
}
NativeStorageImageBinding NativeState::observed_storage_image_binding(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const noexcept{
    return impl_?impl_->read<NativeStorageImageBinding>([&]{return impl_->storage_source(state,index,binding);}):NativeStorageImageBinding{};
}
bool NativeState::live(const NativeStorageImageBinding& ref)const noexcept{
    return impl_&&impl_->read<bool>([&]{if(!ref)return false;const auto s=impl_->sets.find(ref.set);
        if(s==impl_->sets.end()||!impl_->set_valid(s->second)||s->second.poisoned||s->second.generation!=ref.set_generation||s->second.version!=ref.set_version)return false;
        const auto* l=impl_->layout(s->second.layout);const auto d=l->find(ref.binding);
        if(!d||d->decl.descriptorType!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE||d->decl.descriptorCount!=1||d->flags!=ref.declaration_flags)return false;
        const auto c=s->second.sampled.find(ref.binding);return c!=s->second.sampled.end()&&impl_->storage_current(c->second)&&
            c->second.info.imageView==ref.info.imageView&&c->second.info.imageLayout==ref.info.imageLayout&&same_view(c->second.view,ref.view);});
}
NativeOitView NativeState::attachment_view(VkImageView h)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativeOitView>([&]{const auto v=impl_->attachment_views.find(h);if(v==impl_->attachment_views.end())return NativeOitView{};
        const auto image=impl_->images.find(v->second.info.image);if(image==impl_->images.end()||image->second.generation!=v->second.image_generation)return NativeOitView{};
        const auto& value=v->second;NativeOitView out;out.view=h;out.image=value.info.image;out.format=value.info.format;out.type=value.info.viewType;
        out.extent=image->second.info.extent;out.samples=image->second.info.samples;out.usage=value.usage;out.subresource=value.info.subresourceRange;
        out.image_generation=image->second.generation;out.view_generation=value.generation;out.current=true;return out;});
}
std::string NativeState::sampled_binding_diagnostic(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const noexcept{
    if(!impl_)return {};
    return impl_->read<std::string>([&]{std::ostringstream out;
        out<<"available="<<impl_->available.load()<<" usable="<<(impl_->available&&bool(impl_->sampled_source(state,index,binding)))
           <<" boundValid="<<state.valid<<" currentBound="<<(impl_->available&&bool(impl_->current_set(state,index,false)))<<" setIndex="<<index<<" binding="<<binding;
        const auto handle=index<state.sets.size()?state.sets[index]:VK_NULL_HANDLE;const auto set=impl_->sets.find(handle);
        out<<" set="<<handle<<" setExists="<<(set!=impl_->sets.end());if(set==impl_->sets.end())return out.str();
        const auto& value=set->second;const auto* layout=impl_->layout(value.layout);
        out<<" layoutKnown="<<bool(layout)<<" setPoisoned="<<value.poisoned<<" setGeneration="<<value.generation<<" setVersion="<<value.version;
        if(layout){const auto d=layout->find(binding);out<<" declared="<<bool(d);
            if(d)out<<" type="<<d->decl.descriptorType<<" declaredCount="<<d->decl.descriptorCount<<" declarationFlags="<<d->flags;}
        const auto descriptor=impl_->available?impl_->scene_source(state,index,binding):NativeSceneImageDescriptor{};
        out<<" sceneDescriptorProvenance="<<bool(descriptor);
        if(descriptor)out<<" sceneDescriptorImage="<<descriptor.image.image<<" sceneDescriptorImageGeneration="<<descriptor.image.image_generation
            <<" sceneDescriptorViewGeneration="<<descriptor.image.view_generation<<" sceneDescriptorRegistry="<<descriptor.image.registry_serial;
        const auto cell=value.sampled.find(binding);out<<" cellExists="<<(cell!=value.sampled.end());
        if(cell!=value.sampled.end()){const auto& c=cell->second;const auto current=impl_->sampled_view(c.info.imageView);
            out<<" rawObserved="<<c.raw_known<<" contentsKnown="<<c.known<<" currentCellKnown="<<impl_->sampled_current(c)<<" contentsPoisoned="<<c.poisoned
               <<" retainedImageView="<<c.info.imageView<<" retainedLayout="<<c.info.imageLayout
               <<" currentViewKnown="<<bool(current.view)
               <<" retainedImage="<<c.view.image<<" retainedImageGeneration="<<c.view.image_generation<<" retainedViewGeneration="<<c.view.view_generation;
            // Diagnostic join by current handle only. These facts deliberately
            // do not upgrade the retained descriptor's provenance or permit.
            const auto scene=impl_->available?impl_->scene_images.view(c.info.imageView):NativeSceneImageFacts{};
            out<<" sceneCurrentViewKnown="<<bool(scene);
            if(scene)out<<" sceneImage="<<scene.identity.image<<" sceneImageGeneration="<<scene.identity.image_generation
                <<" sceneViewGeneration="<<scene.identity.view_generation<<" sceneRegistry="<<scene.identity.registry_serial
                <<" sceneImageType="<<scene.image_type<<" sceneViewType="<<scene.view_type<<" sceneImageFormat="<<scene.image_format<<" sceneViewFormat="<<scene.format
                <<" sceneImageFlags="<<scene.image_flags<<" sceneImageUsage="<<scene.image_usage<<" sceneViewUsage="<<scene.view_usage
                <<" sceneExtent="<<scene.extent.width<<","<<scene.extent.height<<","<<scene.extent.depth
                <<" sceneBaseExtent="<<scene.image_extent.width<<","<<scene.image_extent.height<<","<<scene.image_extent.depth
                <<" sceneMips="<<scene.image_mips<<" sceneLayers="<<scene.image_layers
                <<" sceneRange="<<scene.range.aspectMask<<","<<scene.range.baseMipLevel<<","<<scene.range.levelCount<<","<<scene.range.baseArrayLayer<<","<<scene.range.layerCount
                <<" sceneSharing="<<scene.sharing_mode<<" sceneQueueCount="<<scene.queue_family_count;
            if(current.view){out<<" currentViewFormat="<<current.format<<" currentViewUsage="<<current.usage<<" currentImageFlags="<<current.image_flags
                <<" currentImageUsage="<<current.image_usage<<" currentImageFormatCount="<<current.image_format_count<<" currentImageFormats=";
                for(std::uint32_t n=0;n<current.image_format_count;++n){if(n)out<<",";out<<current.image_formats[n];}}}
        return out.str().substr(0,2048);
    },true);
}
NativeSampledImageView NativeState::sampled_view(VkImageView h)const noexcept{return impl_?impl_->read<NativeSampledImageView>([&]{return impl_->sampled_view(h);}):NativeSampledImageView{};}
NativeSceneImageFacts NativeState::scene_image_view(VkImageView h)const noexcept{
    return impl_?impl_->read<NativeSceneImageFacts>([&]{return impl_->scene_images.view(h);}):NativeSceneImageFacts{};
}
NativeSceneImageFacts NativeState::scene_image_view(const NativeSceneImageToken& token)const noexcept{
    return impl_?impl_->read<NativeSceneImageFacts>([&]{return impl_->scene_images.current(token)?impl_->scene_images.view(token.view):NativeSceneImageFacts{};}):NativeSceneImageFacts{};
}
NativeSceneImageDescriptor NativeState::observed_scene_image_descriptor(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const noexcept{
    return impl_?impl_->read<NativeSceneImageDescriptor>([&]{return impl_->scene_source(state,index,binding);}):NativeSceneImageDescriptor{};
}
bool NativeState::scene_image_descriptor_current(const NativeSceneImageDescriptor& ref)const noexcept{
    return impl_&&impl_->read<bool>([&]{if(!ref||!impl_->scene_descriptors_available)return false;const auto s=impl_->sets.find(ref.set);
        if(s==impl_->sets.end()||!impl_->set_valid(s->second)||s->second.generation!=ref.set_generation||s->second.version!=ref.set_version)return false;
        const auto* l=impl_->layout(s->second.layout);const auto d=l->find(ref.binding);
        if(!d||d->decl.descriptorCount!=1||d->decl.descriptorType!=ref.type||d->flags!=ref.declaration_flags)return false;
        const auto c=s->second.scene.find(ref.binding);if(c==s->second.scene.end()||!impl_->scene_current(c->second))return false;const auto& actual=c->second;
        return actual.type==ref.type&&actual.info.imageView==ref.info.imageView&&actual.info.imageLayout==ref.info.imageLayout&&
            actual.image.image==ref.image.image&&actual.image.view==ref.image.view&&actual.image.image_generation==ref.image.image_generation&&
            actual.image.view_generation==ref.image.view_generation&&actual.image.registry_serial==ref.image.registry_serial;
    });
}
bool NativeState::scene_image_metadata_current(const NativeSceneImageToken& token)const noexcept{
    return impl_&&impl_->read<bool>([&]{return impl_->scene_images.current(token);});
}
bool NativeState::scene_image_metadata_available()const noexcept{
    return impl_&&impl_->read<bool>([&]{return impl_->scene_images.available();});
}
NativeSampledImageBinding NativeState::observed_sampled_image_binding(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const noexcept{
    return impl_?impl_->read<NativeSampledImageBinding>([&]{return impl_->sampled_source(state,index,binding);}):NativeSampledImageBinding{};
}
bool NativeState::live(const NativeSampledImageBinding& ref)const noexcept{
    return impl_&&impl_->read<bool>([&]{if(!ref)return false;const auto s=impl_->sets.find(ref.set);
        if(s==impl_->sets.end()||!impl_->set_valid(s->second)||s->second.generation!=ref.set_generation||s->second.version!=ref.set_version)return false;
        const auto* l=impl_->layout(s->second.layout);const auto d=l->find(ref.binding);
        if(!d||d->decl.descriptorType!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE||d->decl.descriptorCount!=1||d->flags!=ref.declaration_flags)return false;
        const auto c=s->second.sampled.find(ref.binding);return c!=s->second.sampled.end()&&impl_->sampled_current(c->second)&&
            c->second.info.imageView==ref.info.imageView&&c->second.info.imageLayout==ref.info.imageLayout&&same_view(c->second.view,ref.view);});
}
void NativeState::sampler_created(VkSampler h,const VkSamplerCreateInfo& i)noexcept{if(impl_)impl_->write([&]{impl_->samplers.created(h,i);});}
void NativeState::sampler_destroyed(VkSampler h)noexcept{if(impl_)impl_->write([&]{impl_->samplers.destroyed(h);});}
NativeSamplerDescriptor NativeState::observed_sampler_descriptor(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const noexcept{
    return impl_?impl_->read<NativeSamplerDescriptor>([&]{return impl_->sampler_source(state,index,binding);}):NativeSamplerDescriptor{};
}
bool NativeState::sampler_descriptor_current(const NativeSamplerDescriptor& ref)const noexcept{
    return impl_&&impl_->read<bool>([&]{if(!ref||!impl_->sampler_descriptors_available||!impl_->samplers.available())return false;
        const auto s=impl_->sets.find(ref.set);if(s==impl_->sets.end()||!impl_->set_valid(s->second)||s->second.generation!=ref.set_generation||s->second.version!=ref.set_version)return false;
        const auto* l=impl_->layout(s->second.layout);const auto d=l->find(ref.binding);
        if(!d||d->decl.descriptorType!=VK_DESCRIPTOR_TYPE_SAMPLER||d->decl.descriptorCount!=1||d->flags!=ref.declaration_flags||
           (l->immutable(ref.binding))!=ref.immutable)return false;
        const auto c=impl_->sampler_cell(s->second,ref.binding);return impl_->sampler_current(c)&&same_native_sampler(c.identity,ref.identity);
    });
}
bool NativeState::sampler_metadata_available()const noexcept{return impl_&&impl_->read<bool>([&]{return impl_->samplers.available()&&impl_->sampler_descriptors_available;});}
void NativeState::buffer_created(VkBuffer h,const VkBufferCreateInfo& i)noexcept{
    if(impl_)impl_->write([&]{impl_->retire_buffer(h);if(h && i.sType==VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO && !i.pNext && !i.flags && i.size && i.usage)
        impl_->store(impl_->buffers,impl_->buffers_usage,h,Impl::Buffer{i.size,i.usage,impl_->generation()});});
}
void NativeState::buffer_destroyed(VkBuffer h)noexcept{if(impl_)impl_->write([&]{impl_->retire_buffer(h);});}
NativeBufferBinding NativeState::buffer(VkBuffer h)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativeBufferBinding>([&]{const auto it=impl_->buffers.find(h);if(it==impl_->buffers.end())return NativeBufferBinding{};
        const auto& b=it->second;return NativeBufferBinding{{h,0,b.size},b.size,b.usage,b.generation,0,0,VK_NULL_HANDLE,0};});
}
std::uint64_t NativeState::buffer_epoch()const noexcept {if(!impl_)return 0;return impl_->read<std::uint64_t>([&]{return impl_->buffers_epoch;});}
void NativeState::layout_created(VkDescriptorSetLayout h,const VkDescriptorSetLayoutCreateInfo& i)noexcept{
    if(impl_)impl_->write([&]{impl_->sampler_forget_layout(h);impl_->layouts.erase(h);
        if(!h || i.sType!=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO || i.flags || i.bindingCount>binding_cap || (i.bindingCount && !i.pBindings))return;
        const VkDescriptorBindingFlags* flags=nullptr;
        if(i.pNext){const auto& f=*static_cast<const VkDescriptorSetLayoutBindingFlagsCreateInfo*>(i.pNext);
            if(f.sType!=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO || f.pNext || f.bindingCount!=i.bindingCount || (f.bindingCount && !f.pBindingFlags))return;
            for(std::uint32_t j=0;j<f.bindingCount;++j)if(f.pBindingFlags[j]&~VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT)return;
            flags=f.pBindingFlags;}
        Impl::Layout l;l.generation=impl_->generation();std::size_t total=0,buffers=0;
        l.bindings.reserve(i.bindingCount);
        for(std::uint32_t j=0;j<i.bindingCount;++j){auto b=i.pBindings[j];
            if(!descriptor_type(b.descriptorType) || !b.descriptorCount || b.descriptorCount>opaque_cap-total ||
               (buffer_type(b.descriptorType) && b.descriptorCount>cap-buffers) || !b.stageFlags)return;
            total+=b.descriptorCount;if(buffer_type(b.descriptorType))buffers+=b.descriptorCount;
            if(dynamic_buffer_type(b.descriptorType))l.dynamic_count+=b.descriptorCount;
            b.pImmutableSamplers=nullptr;
            l.bindings.push_back({b,flags?flags[j]:0});}
        if(!l.index_bindings())return;
        if(!impl_->layouts_usage.has_room(impl_->layouts.size(),log_event))return;
        auto& recorded=impl_->layouts.emplace(h,std::move(l)).first->second;
        impl_->layouts_usage.observed(impl_->layouts.size());
        impl_->sampler_observe([&]{impl_->sampler_layout(recorded,i);});});
}
void NativeState::layout_destroyed(VkDescriptorSetLayout h)noexcept{if(impl_)impl_->write([&]{impl_->sampler_forget_layout(h);impl_->layouts.erase(h);});}
void NativeState::pipeline_layout_created(VkPipelineLayout h,const VkPipelineLayoutCreateInfo& i)noexcept{
    if(impl_)impl_->write([&]{impl_->pipeline_layouts.erase(h);
        if(!h || !simple(i,VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO) || i.setLayoutCount>32 || (i.setLayoutCount && !i.pSetLayouts) ||
           i.pushConstantRangeCount>32 || (i.pushConstantRangeCount && !i.pPushConstantRanges))return;
        for(std::uint32_t j=0;j<i.pushConstantRangeCount;++j){const auto& r=i.pPushConstantRanges[j];
            if(!r.stageFlags || !r.size || r.offset%4 || r.size%4 || r.offset>4096 || r.size>4096-r.offset)return;}
        Impl::PipelineLayout l;l.generation=impl_->generation();
        l.compute_word_root=i.pushConstantRangeCount==1&&i.pPushConstantRanges[0].stageFlags==VK_SHADER_STAGE_COMPUTE_BIT&&
            i.pPushConstantRanges[0].offset==0&&i.pPushConstantRanges[0].size==4;
        for(std::uint32_t j=0;j<i.setLayoutCount;++j){const auto it=impl_->layouts.find(i.pSetLayouts[j]);if(it==impl_->layouts.end())return;l.layouts[l.count++]={it->first,it->second.generation};l.dynamic_count+=it->second.dynamic_count;}
        impl_->store(impl_->pipeline_layouts,impl_->pipeline_layouts_usage,h,std::move(l));});
}
void NativeState::pipeline_layout_destroyed(VkPipelineLayout h)noexcept{if(impl_)impl_->write([&]{impl_->pipeline_layouts.erase(h);});}
void NativeState::sets_allocated(const VkDescriptorSetAllocateInfo& i,const VkDescriptorSet* handles)noexcept{
    if(impl_)impl_->write([&]{if(i.descriptorSetCount && !handles){impl_->available=false;return;}
        for(std::uint32_t j=0;j<i.descriptorSetCount;++j){
            const auto handle=handles[j];
            if(!handle || i.sType!=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO || i.pNext || !i.descriptorPool || !i.pSetLayouts){
                impl_->erase_set(handle);continue;
            }
            const auto l=impl_->layouts.find(i.pSetLayouts[j]);
            if(l==impl_->layouts.end()){impl_->erase_set(handle);continue;}
            impl_->allocate_set(handle,i.descriptorPool,{l->first,l->second.generation});
        }
    });
}
void NativeState::sets_freed(std::uint32_t count,const VkDescriptorSet* handles)noexcept{
    if(impl_)impl_->write([&]{if(count && !handles){impl_->available=false;return;}
        for(std::uint32_t i=0;i<count;++i)impl_->erase_set(handles[i]);});
}
void NativeState::pool_reset(VkDescriptorPool h)noexcept{
    if(impl_)impl_->write([&]{
        const auto pool=impl_->pool_sets.find(h);
        if(pool==impl_->pool_sets.end())return;
        for(const auto handle:pool->second){
            const auto set=impl_->sets.find(handle);
            if(set==impl_->sets.end())continue;
            impl_->scene_forget(set->second);
            impl_->sets.erase(set);
        }
        impl_->pool_sets.erase(pool);
    });
}
void NativeState::descriptors_written(std::uint32_t count,const VkWriteDescriptorSet* writes)noexcept{
    if(impl_)impl_->write([&]{if(count && !writes){impl_->poison_all();return;}
        for(std::uint32_t i=0;i<count;++i){const auto& w=writes[i];bool valid=w.sType==VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET && !w.pNext;
            if(buffer_type(w.descriptorType))valid=valid && !w.pImageInfo && !w.pTexelBufferView;
            else if(w.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || w.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)valid=valid && w.pTexelBufferView;
            else if(w.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)valid=valid && w.pBufferInfo;
            else valid=valid && w.pImageInfo;
            const auto target=impl_->direct_target(w.dstSet,w.dstBinding,w.dstArrayElement,w.descriptorCount,w.descriptorType);
            impl_->sampler_observe([&]{impl_->sampler_direct(w.dstSet,w.dstBinding,w.dstArrayElement,w.descriptorCount,w.descriptorType,w.pImageInfo,valid,true,&target);});
            impl_->scene_observe([&]{impl_->scene_direct(w.dstSet,w.dstBinding,w.dstArrayElement,w.descriptorCount,w.descriptorType,w.pImageInfo,valid,true,&target);});
            if(w.descriptorType==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE||w.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)impl_->sampled_direct(w.dstSet,w.dstBinding,w.dstArrayElement,w.descriptorCount,w.pImageInfo,valid,1,w.descriptorType,&target);
            else impl_->direct(w.dstSet,w.dstBinding,w.dstArrayElement,w.descriptorCount,w.descriptorType,w.pBufferInfo,valid,1,&target);}});
}
void NativeState::descriptors_copied(std::uint32_t count,const VkCopyDescriptorSet* copies)noexcept{
    if(impl_)impl_->write([&]{if(count && !copies){impl_->poison_all();return;}
        for(std::uint32_t i=0;i<count;++i){const auto& c=copies[i];impl_->sampler_observe([&]{impl_->sampler_copy(c);});impl_->scene_observe([&]{impl_->scene_copy(c);});const auto dst=impl_->sets.find(c.dstSet);if(dst==impl_->sets.end())continue;
            const auto src=impl_->sets.find(c.srcSet);auto& target=dst->second;
            if(c.sType!=VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET || c.pNext || src==impl_->sets.end() || !impl_->set_valid(src->second) || !impl_->set_valid(target)){impl_->reject(target,2,c.dstBinding,c.dstArrayElement,c.descriptorCount,UINT32_MAX,7);continue;}
            const auto* l=impl_->layout(src->second.layout);const auto decl=l->find(c.srcBinding);
            if(!decl || !impl_->span(src->second,c.srcBinding,c.srcArrayElement,c.descriptorCount,decl->decl.descriptorType) ||
               !impl_->span(target,c.dstBinding,c.dstArrayElement,c.descriptorCount,decl->decl.descriptorType)){impl_->reject(target,2,c.dstBinding,c.dstArrayElement,c.descriptorCount,UINT32_MAX,7);continue;}
            if(c.srcSet==c.dstSet && c.srcBinding==c.dstBinding &&
               c.srcArrayElement<c.dstArrayElement+c.descriptorCount && c.dstArrayElement<c.srcArrayElement+c.descriptorCount){impl_->reject(target,2,c.dstBinding,c.dstArrayElement,c.descriptorCount,UINT32_MAX,7);continue;}
            if(decl->decl.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){
                const auto cell=src->second.sampled.find(c.srcBinding);const auto previous=target.sampled.find(c.dstBinding);
                const bool poisoned=previous!=target.sampled.end()&&previous->second.storage_poisoned;
                if(decl->decl.descriptorCount!=1)target.sampled.erase(c.dstBinding);
                else if(cell!=src->second.sampled.end()&&cell->second.raw_known&&!cell->second.poisoned){auto raw=cell->second;raw.known=false;
                    raw.storage_known=!target.poisoned&&!src->second.poisoned&&!poisoned&&impl_->storage_current(cell->second);raw.storage_poisoned=!raw.storage_known;target.sampled[c.dstBinding]=raw;}
                else{auto& raw=target.sampled[c.dstBinding];raw.raw_known=false;raw.known=false;raw.poisoned=true;raw.storage_known=false;raw.storage_poisoned=true;}
                impl_->bump(target);continue;
            }
            if(decl->decl.descriptorType==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE){
                const auto cell=src->second.sampled.find(c.srcBinding);const auto old=target.sampled.find(c.dstBinding);
                if(decl->decl.descriptorCount!=1){target.sampled.erase(c.dstBinding);impl_->bump(target);continue;}
                if(cell==src->second.sampled.end()||!impl_->sampled_current(cell->second)||(old==target.sampled.end()&&target.poisoned)||
                   (old!=target.sampled.end()&&old->second.poisoned)){impl_->reject(target,2,c.dstBinding,c.dstArrayElement,c.descriptorCount,UINT32_MAX,7);continue;}
                const auto retained=cell->second;target.sampled[c.dstBinding]=retained;impl_->bump(target);continue;
            }
            if(!buffer_type(decl->decl.descriptorType)){impl_->bump(target);continue;}
            const auto source=src->second.contents.find(c.srcBinding);
            if(source==src->second.contents.end() || !source->second.known || source->second.cells.size()!=decl->decl.descriptorCount){impl_->reject(target,2,c.dstBinding,c.dstArrayElement,c.descriptorCount,UINT32_MAX,7);continue;}
            std::vector<Impl::Cell> cells(source->second.cells.begin()+c.srcArrayElement,source->second.cells.begin()+c.srcArrayElement+c.descriptorCount);
            bool valid=true;for(const auto& cell:cells){const auto b=impl_->buffers.find(cell.info.buffer);if(b==impl_->buffers.end() || b->second.generation!=cell.generation)valid=false;}
            if(!valid){impl_->reject(target,2,c.dstBinding,c.dstArrayElement,c.descriptorCount,UINT32_MAX,7);continue;}
            const auto total=impl_->layout(target.layout)->declaration(c.dstBinding).descriptorCount;const auto old=target.contents.find(c.dstBinding);
            if((old==target.contents.end() && target.poisoned) || (old!=target.contents.end() && old->second.poisoned)){impl_->reject(target,2,c.dstBinding,c.dstArrayElement,c.descriptorCount,UINT32_MAX,7);continue;}
            auto& out=target.contents[c.dstBinding];
            if(c.dstArrayElement==0 && c.descriptorCount==total){out.cells=std::move(cells);out.known=true;}
            else if(out.known && out.cells.size()==total)std::copy(cells.begin(),cells.end(),out.cells.begin()+c.dstArrayElement);
            else{out.known=false;out.poisoned=true;target.rejected_update={2,c.dstBinding,c.dstArrayElement,c.descriptorCount,static_cast<std::uint32_t>(decl->decl.descriptorType),6};}
            impl_->bump(target);}});
}
void NativeState::template_created(VkDescriptorUpdateTemplate h,const VkDescriptorUpdateTemplateCreateInfo& i)noexcept{
    if(impl_)impl_->write([&]{impl_->templates.erase(h);
        if(!h || !simple(i,VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO) || i.templateType!=VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET ||
           i.descriptorUpdateEntryCount>binding_cap || (i.descriptorUpdateEntryCount && !i.pDescriptorUpdateEntries))return;
        const auto l=impl_->layouts.find(i.descriptorSetLayout);if(l==impl_->layouts.end())return;
        Impl::Template t;t.layout={l->first,l->second.generation};std::size_t total=0,buffers=0;
        for(std::uint32_t j=0;j<i.descriptorUpdateEntryCount;++j){const auto e=i.pDescriptorUpdateEntries[j];const auto b=l->second.find(e.dstBinding);
            const auto bytes=descriptor_size(e.descriptorType);
            if(!descriptor_type(e.descriptorType) || !b || b->decl.descriptorType!=e.descriptorType || !e.descriptorCount ||
               e.descriptorCount>opaque_cap-total || (buffer_type(e.descriptorType) && e.descriptorCount>cap-buffers) ||
               e.dstArrayElement>b->decl.descriptorCount || e.descriptorCount>b->decl.descriptorCount-e.dstArrayElement ||
               e.offset>template_cap-bytes || (e.descriptorCount>1 && e.stride>(template_cap-bytes-e.offset)/(e.descriptorCount-1)))return;
            total+=e.descriptorCount;if(buffer_type(e.descriptorType))buffers+=e.descriptorCount;t.entries.push_back(e);}
        impl_->store(impl_->templates,impl_->templates_usage,h,std::move(t));});
}
void NativeState::template_destroyed(VkDescriptorUpdateTemplate h)noexcept{if(impl_)impl_->write([&]{impl_->templates.erase(h);});}
void NativeState::template_written(VkDescriptorSet h,VkDescriptorUpdateTemplate update,const void* data)noexcept{
    if(impl_)impl_->write([&]{impl_->sampler_observe([&]{impl_->sampler_template(h,update,data);});impl_->scene_observe([&]{impl_->scene_template(h,update,data);});const auto s=impl_->sets.find(h);if(s==impl_->sets.end())return;const auto t=impl_->templates.find(update);
        if(t==impl_->templates.end() || !data || !impl_->layout(t->second.layout) || s->second.layout.handle!=t->second.layout.handle ||
           s->second.layout.generation!=t->second.layout.generation){impl_->reject(s->second,3,0,0,0,UINT32_MAX,8);return;}
        // Templates and copies cannot repair unknown provenance. Only a full
        // known direct write of the selected binding clears its poison state.
        for(const auto& e:t->second.entries){if(e.descriptorType==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE){const auto old=s->second.sampled.find(e.dstBinding);
                if((old==s->second.sampled.end()&&s->second.poisoned)||(old!=s->second.sampled.end()&&old->second.poisoned)){impl_->reject(s->second,3,0,0,0,UINT32_MAX,8);return;}}
            if(!buffer_type(e.descriptorType))continue;
            const auto old=s->second.contents.find(e.dstBinding);
            if((old==s->second.contents.end() && s->second.poisoned) || (old!=s->second.contents.end() && old->second.poisoned)){impl_->reject(s->second,3,0,0,0,UINT32_MAX,8);return;}}
        for(const auto& e:t->second.entries){if(e.descriptorType==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE||e.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){
                if(impl_->layout(s->second.layout)->declaration(e.dstBinding).descriptorCount!=1){impl_->bump(s->second);continue;}
                VkDescriptorImageInfo value{};std::memcpy(&value,static_cast<const unsigned char*>(data)+e.offset,sizeof(value));
                impl_->sampled_direct(h,e.dstBinding,e.dstArrayElement,e.descriptorCount,&value,true,3,e.descriptorType);continue;}
            if(!buffer_type(e.descriptorType)){impl_->bump(s->second);continue;}std::vector<VkDescriptorBufferInfo> values(e.descriptorCount);
            for(std::uint32_t j=0;j<e.descriptorCount;++j)std::memcpy(&values[j],static_cast<const unsigned char*>(data)+e.offset+j*e.stride,sizeof(VkDescriptorBufferInfo));
            impl_->direct(h,e.dstBinding,e.dstArrayElement,e.descriptorCount,e.descriptorType,values.data(),true,3);}});
}
void NativeState::shader_created(VkShaderModule h,const VkShaderModuleCreateInfo& i)noexcept{
    bool structural=false;
    if(impl_)impl_->write([&]{impl_->shaders.erase(h);if(!h || !simple(i,VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) || !i.pCode || i.codeSize<20 ||
        i.codeSize%4 || i.codeSize>16*1024*1024 || i.pCode[0]!=0x07230203)return;
        const auto fingerprint=detail::sha256(i.pCode,i.codeSize);
        const auto kind=classify(i.codeSize,fingerprint);
        const auto bytes=static_cast<std::uint32_t>(i.codeSize);
        auto producer=native_volume_producer(bytes,fingerprint);
        if(producer.stage==NativeVolumeProducer::unsupported){
            producer=native_volume_producer_spirv(i.pCode,i.codeSize/sizeof(std::uint32_t));
            structural=producer.stage==NativeVolumeProducer::populate;
        }
        impl_->store(impl_->shaders,impl_->shaders_usage,h,Impl::Shader{kind,bytes,fingerprint,producer});});
    static std::atomic_flag reported=ATOMIC_FLAG_INIT;
    if(structural&&!reported.test_and_set(std::memory_order_relaxed))
        log_event_lazy([&]{return "native-volume.populate-structural bytes="+std::to_string(i.codeSize);});
}
void NativeState::shader_destroyed(VkShaderModule h)noexcept{if(impl_)impl_->write([&]{impl_->shaders.erase(h);});}
#ifdef EVRM_DEV_HELPER
bool NativeState::dev_shader_fingerprint(VkShaderModule module,std::array<std::uint8_t,32>& digest)const noexcept {
    digest={};if(!impl_)return false;
    try{std::unique_lock<std::mutex> lock(impl_->mutex,std::try_to_lock);if(!lock.owns_lock()||!impl_->available)return false;
        const auto found=impl_->shaders.find(module);if(found==impl_->shaders.end())return false;digest=found->second.digest;return true;
    }catch(...){return false;}
}
#endif
void NativeState::graphics_pipelines_created(std::uint32_t count,const VkGraphicsPipelineCreateInfo* infos,const VkPipeline* handles)noexcept{
    if(impl_)impl_->write([&]{if(count && (!infos || !handles)){impl_->available=false;return;}
        for(std::uint32_t i=0;i<count;++i){const auto h=handles[i];impl_->pipelines.erase(h);impl_->raster_declarations.erase(h);if(!h)continue;const auto& p=infos[i];const auto* l=impl_->pipeline_layout(p.layout);
            impl_->store(impl_->raster_declarations,impl_->raster_declarations_usage,h,inherited_raster_declaration(p));
            const VkPipelineShaderStageCreateInfo* vertex=nullptr;const VkPipelineShaderStageCreateInfo* fragment=nullptr;
            const VkPipelineShaderStageCreateInfo* control=nullptr;const VkPipelineShaderStageCreateInfo* evaluation=nullptr;const VkPipelineShaderStageCreateInfo* mesh=nullptr;
            bool unique=true;
            if(p.pStages&&p.stageCount<=32)for(std::uint32_t j=0;j<p.stageCount;++j){
                const auto& s=p.pStages[j];const VkPipelineShaderStageCreateInfo** slot=nullptr;
                switch(s.stage){
                    case VK_SHADER_STAGE_VERTEX_BIT:slot=&vertex;break;
                    case VK_SHADER_STAGE_FRAGMENT_BIT:slot=&fragment;break;
                    case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:slot=&control;break;
                    case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT:slot=&evaluation;break;
                    case VK_SHADER_STAGE_MESH_BIT_EXT:slot=&mesh;break;
                    default:unique=false;break;
                }
                if(slot){if(*slot)unique=false;*slot=&s;}
            }
            if(vertex){const auto known=impl_->shaders.find(vertex->module);if(known!=impl_->shaders.end()&&(known->second.kind==NativePipelineKind::visibility||known->second.kind==NativePipelineKind::gbuffer)){
                try{impl_->native_pipeline_observations[known->second.kind==NativePipelineKind::visibility?0:1]=pipeline_observation(h,p,known->second.kind,l!=nullptr,vertex,fragment);}catch(...){}
            }}
            bool shadow_only=false;
            if(p.stageCount==1&&vertex&&!fragment&&!mesh){const auto known=impl_->shaders.find(vertex->module);
                shadow_only=known!=impl_->shaders.end()&&known->second.bytes==26108&&
                    digest(known->second.digest,"5e4566c7e6d902e968d363df2bf55cfca2c030dc0de8791a917c639c7c8c5399");}
            if(!l || p.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO || (p.stageCount!=2&&p.stageCount!=4&&!shadow_only) || !p.pStages || !unique)continue;
            const auto* front=vertex?vertex:mesh;
            if(!front || (vertex&&mesh) || (!fragment&&!shadow_only) || !stage(*front,mesh?VK_SHADER_STAGE_MESH_BIT_EXT:VK_SHADER_STAGE_VERTEX_BIT,mesh?"ms_main":"vs_main") ||
               (fragment&&(!stage(*fragment,VK_SHADER_STAGE_FRAGMENT_BIT,"fs_main")||impl_->shaders.find(fragment->module)==impl_->shaders.end())) ||
               impl_->shaders.find(front->module)==impl_->shaders.end())continue;
            if(mesh&&(p.stageCount!=2||control||evaluation))continue;
            if(p.stageCount==4 && (!control || !evaluation || !stage(*control,VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,"tcs_main") ||
               !stage(*evaluation,VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,"tes_main") ||
               impl_->shaders.find(control->module)==impl_->shaders.end() || impl_->shaders.find(evaluation->module)==impl_->shaders.end()))continue;
            const auto& vertex_info=impl_->shaders.at(front->module);
            // Complete four-stage identities are observational only, even with a pinned body VS.
            const auto kind=p.stageCount==2&&!mesh?vertex_info.kind:NativePipelineKind::other;
            Impl::Pipeline out;out.state={h,p.layout,kind,graphics_contract(p,kind),static_cast<std::uint32_t>(l->count)};
            out.point=VK_PIPELINE_BIND_POINT_GRAPHICS;out.layout_generation=l->generation;out.generation=impl_->generation();
            out.state.generation=out.generation;
            if(mesh){out.state.mesh_bytes=vertex_info.bytes;out.state.mesh_digest=vertex_info.digest;}
            else{out.state.vertex_bytes=vertex_info.bytes;out.state.vertex_digest=vertex_info.digest;}
            if(fragment){const auto& fragment_info=impl_->shaders.at(fragment->module);
                out.state.fragment_bytes=fragment_info.bytes;out.state.fragment_digest=fragment_info.digest;}
            out.state.graphics_stage_count=p.stageCount;out.state.oit_compatible=native_oit_pipeline_contract(p);
            out.state.shadow_compatible=shadow_only&&shadow_contract(p);
            out.raster_dynamic=raster_dynamic(p);
            if(control){const auto& s=impl_->shaders.at(control->module);out.state.tess_control_bytes=s.bytes;out.state.tess_control_digest=s.digest;}
            if(evaluation){const auto& s=impl_->shaders.at(evaluation->module);out.state.tess_evaluation_bytes=s.bytes;out.state.tess_evaluation_digest=s.digest;}
            impl_->store(impl_->pipelines,impl_->pipelines_usage,h,out);}});
}
void NativeState::compute_pipelines_created(std::uint32_t count,const VkComputePipelineCreateInfo* infos,const VkPipeline* handles)noexcept{
    if(impl_)impl_->write([&]{if(count && (!infos || !handles)){impl_->available=false;return;}
        for(std::uint32_t i=0;i<count;++i){const auto h=handles[i];impl_->pipelines.erase(h);impl_->raster_declarations.erase(h);if(!h)continue;const auto& p=infos[i];const auto* l=impl_->pipeline_layout(p.layout);
            if(!l || !simple(p,VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO) || p.basePipelineHandle || !stage(p.stage,VK_SHADER_STAGE_COMPUTE_BIT))continue;
            const auto s=impl_->shaders.find(p.stage.module);if(s==impl_->shaders.end())continue;
            const auto kind=s->second.kind==NativePipelineKind::lighting?NativePipelineKind::lighting:NativePipelineKind::other;
            if(kind==NativePipelineKind::lighting && !stage(p.stage,VK_SHADER_STAGE_COMPUTE_BIT,"cs_main"))continue;
            Impl::Pipeline out;out.state={h,p.layout,kind,true,static_cast<std::uint32_t>(l->count)};
            out.point=VK_PIPELINE_BIND_POINT_COMPUTE;out.layout_generation=l->generation;out.generation=impl_->generation();
            out.state.generation=out.generation;out.state.compute_bytes=s->second.bytes;out.state.compute_digest=s->second.digest;
            if(stage(p.stage,VK_SHADER_STAGE_COMPUTE_BIT,"cs_main"))out.state.volume_producer=s->second.volume_producer;
            impl_->store(impl_->pipelines,impl_->pipelines_usage,h,out);}});
}
void NativeState::pipeline_destroyed(VkPipeline h)noexcept{if(impl_)impl_->write([&]{impl_->pipelines.erase(h);impl_->raster_declarations.erase(h);});}
void NativeState::image_created(VkImage h,const VkImageCreateInfo& i)noexcept{
    if(impl_)impl_->write([&]{impl_->views_changing();impl_->scene_images.image_created(h,i);impl_->cube_upload.image_destroyed(h);if(i.flags&VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT){impl_->cube_upload.image_created(impl_->scene_images.image(h));if(impl_->cube_upload.tracks(h))Impl::mark(impl_->cube_bits,h);}impl_->sampled_image(h,i);impl_->images.erase(h);if(!(i.usage&(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)))return;
        if(!h || i.sType!=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO || (i.flags&~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) || i.imageType!=VK_IMAGE_TYPE_2D ||
        !i.extent.width || !i.extent.height || i.extent.depth!=1 || i.extent.width>32768 || i.extent.height>32768 || !i.mipLevels || !i.arrayLayers ||
        i.samples!=VK_SAMPLE_COUNT_1_BIT || !i.usage)return;
        Impl::Image image;image.info=i;image.generation=impl_->generation();image.info.pNext=nullptr;image.info.pQueueFamilyIndices=nullptr;image.info.queueFamilyIndexCount=0;
        if(i.pNext){const auto& list=*static_cast<const VkImageFormatListCreateInfo*>(i.pNext);
            if(list.sType!=VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO || list.pNext || list.viewFormatCount>16 || (list.viewFormatCount && !list.pViewFormats))return;
            if(list.viewFormatCount)image.view_formats.assign(list.pViewFormats,list.pViewFormats+list.viewFormatCount);}
        impl_->store(impl_->images,impl_->images_usage,h,std::move(image));});
}
void NativeState::image_destroyed(VkImage h)noexcept{if(impl_)impl_->write([&]{impl_->views_changing();if(impl_->maybe_cube(h)){impl_->cube_upload.image_destroyed(h);impl_->rebuild_cube_filters();}impl_->scene_images.image_destroyed(h);impl_->images.erase(h);for(auto& m:impl_->sampled_images)m.erase(h);});}
void NativeState::view_created(VkImageView h,const VkImageViewCreateInfo& i)noexcept{
    if(impl_)impl_->write([&]{impl_->views_changing();impl_->scene_images.view_created(h,i);impl_->sampled_view(h,i);impl_->views.erase(h);impl_->attachment_views.erase(h);const auto image=impl_->images.find(i.image);
        if(!h || i.sType!=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO || i.flags || image==impl_->images.end() || i.viewType!=VK_IMAGE_VIEW_TYPE_2D ||
           i.subresourceRange.baseMipLevel || i.subresourceRange.levelCount!=1 ||
           i.subresourceRange.baseArrayLayer>=image->second.info.arrayLayers || i.subresourceRange.layerCount!=1 || i.components.r!=VK_COMPONENT_SWIZZLE_IDENTITY ||
           i.components.g!=VK_COMPONENT_SWIZZLE_IDENTITY || i.components.b!=VK_COMPONENT_SWIZZLE_IDENTITY || i.components.a!=VK_COMPONENT_SWIZZLE_IDENTITY)return;
        const auto base=image->second.info.format;
        const bool srgb_pair=(base==VK_FORMAT_R8G8B8A8_UNORM && i.format==VK_FORMAT_R8G8B8A8_SRGB) || (base==VK_FORMAT_R8G8B8A8_SRGB && i.format==VK_FORMAT_R8G8B8A8_UNORM);
        if(i.format!=base && (!(image->second.info.flags&VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) || !srgb_pair))return;
        const auto& formats=image->second.view_formats;if(!formats.empty() && std::find(formats.begin(),formats.end(),i.format)==formats.end())return;
        auto usage=image->second.info.usage;
        if(i.pNext){const auto& narrowed=*static_cast<const VkImageViewUsageCreateInfo*>(i.pNext);
            if(narrowed.sType!=VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO || narrowed.pNext || !narrowed.usage || (narrowed.usage&~usage))return;
            usage=narrowed.usage;}
        const auto aspect=static_cast<VkImageAspectFlags>(i.format==VK_FORMAT_D32_SFLOAT?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT);
        if(i.subresourceRange.aspectMask!=aspect)return;
        auto copy=i;copy.pNext=nullptr;const Impl::View observed{copy,image->second.generation,usage,impl_->generation()};
        impl_->store(impl_->attachment_views,impl_->attachment_views_usage,h,observed);
        // Additional array layers are observational shadow attachments only.
        // Keep the strict visible-pass registry's layer-zero contract intact.
        if(i.subresourceRange.baseArrayLayer)return;
        impl_->store(impl_->views,impl_->views_usage,h,observed);});
}
void NativeState::view_destroyed(VkImageView h)noexcept{if(impl_)impl_->write([&]{impl_->views_changing();impl_->scene_images.view_destroyed(h);impl_->views.erase(h);impl_->attachment_views.erase(h);for(auto& m:impl_->sampled_views)m.erase(h);});}
void NativeState::command_begin(VkCommandBuffer h)noexcept{if(impl_)impl_->write([&]{if(impl_->maybe_cube_command(h)){impl_->cube_upload.command_reset(h);impl_->rebuild_cube_filters();}if(!h)return;
        // Beginning a new recording discards all facts about the previous one.
        impl_->store(impl_->commands,impl_->commands_usage,h,Impl::Command{});});}
void NativeState::cube_copy(VkCommandBuffer c,VkImage h,VkImageLayout layout,std::uint32_t count,const VkBufferImageCopy* copies)noexcept{
    if(impl_&&impl_->maybe_cube(h))impl_->write([&]{impl_->cube_upload.copy(c,h,layout,count,copies);Impl::mark(impl_->cube_command_bits,c);});
}
void NativeState::cube_copy2(VkCommandBuffer c,const VkCopyBufferToImageInfo2* info)noexcept{
    if(!impl_||!info||!impl_->maybe_cube(info->dstImage))return;
    if(info->pNext||!info->regionCount||info->regionCount>96||!info->pRegions){cube_unobserved_write(info->dstImage);return;}
    std::array<VkBufferImageCopy,96> copies{};
    for(std::uint32_t n=0;n<info->regionCount;++n){const auto& r=info->pRegions[n];if(r.pNext){cube_unobserved_write(info->dstImage);return;}
        copies[n]={r.bufferOffset,r.bufferRowLength,r.bufferImageHeight,r.imageSubresource,r.imageOffset,r.imageExtent};}
    cube_copy(c,info->dstImage,info->dstImageLayout,info->regionCount,copies.data());
}
void NativeState::cube_unobserved_write(VkImage h)noexcept{if(impl_&&impl_->maybe_cube(h))impl_->write([&]{impl_->cube_upload.unobserved_write(h);});}
void NativeState::cube_barriers(VkCommandBuffer c,VkPipelineStageFlags src,VkPipelineStageFlags dst,VkDependencyFlags flags,std::uint32_t count,const VkImageMemoryBarrier* barriers)noexcept{
    if(!impl_)return;if(count>512||(count&&!barriers)){impl_->write([&]{impl_->cube_upload.unknown();});return;}bool relevant=false;for(std::uint32_t n=0;n<count&&!relevant;++n)relevant=impl_->maybe_cube(barriers[n].image);
    if(relevant)impl_->write([&]{impl_->cube_upload.legacy(c,src,dst,flags,count,barriers);Impl::mark(impl_->cube_command_bits,c);});
}
void NativeState::cube_barriers2(VkCommandBuffer c,const VkDependencyInfo* info)noexcept{
    if(!impl_||!info)return;if(info->imageMemoryBarrierCount>512||(info->imageMemoryBarrierCount&&!info->pImageMemoryBarriers)){impl_->write([&]{impl_->cube_upload.unknown();});return;}bool relevant=false;
    for(std::uint32_t n=0;n<info->imageMemoryBarrierCount&&!relevant;++n)relevant=impl_->maybe_cube(info->pImageMemoryBarriers[n].image);
    if(relevant)impl_->write([&]{impl_->cube_upload.sync2(c,info);Impl::mark(impl_->cube_command_bits,c);});
}
void NativeState::cube_command_end(VkCommandBuffer c,VkResult result)noexcept{if(impl_&&impl_->maybe_cube_command(c))impl_->write([&]{impl_->cube_upload.command_end(c,result);});}
void NativeState::cube_reset_commands()noexcept{if(impl_)impl_->write([&]{impl_->cube_upload.reset_commands();impl_->rebuild_cube_filters();});}
void NativeState::cube_allocated(const VkCommandBufferAllocateInfo& info,const VkCommandBuffer* commands)noexcept{if(impl_)impl_->write([&]{impl_->cube_upload.allocated(info,commands);});}
void NativeState::cube_freed(std::uint32_t count,const VkCommandBuffer* commands)noexcept{if(impl_)impl_->write([&]{impl_->cube_upload.freed(count,commands);impl_->rebuild_cube_filters();});}
void NativeState::cube_pool_reset(VkCommandPool pool,bool destroyed)noexcept{if(impl_)impl_->write([&]{impl_->cube_upload.pool_reset(pool,destroyed);impl_->rebuild_cube_filters();});}
void NativeState::cube_submitted(VkQueue q,std::uint32_t count,const VkSubmitInfo* submissions,VkResult result,VkFence fence)noexcept{
    if(!impl_||!count)return;if(!submissions||count>256){impl_->write([&]{impl_->cube_upload.unknown();});return;}bool relevant=false;
    for(std::uint32_t s=0;s<count&&!relevant;++s){const auto& submission=submissions[s];if(submission.commandBufferCount>4096||(submission.commandBufferCount&&!submission.pCommandBuffers)){impl_->write([&]{impl_->cube_upload.unknown();});return;}
        for(std::uint32_t c=0;c<submission.commandBufferCount&&!relevant;++c)relevant=impl_->maybe_cube_command(submission.pCommandBuffers[c]);}
    if(relevant)impl_->write([&]{impl_->cube_upload.submitted(q,count,submissions,result,fence);impl_->rebuild_cube_completion_filter();});
}
void NativeState::cube_queue_observed(VkQueue q,std::uint32_t family)noexcept{if(impl_)impl_->write([&]{impl_->cube_upload.queue_observed(q,family);});}
void NativeState::cube_fence_created(VkFence f,const VkFenceCreateInfo* info)noexcept{if(impl_)impl_->write([&]{impl_->cube_upload.fence_created(f,info);impl_->rebuild_cube_completion_filter();});}
void NativeState::cube_fence_retired(VkFence f)noexcept{if(impl_)impl_->write([&]{impl_->cube_upload.fence_retired(f);impl_->rebuild_cube_completion_filter();});}
void NativeState::cube_fence_changing(std::uint32_t count,const VkFence* fences)noexcept{
    if(!impl_||!count)return;if(count>4096||!fences){impl_->write([&]{impl_->cube_upload.unknown();impl_->rebuild_cube_completion_filter();});return;}
    if(!impl_->cube_completion_pending.load(std::memory_order_acquire))return;bool relevant=false;for(std::uint32_t n=0;n<count&&!relevant;++n)relevant=Impl::maybe(impl_->cube_fence_bits,fences[n]);
    if(relevant)impl_->write([&]{impl_->cube_upload.fence_changing(count,fences);impl_->rebuild_cube_completion_filter();});
}
void NativeState::cube_fence_result(std::uint32_t count,const VkFence* fences,VkBool32 wait_all,VkResult result,bool status_query)noexcept{
    if(!impl_||!impl_->cube_completion_pending.load(std::memory_order_acquire)||!count||count>4096||!fences)return;bool relevant=false;for(std::uint32_t n=0;n<count&&!relevant;++n)relevant=Impl::maybe(impl_->cube_fence_bits,fences[n]);
    if(relevant)impl_->write([&]{for(std::uint32_t n=0;n<count;++n)impl_->cube_upload.fence_result(fences[n],result,wait_all||count==1,status_query?"fence-status":"fence-wait");impl_->rebuild_cube_completion_filter();});
}
void NativeState::cube_queue_idle(VkQueue q,VkResult result)noexcept{if(impl_&&impl_->cube_completion_pending.load(std::memory_order_acquire))impl_->write([&]{impl_->cube_upload.queue_idle(q,result);impl_->rebuild_cube_completion_filter();});}
void NativeState::cube_submitted2(std::uint32_t count,const VkSubmitInfo2* submissions)noexcept{
    if(!impl_||!count)return;if(!submissions||count>256){impl_->write([&]{impl_->cube_upload.unknown();});return;}bool relevant=false;
    for(std::uint32_t s=0;s<count&&!relevant;++s){const auto& submission=submissions[s];if(submission.commandBufferInfoCount>4096||(submission.commandBufferInfoCount&&!submission.pCommandBufferInfos)){impl_->write([&]{impl_->cube_upload.unknown();});return;}
        for(std::uint32_t c=0;c<submission.commandBufferInfoCount&&!relevant;++c)relevant=impl_->maybe_cube_command(submission.pCommandBufferInfos[c].commandBuffer);}
    if(relevant)impl_->write([&]{impl_->cube_upload.submitted2(count,submissions);});
}
void NativeState::cube_before_submit(std::uint32_t count,const VkSubmitInfo* submissions)noexcept{
    if(!impl_||!count)return;if(!submissions||count>256){impl_->write([&]{impl_->cube_upload.unknown();});return;}bool relevant=false;
    for(std::uint32_t s=0;s<count&&!relevant;++s){const auto& submission=submissions[s];if(submission.commandBufferCount>4096||(submission.commandBufferCount&&!submission.pCommandBuffers)){impl_->write([&]{impl_->cube_upload.unknown();});return;}
        for(std::uint32_t c=0;c<submission.commandBufferCount&&!relevant;++c)relevant=impl_->maybe_cube_command(submission.pCommandBuffers[c]);}
    if(relevant)impl_->write([&]{impl_->cube_upload.before_submit(count,submissions);});
}
void NativeState::cube_executed(std::uint32_t count,const VkCommandBuffer* children)noexcept{
    if(!impl_||!count)return;if(!children||count>4096){impl_->write([&]{impl_->cube_upload.unknown();});return;}bool relevant=false;
    for(std::uint32_t c=0;c<count&&!relevant;++c)relevant=impl_->maybe_cube_command(children[c]);
    if(relevant)impl_->write([&]{impl_->cube_upload.executed(count,children);});
}
bool NativeState::cube_initialized(const NativeSceneImageToken& token,VkQueue q)const noexcept{
    return impl_&&impl_->read<bool>([&]{return impl_->scene_images.current(token)&&impl_->cube_upload.initialized(impl_->scene_images.view(token.view),q);});
}
std::string NativeState::cube_diagnostic(const NativeSceneImageToken& token,VkQueue q)const noexcept{
    return impl_?impl_->read<std::string>([&]{return impl_->cube_upload.diagnostic(token.image,q);}):"unavailable";
}
void NativeState::dispatch_observed(VkCommandBuffer command,bool direct,std::uint32_t x,std::uint32_t y,std::uint32_t z,VkBuffer buffer,VkDeviceSize offset)noexcept{
    if(impl_)impl_->write([&]{const auto c=impl_->commands.find(command);if(c==impl_->commands.end())return;
        auto& value=c->second.dispatch;value={};
        if(direct){if(buffer||offset)return;value.kind=NativeDispatchKind::Direct;value.groups={x,y,z};}
        else{
            if(!buffer||x||y||z||offset%4)return;
            const auto b=impl_->buffers.find(buffer);if(b==impl_->buffers.end()||!(b->second.usage&VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)||
                b->second.size<sizeof(VkDispatchIndirectCommand)||offset>b->second.size-sizeof(VkDispatchIndirectCommand))return;
            value.kind=NativeDispatchKind::Indirect;value.indirect_offset=offset;
            value.indirect_buffer={{buffer,0,b->second.size},b->second.size,b->second.usage,b->second.generation};
        }
        value.serial=impl_->generation();
    });
}
NativeDispatchObservation NativeState::observed_dispatch(VkCommandBuffer command)const noexcept{
    return impl_?impl_->read<NativeDispatchObservation>([&]{const auto c=impl_->commands.find(command);if(c==impl_->commands.end())return NativeDispatchObservation{};
        const auto& value=c->second.dispatch;if(!value)return NativeDispatchObservation{};
        if(value.kind==NativeDispatchKind::Indirect){const auto& ref=value.indirect_buffer;const auto b=impl_->buffers.find(ref.info.buffer);
            if(b==impl_->buffers.end()||b->second.generation!=ref.generation||b->second.size!=ref.size||b->second.usage!=ref.usage)return NativeDispatchObservation{};}
        return value;
    }):NativeDispatchObservation{};
}
void NativeState::command_freed(std::uint32_t count,const VkCommandBuffer* handles)noexcept{
    if(impl_)impl_->write([&]{if(count && !handles){impl_->available=false;return;}bool changed=false;for(std::uint32_t i=0;i<count;++i){if(impl_->maybe_cube_command(handles[i])){impl_->cube_upload.command_reset(handles[i]);changed=true;}impl_->commands.erase(handles[i]);}if(changed)impl_->rebuild_cube_filters();});
}
void NativeState::viewports_set(VkCommandBuffer command,std::uint32_t first,std::uint32_t count,const VkViewport* values)noexcept{
    if(impl_)impl_->write([&]{const auto found=impl_->commands.find(command);if(found==impl_->commands.end())return;
        auto& raster=found->second.raster;raster.viewport={};raster.viewport_known=false;
        if(first||count!=1||!values)return;
        raster.viewport=*values;raster.viewport_known=true;});
}
void NativeState::scissors_set(VkCommandBuffer command,std::uint32_t first,std::uint32_t count,const VkRect2D* values)noexcept{
    if(impl_)impl_->write([&]{const auto found=impl_->commands.find(command);if(found==impl_->commands.end())return;
        auto& raster=found->second.raster;raster.scissor={};raster.scissor_known=false;
        if(first||count!=1||!values)return;
        raster.scissor=*values;raster.scissor_known=true;});
}
void NativeState::raster_unobserved(VkCommandBuffer command,const char* name)noexcept{
    if(impl_)impl_->write([&]{const auto found=impl_->commands.find(command);if(found==impl_->commands.end())return;
        auto& raster=found->second.raster;
        if(!name||!std::strncmp(name,"vkCmdSetViewport",16)){raster.viewport={};raster.viewport_known=false;}
        if(!name||!std::strncmp(name,"vkCmdSetScissor",15)){raster.scissor={};raster.scissor_known=false;}});
}
NativeRasterState NativeState::raster(VkCommandBuffer command)const noexcept{
    return impl_?impl_->read<NativeRasterState>([&]{const auto found=impl_->commands.find(command);return found==impl_->commands.end()?NativeRasterState{}:found->second.raster;}):NativeRasterState{};
}
void NativeState::push_constants(VkCommandBuffer command,VkPipelineLayout layout,VkShaderStageFlags stages,
    std::uint32_t offset,std::uint32_t size,const void* values)noexcept{
    if(impl_)impl_->write([&]{const auto found=impl_->commands.find(command);if(found==impl_->commands.end())return;
        // Vulkan push values are independent per stage. An ordinary graphics
        // update cannot erase the retained compute word.
        if(stages&&!(stages&VK_SHADER_STAGE_COMPUTE_BIT))return;
        auto& word=found->second.compute_root;word={};
        const auto* declaration=impl_->pipeline_layout(layout);
        if(stages!=VK_SHADER_STAGE_COMPUTE_BIT||offset||size!=4||!values||!declaration||!declaration->compute_word_root)return;
        std::memcpy(&word.value,values,4);word.layout=layout;word.layout_generation=declaration->generation;word.valid=true;
    });
}
void NativeState::compute_root_unobserved(VkCommandBuffer command,const char* name)noexcept{
    if(!name)return;
    bool changes=false;
    for(const auto* prefix:{"vkCmdPushConstants","vkCmdPushData","vkCmdExecute","vkCmdBindShaders"})
        if(!std::strncmp(name,prefix,std::strlen(prefix)))changes=true;
    if(changes&&impl_)impl_->write([&]{const auto found=impl_->commands.find(command);
        if(found!=impl_->commands.end())found->second.compute_root={};});
}
NativeComputeRootValue NativeState::observed_compute_root(VkCommandBuffer command,VkPipelineLayout layout)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativeComputeRootValue>([&]{const auto found=impl_->commands.find(command);if(found==impl_->commands.end())return NativeComputeRootValue{};
        const auto& word=found->second.compute_root;const auto* declaration=impl_->pipeline_layout(layout);
        return word.valid&&word.layout==layout&&declaration&&declaration->compute_word_root&&word.layout_generation==declaration->generation?word:NativeComputeRootValue{};
    });
}
void NativeState::pipeline_bound(VkCommandBuffer command,VkPipelineBindPoint bind_point,VkPipeline pipeline)noexcept{
    if(impl_)impl_->write([&]{const auto cb=impl_->commands.find(command);if(cb==impl_->commands.end() || !point(bind_point))return;
        cb->second.observed_pipeline[pi(bind_point)]=pipeline;
        auto& b=cb->second.points[pi(bind_point)];const auto p=impl_->pipelines.find(pipeline);
        const bool valid=p!=impl_->pipelines.end()&&p->second.point==bind_point&&impl_->pipeline_valid(p->second,false);
        if(bind_point==VK_PIPELINE_BIND_POINT_GRAPHICS){auto& raster=cb->second.raster;const auto declaration=impl_->raster_declarations.find(pipeline);
            if(declaration==impl_->raster_declarations.end()||!declaration->second[0]){raster.viewport={};raster.viewport_known=false;}
            if(declaration==impl_->raster_declarations.end()||!declaration->second[1]){raster.scissor={};raster.scissor_known=false;}
        }
        if(!valid){b.clear_sets();b.pipeline=VK_NULL_HANDLE;b.pipeline_generation=0;return;}
        if(b.complete && (b.layout!=p->second.state.layout || b.layout_generation!=p->second.layout_generation)){b.complete=false;b.count=0;b.dynamic_offsets.clear();}
        b.pipeline=pipeline;b.pipeline_generation=p->second.generation;});
}
void NativeState::sets_bound(VkCommandBuffer command,VkPipelineBindPoint bind_point,VkPipelineLayout layout,std::uint32_t first,std::uint32_t count,
    const VkDescriptorSet* handles,std::uint32_t dynamic_count,const std::uint32_t* offsets)noexcept{
    if(impl_)impl_->write([&]{const auto cb=impl_->commands.find(command);if(cb==impl_->commands.end() || !point(bind_point))return;
        cb->second.observed_layout[pi(bind_point)]=layout;cb->second.observed_sets[pi(bind_point)]={first,count,dynamic_count};
        auto& b=cb->second.points[pi(bind_point)];b.clear_sets();

        const auto* l=impl_->pipeline_layout(layout);if(!l || first || count!=l->count || count>32 || (count && !handles))return;
        if(l->dynamic_count!=dynamic_count||(dynamic_count&&(bind_point!=VK_PIPELINE_BIND_POINT_COMPUTE||!offsets||dynamic_count>cap)))return;
        // A descriptor bind is independent of the pipeline currently bound.
        // bound() checks the pair when used, including a later pipeline bind.
        for(std::uint32_t i=0;i<count;++i){const auto s=impl_->sets.find(handles[i]);
            if(s==impl_->sets.end() || !impl_->set_valid(s->second) || s->second.layout.handle!=l->layouts[i].handle || s->second.layout.generation!=l->layouts[i].generation)return;
            b.sets[i]={s->first,s->second.generation};}
        if(dynamic_count)b.dynamic_offsets.assign(offsets,offsets+dynamic_count);
        b.count=l->count;b.layout=layout;b.layout_generation=l->generation;b.complete=true;});
}
NativeBoundState NativeState::bound(VkCommandBuffer command,VkPipelineBindPoint bind_point)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativeBoundState>([&]{const auto c=impl_->commands.find(command);return c!=impl_->commands.end() && point(bind_point)?impl_->bound(c->second.points[pi(bind_point)],bind_point):NativeBoundState{};});
}
NativeBoundState NativeState::observed_bound(VkCommandBuffer command,VkPipelineBindPoint bind_point)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativeBoundState>([&]{const auto c=impl_->commands.find(command);return c!=impl_->commands.end() && point(bind_point)?impl_->bound(c->second.points[pi(bind_point)],bind_point,false):NativeBoundState{};});
}
NativeBoundState NativeState::observed_compute_bound_with_offsets(VkCommandBuffer command)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativeBoundState>([&]{
        const auto it=impl_->commands.find(command);
        if(it==impl_->commands.end())return NativeBoundState{};
        return impl_->bound(it->second.points[pi(VK_PIPELINE_BIND_POINT_COMPUTE)],VK_PIPELINE_BIND_POINT_COMPUTE,false,true);
    });
}
NativeBufferBinding NativeState::observed_compute_uniform(const NativeBoundState& state,std::uint32_t index,
        std::uint32_t binding,VkDeviceSize alignment)const noexcept{
    if(!impl_||!alignment||index>=state.sets.size())return {};
    return impl_->read<NativeBufferBinding>([&]() -> NativeBufferBinding {
        auto ref=impl_->source(state,index,binding,false,true);
        if(!ref||ref.declaration_flags||ref.info.offset%alignment)return {};
        const auto& target=impl_->sets.at(ref.set);
        const auto* layout=impl_->layout(target.layout);
        const auto& decl=layout->declaration(binding);
        if(target.poisoned||decl.descriptorCount!=1||!(decl.stageFlags&VK_SHADER_STAGE_COMPUTE_BIT))return {};
        if(decl.descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER&&decl.descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)return {};
        // Vulkan orders offsets by set, then binding, then array element.
        std::size_t start=0;
        for(std::uint32_t i=0;i<state.sets.size();++i){
            const auto* set=impl_->current_set(state,i,false);
            if(!set)return {};
            if(i<index)start+=impl_->layout(set->layout)->dynamic_count;
        }
        if(decl.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC){
            for(const auto& entry:layout->bindings){
                if(entry.decl.binding>=binding)break;
                if(dynamic_buffer_type(entry.decl.descriptorType))start+=entry.decl.descriptorCount;
            }
            if(start>=state.dynamic_offsets.size())return {};
            ref.dynamic_offset=state.dynamic_offsets[start];
            if(ref.dynamic_offset%alignment||ref.dynamic_offset>ref.size-ref.info.offset-ref.info.range)return {};
            ref.info.offset+=ref.dynamic_offset;
        }
        return ref;
    });
}
NativePipelineState NativeState::observed_pipeline(VkCommandBuffer command,VkPipelineBindPoint bind_point)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativePipelineState>([&]{const auto c=impl_->commands.find(command);if(c==impl_->commands.end()||!point(bind_point))return NativePipelineState{};
        const auto& b=c->second.points[pi(bind_point)];const auto p=impl_->pipelines.find(b.pipeline);
        if(p==impl_->pipelines.end()||p->second.generation!=b.pipeline_generation||p->second.point!=bind_point||!impl_->pipeline_valid(p->second,false))return NativePipelineState{};
        return p->second.state;
    });
}
NativeDescriptorSetLayoutObservation NativeState::observed_set_layout(const NativeBoundState& state,std::uint32_t index)const noexcept{
    return impl_?impl_->read<NativeDescriptorSetLayoutObservation>([&]{NativeDescriptorSetLayoutObservation out;
        const auto* s=impl_->current_set(state,index,false);if(!s)return out;
        for(std::uint32_t n=0;n<state.sets.size();++n)if(!impl_->current_set(state,n,false))return out;
        const auto* l=impl_->layout(s->layout);if(!l)return out;
        out.layout=s->layout.handle;out.generation=s->layout.generation;out.set=state.sets[index];out.set_generation=s->generation;out.set_version=s->version;
        out.bindings.reserve(l->bindings.size());for(const auto& entry:l->bindings){const auto& b=entry.decl;
            out.bindings.push_back({b.binding,b.descriptorType,b.descriptorCount,b.stageFlags,entry.flags});}
        return out;
    }):NativeDescriptorSetLayoutObservation{};
}
std::string NativeState::binding_diagnostic(VkCommandBuffer command,VkPipelineBindPoint bind_point)const noexcept{
    if(!impl_)return {};
    return impl_->read<std::string>([&]{
        std::ostringstream s;s<<"available="<<impl_->available.load()<<" maps(buffer,layout,pipelineLayout,set,shader,pipeline,image,view,command)="
            <<impl_->buffers.size()<<","<<impl_->layouts.size()<<","<<impl_->pipeline_layouts.size()<<","<<impl_->sets.size()<<","<<impl_->shaders.size()<<","<<impl_->pipelines.size()<<","<<impl_->images.size()<<","<<impl_->views.size()<<","<<impl_->commands.size();
        const auto c=impl_->commands.find(command);s<<" command="<<(c!=impl_->commands.end())<<" point="<<bind_point;
        if(c!=impl_->commands.end()&&point(bind_point)){
            const auto index=pi(bind_point);const auto& b=c->second.points[index];const auto observed=c->second.observed_pipeline[index];const auto p=impl_->pipelines.find(observed);
            s<<" currentPipeline="<<observed<<" tracked="<<(p!=impl_->pipelines.end());
            if(p!=impl_->pipelines.end())s<<" supported="<<p->second.state.supported<<" kind="<<static_cast<unsigned>(p->second.state.kind)<<" pipelineValid="<<impl_->pipeline_valid(p->second)<<" pipelineLayout="<<p->second.state.layout<<" layoutKnown="<<bool(impl_->pipeline_layout(p->second.state.layout))<<" expectedSets="<<p->second.state.set_count;
            s<<" trackedBindingPipeline="<<b.pipeline<<" generationMatch="<<(p!=impl_->pipelines.end()&&p->second.generation==b.pipeline_generation)
                <<" requestedLayout="<<c->second.observed_layout[index]<<" requestedFirstCountDynamic="<<c->second.observed_sets[index][0]<<","<<c->second.observed_sets[index][1]<<","<<c->second.observed_sets[index][2]
                <<" bindingLayout="<<b.layout<<" bindingLayoutKnown="<<bool(impl_->pipeline_layout(b.layout))<<" completeSets="<<b.complete<<" retainedSets="<<unsigned(b.count)<<" valid="<<impl_->bound(b,bind_point).valid;
            const auto* pl=impl_->pipeline_layout(b.layout);
            for(std::size_t i=0;i<b.count;++i){const auto set=impl_->sets.find(b.sets[i].first);if(set==impl_->sets.end()||set->second.generation!=b.sets[i].second||!impl_->set_valid(set->second)||!pl||i>=pl->count||set->second.layout.handle!=pl->layouts[i].handle||set->second.layout.generation!=pl->layouts[i].generation){s<<" firstInvalidSet="<<i<<" exists="<<(set!=impl_->sets.end());break;}}
        }
        for(unsigned i=0;i<impl_->native_pipeline_observations.size();++i)if(!impl_->native_pipeline_observations[i].empty())s<<" | "<<impl_->native_pipeline_observations[i];
        return s.str().substr(0,4096);
    },true);
}
NativeBufferBinding NativeState::buffer_binding(const NativeBoundState& state,std::uint32_t set,std::uint32_t binding)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativeBufferBinding>([&]{return impl_->source(state,set,binding);});
}
NativeBufferBinding NativeState::observed_buffer_binding(const NativeBoundState& state,std::uint32_t set,std::uint32_t binding)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativeBufferBinding>([&]{return impl_->source(state,set,binding,false);});
}
std::string NativeState::buffer_binding_diagnostic(const NativeBoundState& state,std::uint32_t index,std::uint32_t binding)const noexcept{
    if(!impl_)return {};
    return impl_->read<std::string>([&]{
        std::ostringstream s;s<<"available="<<impl_->available.load()<<" source="<<(impl_->available&&bool(impl_->source(state,index,binding)))<<" boundValid="<<state.valid<<" setIndex="<<index<<" binding="<<binding;
        const auto handle=index<state.sets.size()?state.sets[index]:VK_NULL_HANDLE;const auto set=impl_->sets.find(handle);s<<" set="<<handle<<" setExists="<<(set!=impl_->sets.end());
        if(set==impl_->sets.end())return s.str();
        const auto& value=set->second;const auto* layout=impl_->layout(value.layout);s<<" layoutKnown="<<bool(layout)<<" setPoisoned="<<value.poisoned<<" setGeneration="<<value.generation<<" setVersion="<<value.version;
        if(layout){const auto decl=layout->find(binding);s<<" declared="<<bool(decl);if(decl)s<<" type="<<decl->decl.descriptorType<<" declaredCount="<<decl->decl.descriptorCount;}
        const auto content=value.contents.find(binding);s<<" contentsExists="<<(content!=value.contents.end());
        if(content!=value.contents.end()){
            s<<" contentsKnown="<<content->second.known<<" contentsPoisoned="<<content->second.poisoned<<" cells="<<content->second.cells.size();
            if(!content->second.cells.empty()){const auto& cell=content->second.cells.front();const auto buffer=impl_->buffers.find(cell.info.buffer);s<<" firstBuffer="<<cell.info.buffer<<" bufferExists="<<(buffer!=impl_->buffers.end())<<" storedGeneration="<<cell.generation<<" offset="<<cell.info.offset<<" range="<<cell.info.range;if(buffer!=impl_->buffers.end())s<<" currentGeneration="<<buffer->second.generation<<" size="<<buffer->second.size<<" usage="<<buffer->second.usage;}
        }
        constexpr std::array<const char*,10> reasons{"none","invalidHeader","invalidSpan","missingBufferInfo","missingBuffer","invalidCell","partialUnknownContents","copyRejected","templateUnknownOrMalformed","bulkInvalidUpdate"};
        const auto& r=value.rejected_update;s<<" lastRejected(op,binding,first,count,type)="<<r[0]<<","<<r[1]<<","<<r[2]<<","<<r[3]<<","<<r[4]<<" reason="<<(r[5]<reasons.size()?reasons[r[5]]:"unknown");return s.str().substr(0,2048);
    },true);
}
bool NativeState::live(const NativeBufferBinding& ref)const noexcept{
    if(!impl_)return false;
    return impl_->read<bool>([&]{if(!ref)return false;const auto b=impl_->buffers.find(ref.info.buffer);
        if(b==impl_->buffers.end() || b->second.generation!=ref.generation || b->second.size!=ref.size || b->second.usage!=ref.usage)return false;
        if(!ref.set)return !ref.set_generation && !ref.set_version && !ref.declaration_flags && ref.info.offset==0 && ref.info.range==ref.size;
        const auto s=impl_->sets.find(ref.set);if(s==impl_->sets.end() || !impl_->set_valid(s->second) || s->second.generation!=ref.set_generation || s->second.version!=ref.set_version)return false;
        const auto* declaration=impl_->layout(s->second.layout);const auto* entry=declaration->find(ref.binding);
        if(!entry||entry->flags!=ref.declaration_flags)return false;
        const auto content=s->second.contents.find(ref.binding);if(content==s->second.contents.end() || !content->second.known || content->second.cells.empty())return false;
        for(const auto& element:content->second.cells){const auto it=impl_->buffers.find(element.info.buffer);
            if(it==impl_->buffers.end() || it->second.generation!=element.generation)return false;}
        const auto& c=content->second.cells.front();
        if(ref.dynamic_offset&&entry->decl.descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)return false;
        return c.generation==ref.generation && c.info.buffer==ref.info.buffer && ref.info.offset>=ref.dynamic_offset &&
               c.info.offset==ref.info.offset-ref.dynamic_offset && c.info.range==ref.info.range;});
}
NativePassState NativeState::rendering(const VkRenderingInfo& i)const noexcept{
    if(!impl_)return {};
    return impl_->read<NativePassState>([&]{
        if(i.sType!=VK_STRUCTURE_TYPE_RENDERING_INFO || i.pNext || i.flags || i.viewMask || i.layerCount!=1 || i.renderArea.offset.x || i.renderArea.offset.y ||
           !i.renderArea.extent.width || !i.renderArea.extent.height || i.pStencilAttachment || !i.pDepthAttachment || !i.pColorAttachments)return NativePassState{};
        const bool vis=i.colorAttachmentCount==vis_formats.size(),gbuf=i.colorAttachmentCount==gbuf_formats.size();if(!vis && !gbuf)return NativePassState{};
        const auto attachment=[&](const VkRenderingAttachmentInfo& a,VkFormat format,bool depth){
            if(a.sType!=VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO || a.pNext || a.resolveMode!=VK_RESOLVE_MODE_NONE || a.resolveImageView || a.resolveImageLayout!=VK_IMAGE_LAYOUT_UNDEFINED || !a.imageView)return false;
            const auto v=impl_->views.find(a.imageView);if(v==impl_->views.end() || v->second.info.format!=format)return false;
            const auto image=impl_->images.find(v->second.info.image);if(image==impl_->images.end() || image->second.generation!=v->second.image_generation ||
               image->second.info.extent.width!=i.renderArea.extent.width || image->second.info.extent.height!=i.renderArea.extent.height || image->second.info.samples!=VK_SAMPLE_COUNT_1_BIT)return false;
            if(depth){if(!(v->second.usage&VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))return false;
                return vis?((a.imageLayout==VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL || a.imageLayout==VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL) && (a.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR || a.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD) && a.storeOp==VK_ATTACHMENT_STORE_OP_STORE):
                    (a.imageLayout==VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL && a.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD && a.storeOp==VK_ATTACHMENT_STORE_OP_NONE);}
            return (v->second.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && a.imageLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL && a.storeOp==VK_ATTACHMENT_STORE_OP_STORE &&
                (vis?a.loadOp==i.pDepthAttachment->loadOp:(a.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR || a.loadOp==VK_ATTACHMENT_LOAD_OP_DONT_CARE));};
        if(!attachment(*i.pDepthAttachment,VK_FORMAT_D32_SFLOAT,true))return NativePassState{};
        for(std::uint32_t c=0;c<i.colorAttachmentCount;++c)if(!attachment(i.pColorAttachments[c],vis?vis_formats[c]:gbuf_formats[c],false))return NativePassState{};
        return NativePassState{vis?NativePipelineKind::visibility:NativePipelineKind::gbuffer,i.renderArea.extent,i.pDepthAttachment->imageView,true};});
}
} // namespace evrm
