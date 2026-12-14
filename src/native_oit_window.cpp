#include "native_oit_window.hpp"
#include "native_state.hpp"
#include "native_volume_snapshot.hpp"
#include <vector>
#include <algorithm>
#include <cstring>
namespace evrm { namespace {
constexpr std::array<VkFormat,5> formats={VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R8_UNORM,
    VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_R16_UNORM};
bool digest(const std::array<std::uint8_t,32>& value,const char* text)noexcept{
    constexpr char hex[]="0123456789abcdef";
    for(std::size_t i=0;i<value.size();++i)if(hex[value[i]>>4]!=text[i*2]||hex[value[i]&15]!=text[i*2+1])return false;
    return true;
}
template<class T>bool simple(const T& v,VkStructureType type)noexcept{return v.sType==type&&!v.pNext&&!v.flags;}
bool view(const NativeOitView& v,VkFormat format,VkExtent2D extent,bool depth)noexcept{
    return v.current&&v.view&&v.image&&v.image_generation&&v.view_generation&&v.format==format&&
        v.type==VK_IMAGE_VIEW_TYPE_2D&&v.samples==VK_SAMPLE_COUNT_1_BIT&&
        v.extent.width==extent.width&&v.extent.height==extent.height&&v.extent.depth==1&&
        (v.usage&(depth?VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))&&
        v.subresource.aspectMask==static_cast<VkImageAspectFlags>(depth?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT)&&
        !v.subresource.baseMipLevel&&v.subresource.levelCount==1&&!v.subresource.baseArrayLayer&&v.subresource.layerCount==1;
}
bool attachment(const VkRenderingAttachmentInfo& a,const NativeOitView& v)noexcept{
    return a.sType==VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO&&!a.pNext&&a.imageView==v.view&&
        a.resolveMode==VK_RESOLVE_MODE_NONE&&!a.resolveImageView&&a.resolveImageLayout==VK_IMAGE_LAYOUT_UNDEFINED;
}
}
NativeVolumeProducerContract native_volume_producer(std::uint32_t bytes,const std::array<std::uint8_t,32>& value)noexcept{
    if(bytes==54632&&digest(value,"5abb2d3ae2063403ee8e89c79f69e812b115dc8d36ec80d94cb00b431e66ee39"))return {NativeVolumeProducer::populate,NativePopulateWrites::inside_output_size};
    if(bytes==10136&&digest(value,"cda9e98e84166b203383f848f970dc60c9a57d04793a36b07129de436e78478c"))return {NativeVolumeProducer::in_scatter};
    if(bytes==5096&&digest(value,"14ee69da0694a32fb99da32c1c4fe289926fa8e9aa29b03d06fbfdefc6f23ac5"))return {NativeVolumeProducer::integrate};
    return {};
}
namespace {
// Recognize the single-entry compute form used by Populate. Only follow the
// interface, coordinate, bounds predicate and control flow, never lighting math.
// Offsets and IDs are untrusted. Index once, then explore each outgoing edge at most
// twice (one invocation inside outputSize and one outside).
using Word=std::uint32_t;
using Inst=const Word*;
enum Op:Word {
    MemoryModel=14,EntryPoint=15,ExecutionMode=16,TypeBool=20,TypeInt=21,TypeFloat=22,
    TypeVector=23,TypeImage=25,TypeStruct=30,TypePointer=32,ConstantFalse=42,Constant=43,
    Function=54,FunctionEnd=56,Variable=59,Load=61,AccessChain=65,Decorate=71,MemberDecorate=72,
    ImageWrite=99,Any=154,LogicalNot=168,UGreaterThanEqual=174,Phi=245,Label=248,
    Branch=249,Conditional=250,Switch=251,Return=253,Unreachable=255,GroupAll=334
};
Word opcode(Inst p){return *p&65535;}
Word width(Inst p){return *p>>16;}
struct PopulateModule {
    struct Id {
        Inst def=nullptr,exit=nullptr;
        Word set=UINT32_MAX,binding=UINT32_MAX,block=0;
        bool interface_id=false,uniform_block=false;
        unsigned writes=0,seen[2]{};
    };
    std::vector<Id> ids;
    Word invocation=0,entry=0,first=0,coord=0,outside=0;
    Word bindings[5]{},images[5]{};
    bool valid(Word id)const{return id&&id<ids.size();}
    Inst get(Word id,Op op,Word size)const{
        const auto p=valid(id)?ids[id].def:nullptr;
        return p&&opcode(p)==op&&width(p)==size?p:nullptr;
    }
    bool define(Word id,Inst p,Word block){
        if(!valid(id)||ids[id].def)return false;
        ids[id].def=p;ids[id].block=block;return true;
    }
    bool index(Inst start,Inst end,Word bound){
        // Skip unrelated stages and workgroups without allocating an ID table.
        for(auto p=start;;p+=width(p)){
            if(p==end||!width(p)||width(p)>static_cast<std::size_t>(end-p))return false;
            if(opcode(p)==EntryPoint&&(width(p)<5||p[1]!=5))return false;
            if(opcode(p)==ExecutionMode&&width(p)==6&&p[2]==17){
                if(p[3]!=4||p[4]!=4||p[5]!=4)return false;
                break;
            }
            if(opcode(p)==Function)return false;
        }
        ids.resize(bound);
        bool memory=false,local=false;
        Word block=0;
        for(auto p=start;p<end;p+=width(p)){
            const auto n=width(p),op=opcode(p);
            if(!n||n>static_cast<std::size_t>(end-p))return false;
            if(op==MemoryModel){
                if(memory||n!=3||p[1]||p[2]!=1)return false;
                memory=true;
            }else if(op==EntryPoint){
                if(!memory||entry||n<5||p[1]!=5||p[3]!=0x6d5f7363||p[4]!=0x006e6961)return false; // GLCompute cs_main
                entry=p[2];if(!valid(entry))return false;
                for(Word i=5;i<n;++i){
                    if(!valid(p[i])||ids[p[i]].interface_id)return false;
                    ids[p[i]].interface_id=true;
                }
            }else if(op==ExecutionMode){
                if(!entry||n<3||p[1]!=entry)return false;
                if(p[2]==17){
                    if(local||n!=6)return false;
                    local=true;
                }
            }else if(op==Decorate){
                if(!local||n<3||!valid(p[1]))return false;
                auto& id=ids[p[1]];
                if(p[2]==33||p[2]==34){
                    auto& slot=p[2]==33?id.binding:id.set;
                    if(n!=4||slot!=UINT32_MAX||p[3]==UINT32_MAX)return false;
                    slot=p[3];
                }else if(p[2]==2){
                    if(n!=3||id.uniform_block)return false;
                    id.uniform_block=true;
                }else if(p[2]==11){
                    if(n!=4||p[3]==25)return false; // no WorkgroupSize override
                    if(p[3]==28){if(invocation)return false;invocation=p[1];}
                }
            }else if(op==MemberDecorate){
                if(n<4||!valid(p[1])||(p[3]==35&&n!=5))return false;
            }else if(op==Function){
                if(!local||first||n!=5||p[2]!=entry||!define(entry,p,0))return false;
            }else if(op==Label){
                if(block||n!=2||!get(entry,Function,5)||!define(p[1],p,0))return false;
                block=p[1];if(!first)first=block;
            }else if(op==FunctionEnd){
                return n==1&&p+1==end&&!block&&first&&invocation;
            }else if(op==Branch||op==Conditional||op==Switch||op==Return||op==Unreachable){
                // The native switches are single-target structured exits.
                if(!block||n!=(op==Branch?2u:op==Conditional?4u:op==Switch?3u:1u))return false;
                ids[block].exit=p;block=0;
            }else if(op==ImageWrite){
                if(!block||n!=5||p[4])return false;
            }else if(op==11||(op>=19&&op<=33)){ // import or type
                if(first||n<2||!define(p[1],p,0))return false;
            }else if(op==1||op==12||(op>=41&&op<=46)||op==Variable||op==Load||op==AccessChain||
                     (op>=79&&op<=98)||(op>=100&&op<=107)||(op>=109&&op<=215)||
                     op==Phi||(op>=333&&op<=366)||op==400){
                // Ordinary typed SSA results. Reject duplicate IDs even in unrelated arithmetic.
                if(n<3||!valid(p[1])||!define(p[2],p,block))return false;
            }else if(op!=0&&op!=10&&op!=17&&op!=62&&op!=246&&op!=247)return false;
        }
        return false;
    }
    Word pointee(Word variable,Word storage)const{
        auto v=get(variable,Variable,4);
        if(!v||v[3]!=storage||!ids[variable].interface_id||ids[variable].block)return 0;
        auto ptr=get(v[1],TypePointer,4);
        return ptr&&ptr[2]==storage?ptr[3]:0;
    }
    bool uint32(Word type)const{
        auto t=get(type,TypeInt,4);return t&&t[2]==32&&!t[3];
    }
    bool interface_matches(Inst start,Inst end){
        for(Word i=1;i<ids.size();++i){
            const auto& id=ids[i];
            if(id.set!=2||id.binding>=5)continue;
            if(bindings[id.binding])return false;
            bindings[id.binding]=i;
        }
        auto xyz=get(pointee(invocation,1),TypeVector,4);
        if(!xyz||xyz[3]!=3||!uint32(xyz[2]))return false;
        auto ubo=get(pointee(bindings[0],2),TypeStruct,29);
        if(!ubo||!ids[ubo[1]].uniform_block||ubo[2+6]!=xyz[1])return false;
        auto tail=get(ubo[2+26],TypeStruct,7);
        if(!tail||!uint32(tail[2+4]))return false;
        // outputSize is uint3 at c11. The last nested uint ends at byte 2400.
        constexpr Word offsets[]={0,64,128,144,160,168,176,192,204,208,220,224,236,240,
                                  288,304,432,436,448,452,464,480,1936,1948,1952,1968,2000};
        constexpr Word last[]={0,128,256,384,396};
        static_assert(offsets[26]+last[4]+4==NativeVolumeSnapshot::populate_parameters_bytes);
        Word seen=0,seen_tail=0;
        for(auto p=start;p<end;p+=width(p)){
            if(opcode(p)!=MemberDecorate||p[3]!=35||(p[1]!=ubo[1]&&p[1]!=tail[1]))continue;
            const bool nested=p[1]==tail[1];
            auto& mask=nested?seen_tail:seen;
            if(p[2]>=(nested?std::size(last):std::size(offsets))||
               p[4]!=(nested?last:offsets)[p[2]]||(mask&(1u<<p[2])))return false;
            mask|=1u<<p[2];
        }
        if(seen!=(1u<<27)-1||seen_tail!=31)return false;
        // Binding 1 is the additional RGBA16F volume. The two packed
        // radiance outputs and the normalized visibility volume follow it.
        constexpr Word format[]={0,2,33,33,14};
        for(unsigned i=1;i<=4;++i){
            auto t=get(pointee(bindings[i],0),TypeImage,9);
            if(!t||t[3]!=2||t[4]!=2||t[5]||t[6]||t[7]!=2||t[8]!=format[i])return false;
            auto f=get(t[2],TypeFloat,3);
            if(format[i]==33?!uint32(t[2]):(!f||f[2]!=32))return false;
            images[i]=t[1];
        }
        return true;
    }
    bool bounds(Inst p){
        auto cmp=get(p[3],UGreaterThanEqual,5);
        if(!cmp)return false;
        auto index=get(cmp[3],Load,4),size=get(cmp[4],Load,4),test=get(cmp[1],TypeVector,4);
        if(!index||!size||index[3]!=invocation||index[1]!=pointee(invocation,1)||size[1]!=index[1]||
           !test||test[2]!=p[1]||test[3]!=3||!get(p[1],TypeBool,2))return false;
        auto chain=get(size[3],AccessChain,5);
        if(!chain||chain[3]!=bindings[0])return false;
        auto member=get(chain[4],Constant,4),ptr=get(chain[1],TypePointer,4);
        if(!ptr||ptr[2]!=2||ptr[3]!=size[1]||!member||member[3]!=6||!get(member[1],TypeInt,4))return false;
        coord=index[2];outside=p[2];return true;
    }
    bool outputs(Inst start,Inst end){
        Word label=0;
        for(auto p=start;p<end;p+=width(p)){
            if(opcode(p)==Label)label=p[1];
            if(opcode(p)==Any&&width(p)==4&&!outside)bounds(p);
            if(opcode(p)!=ImageWrite)continue;
            auto load=get(p[1],Load,4);
            if(!coord||p[2]!=coord||!load||!valid(p[3])||!ids[p[3]].def)return false;
            unsigned i=1;
            while(i<=4&&bindings[i]!=load[3])++i;
            if(i>4||load[1]!=images[i])return false;
            if(i>=3)ids[label].writes|=1u<<(i-3);
        }
        return outside!=0;
    }
    // On the early-out path, an out-of-range lane contributes false to
    // subgroupAll through a phi. Only prune the true edge for that incoming
    // false value. All other branches with unknown conditions take both edges.
    bool false_vote(Word condition,Word label,Word from)const{
        auto vote=get(condition,GroupAll,5);
        if(!vote||ids[condition].block!=label)return false;
        auto phi=get(vote[4],Phi,7);
        if(!phi||ids[vote[4]].block!=label||phi[4]==phi[6])return false;
        return (phi[4]==from&&get(phi[3],ConstantFalse,3))||(phi[6]==from&&get(phi[5],ConstantFalse,3));
    }
    bool paths(bool beyond){
        struct Visit{Word label,from;unsigned writes;};
        std::vector<Visit> todo{{first,0,0}};
        bool returned=false;
        while(!todo.empty()){
            const auto v=todo.back();todo.pop_back();
            if(!get(v.label,Label,2))return false;
            auto& block=ids[v.label];
            const auto p=block.exit;
            if(!p)return false;
            const auto op=opcode(p);
            bool yes=true,no=true;
            if(op==Conditional){
                if(!valid(p[1])||!ids[p[1]].def)return false;
                auto inv=get(p[1],LogicalNot,4);
                if(p[1]==outside){yes=beyond;no=!yes;}
                else if(inv&&inv[3]==outside){no=beyond;yes=!no;}
                else if(false_vote(p[1],v.label,v.from))yes=false;
            }
            const auto writes=v.writes|block.writes;
            if(beyond&&writes)return false;
            // At a join, require identical coverage. A phi may enable an
            // extra edge on a later visit. Explore that edge exactly once.
            const unsigned state=1u<<writes,edges=(yes?16u:0u)|(no?32u:0u);
            auto& seen=block.seen[beyond];
            if(seen&&!(seen&state))return false;
            const auto fresh=edges&~seen;
            if(!fresh)continue;
            seen|=state|edges;
            if(op==Return){
                if(!beyond&&writes!=3)return false;
                returned=true;
            }else if(op==Conditional){
                if(fresh&16)todo.push_back({p[2],v.label,writes});
                if(fresh&32)todo.push_back({p[3],v.label,writes});
            }else if(op==Branch||op==Switch)todo.push_back({p[op==Branch?1:2],v.label,writes});
            else return false;
        }
        return returned;
    }
};
}
NativeVolumeProducerContract native_volume_producer_spirv(const std::uint32_t* words,std::size_t count)noexcept{
    // SPIR-V 1.4+ lists all descriptor variables in the entry interface.
    if(!words||count<5||count>65536||words[0]!=0x07230203||words[1]<0x10400||
       words[1]>0x10600||(words[1]&255)||!words[3]||words[3]>16384||words[4])return {};
    try{
        PopulateModule module;
        auto start=words+5,end=words+count;
        if(module.index(start,end,words[3])&&module.interface_matches(start,end)&&module.outputs(start,end)&&
           module.paths(true)&&module.paths(false))
            return {NativeVolumeProducer::populate,NativePopulateWrites::inside_output_size};
    }catch(...){/* Allocation failure leaves the producer unclassified. */}
    return {};
}
NativeOitShader native_oit_late_shader(const NativePipelineState& p)noexcept{
    const std::array<std::uint8_t,32> zero{};
    if(p.graphics_stage_count!=2||p.tess_control_bytes||p.tess_evaluation_bytes||
       p.tess_control_digest!=zero||p.tess_evaluation_digest!=zero||p.vertex_bytes!=10764||
       !digest(p.vertex_digest,"18fb49e2734803622de589c78e4f7301584c8c1d5c62fd23d00ebb05ab1abab2"))return NativeOitShader::unsupported;
    if(p.fragment_bytes==18888&&digest(p.fragment_digest,"0da699be45416c2e247f4a229a5ee6ea9de1e53e52b383050cfa7afbf4581312"))return NativeOitShader::unlit;
    if(p.fragment_bytes==23988&&digest(p.fragment_digest,"f3f41c0d45a1cf736ca88c0515294e70fbf86deb7b6f45682c627fcedc92a876"))return NativeOitShader::lit_diffuse;
    if(p.fragment_bytes==28796&&digest(p.fragment_digest,"ab0a4d69e80f3169c8104431ec6b9802650af1e7c1f84d1211c8414479ef4525"))return NativeOitShader::lit_shaded;
    return NativeOitShader::unsupported;
}
bool native_oit_pipeline_contract(const VkGraphicsPipelineCreateInfo& p)noexcept{
    // Stop at the rendering shell before inspecting fixed state that can be
    // ignored (and unreadable) for legacy, derivative or discard pipelines.
    if(p.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO||p.flags||p.renderPass||p.subpass||
       p.basePipelineHandle||p.pTessellationState||!p.layout||p.stageCount!=2||!p.pStages||!p.pNext)return false;
    const auto& render=*static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);
    if(render.sType!=VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO||render.pNext||render.viewMask||
       render.depthAttachmentFormat!=VK_FORMAT_D32_SFLOAT||render.stencilAttachmentFormat!=VK_FORMAT_UNDEFINED||
       render.colorAttachmentCount!=5||!render.pColorAttachmentFormats||
       !std::equal(formats.begin(),formats.end(),render.pColorAttachmentFormats))return false;
    // Other dynamic declarations can make fixed-state pointers ignored. Reject
    // them before reading any such pointer, including dynamic vertex input.
    if(!p.pDynamicState||!simple(*p.pDynamicState,VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO)||
       p.pDynamicState->dynamicStateCount!=5||!p.pDynamicState->pDynamicStates)return false;
    constexpr std::array<VkDynamicState,5> expected={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK};
    for(auto state:expected)if(std::count(p.pDynamicState->pDynamicStates,p.pDynamicState->pDynamicStates+5,state)!=1)return false;
    unsigned stages=0;
    for(unsigned i=0;i<2;++i){const auto& s=p.pStages[i];
        if(!simple(s,VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO)||!s.module||!s.pName||s.pSpecializationInfo)return false;
        const unsigned bit=s.stage==VK_SHADER_STAGE_VERTEX_BIT?1u:s.stage==VK_SHADER_STAGE_FRAGMENT_BIT?2u:0u;
        if(!bit||(stages&bit)||std::strcmp(s.pName,bit==1?"vs_main":"fs_main"))return false;
        stages|=bit;
    }
    if(stages!=3||!p.pRasterizationState||!simple(*p.pRasterizationState,VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO))return false;
    const auto& r=*p.pRasterizationState;
    if(r.rasterizerDiscardEnable||r.depthClampEnable||r.depthBiasEnable||r.polygonMode!=VK_POLYGON_MODE_FILL||
       (r.cullMode&~VK_CULL_MODE_FRONT_AND_BACK)||r.frontFace>VK_FRONT_FACE_CLOCKWISE||r.lineWidth!=1)return false;
    if(!p.pVertexInputState||!simple(*p.pVertexInputState,VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO)||
       p.pVertexInputState->vertexBindingDescriptionCount||p.pVertexInputState->vertexAttributeDescriptionCount||
       !p.pInputAssemblyState||!simple(*p.pInputAssemblyState,VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO)||
       p.pInputAssemblyState->topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST||p.pInputAssemblyState->primitiveRestartEnable||
       !p.pViewportState||!simple(*p.pViewportState,VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO)||
       p.pViewportState->viewportCount!=1||p.pViewportState->scissorCount!=1)return false;
    if(!p.pMultisampleState||!simple(*p.pMultisampleState,VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO))return false;
    const auto& m=*p.pMultisampleState;
    if(m.rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT||m.sampleShadingEnable||m.alphaToCoverageEnable||m.alphaToOneEnable||
       (m.pSampleMask&&!(*m.pSampleMask&1)))return false;
    if(!p.pDepthStencilState||!simple(*p.pDepthStencilState,VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO))return false;
    const auto& d=*p.pDepthStencilState;
    if(!d.depthTestEnable||d.depthWriteEnable||d.depthCompareOp!=VK_COMPARE_OP_GREATER||d.stencilTestEnable||d.depthBoundsTestEnable)return false;
    if(!p.pColorBlendState||!simple(*p.pColorBlendState,VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO))return false;
    const auto& b=*p.pColorBlendState;
    if(b.logicOpEnable||b.attachmentCount!=5||!b.pAttachments)return false;
    for(unsigned i=0;i<5;++i){const auto& a=b.pAttachments[i];const auto source=i==4?VK_BLEND_FACTOR_ZERO:VK_BLEND_FACTOR_ONE;
        const auto destination=i==4?VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR:VK_BLEND_FACTOR_ONE;
        if(!a.blendEnable||a.colorWriteMask!=15||a.colorBlendOp!=VK_BLEND_OP_ADD||a.alphaBlendOp!=VK_BLEND_OP_ADD||
           a.srcColorBlendFactor!=source||a.srcAlphaBlendFactor!=source||a.dstColorBlendFactor!=destination||a.dstAlphaBlendFactor!=destination)return false;
    }
    return true;
}
bool native_oit_final_pass(const VkRenderingInfo& i,const std::array<NativeOitView,5>& colors,
                          const NativeOitView& depth,const NativeOitView& expected_depth,VkExtent2D extent)noexcept{
    if(i.sType!=VK_STRUCTURE_TYPE_RENDERING_INFO||i.pNext||i.flags||i.viewMask||i.layerCount!=1||
       i.renderArea.offset.x||i.renderArea.offset.y||!extent.width||!extent.height||
       i.renderArea.extent.width!=extent.width||i.renderArea.extent.height!=extent.height||
       i.colorAttachmentCount!=5||!i.pColorAttachments||!i.pDepthAttachment||i.pStencilAttachment)return false;
    if(!view(depth,VK_FORMAT_D32_SFLOAT,extent,true)||!view(expected_depth,VK_FORMAT_D32_SFLOAT,extent,true)||
       depth.view!=expected_depth.view||depth.image!=expected_depth.image||
       depth.image_generation!=expected_depth.image_generation||depth.view_generation!=expected_depth.view_generation)return false;
    const auto& da=*i.pDepthAttachment;
    if(!attachment(da,depth)||da.imageLayout!=VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL||
       da.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD||da.storeOp!=VK_ATTACHMENT_STORE_OP_NONE)return false;
    for(unsigned c=0;c<5;++c){const auto& v=colors[c];const auto& a=i.pColorAttachments[c];
        if(!view(v,formats[c],extent,false)||!attachment(a,v)||a.imageLayout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL||
           a.storeOp!=VK_ATTACHMENT_STORE_OP_STORE||a.loadOp!=(c==0||c==4?VK_ATTACHMENT_LOAD_OP_CLEAR:VK_ATTACHMENT_LOAD_OP_LOAD)||
           v.view==depth.view||v.image==depth.image)return false;
        for(unsigned previous=0;previous<c;++previous)if(v.view==colors[previous].view||v.image==colors[previous].image)return false;
        if(c==0)for(float component:a.clearValue.color.float32)if(component!=0)return false;
        if(c==4&&a.clearValue.color.float32[0]!=1)return false;
    }
    return true;
}
void NativeOitWindow::begin(bool matching)noexcept{
    if(active){failed=true;active=false;lit=false;}
    if(!matching)return;
    if(candidates<2)++candidates;
    if(candidates!=1||insertions)failed=true;
    active=true;lit=false;
}
void NativeOitWindow::observe_lit(bool compatible)noexcept{if(active&&compatible)lit=true;}
bool NativeOitWindow::can_insert()const noexcept{return !failed&&active&&lit&&candidates==1&&insertions==0;}
void NativeOitWindow::end(bool inserted)noexcept{
    if(!active){if(inserted)failed=true;return;}
    if(inserted&&can_insert())++insertions;else failed=true;
    active=false;lit=false;
}
bool NativeOitWindow::complete()const noexcept{return !failed&&!active&&candidates==1&&insertions==1;}
void NativeOitWindow::reset()noexcept{*this={};}
}
