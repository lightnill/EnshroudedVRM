#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include "device_features.hpp"
#include "runtime_log.hpp"
#include <cstdint>
#include <optional>
#include <set>
namespace evrm {
inline void log_submit_structure_once(VkStructureType type) noexcept {
    try {
        static thread_local std::optional<VkStructureType> last;
        if(last&&*last==type)return;
        static std::mutex mutex;
        static std::set<VkStructureType> seen;
        std::lock_guard<std::mutex> guard(mutex);
        if(seen.insert(type).second)log_event_lazy([&]{
            return "native-submit.pnext-observed sType="+std::to_string(type);
        });
        last=type;
    }catch(...){}
}
inline bool native_legacy_submit_supported(const VkSubmitInfo& s,bool* can_append_commands=nullptr) noexcept {
    if(can_append_commands)*can_append_commands=false;
    if(s.sType!=VK_STRUCTURE_TYPE_SUBMIT_INFO || s.commandBufferCount>512 ||
       (s.commandBufferCount && !s.pCommandBuffers) || s.waitSemaphoreCount>4096 || s.signalSemaphoreCount>4096 ||
       (s.waitSemaphoreCount && (!s.pWaitSemaphores || !s.pWaitDstStageMask)) || (s.signalSemaphoreCount && !s.pSignalSemaphores))return false;
    for(std::uint32_t i=0;i<s.waitSemaphoreCount;++i)
        if(!(s.pWaitDstStageMask[i]&(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)))return false;
    if(vulkan_chain_has_cycle(s.pNext))return false;
    bool append=true,seen_timeline=false,seen_group=false,seen_protected=false;
    for(auto* node=static_cast<const VkBaseInStructure*>(s.pNext);node;node=node->pNext){
        switch(node->sType){
        case VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO:{
            const auto& t=*reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(node);
            if(seen_timeline||t.waitSemaphoreValueCount!=s.waitSemaphoreCount||t.signalSemaphoreValueCount!=s.signalSemaphoreCount||
               (t.waitSemaphoreValueCount&&!t.pWaitSemaphoreValues)||(t.signalSemaphoreValueCount&&!t.pSignalSemaphoreValues))return false;
            seen_timeline=true;break;
        }
        case VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO:
            if(seen_protected||reinterpret_cast<const VkProtectedSubmitInfo*>(node)->protectedSubmit!=VK_FALSE)return false;
            seen_protected=true;break;
        case VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO:{
            const auto& g=*reinterpret_cast<const VkDeviceGroupSubmitInfo*>(node);
            if(seen_group||g.commandBufferCount!=s.commandBufferCount||g.waitSemaphoreCount!=s.waitSemaphoreCount||
               g.signalSemaphoreCount!=s.signalSemaphoreCount||(g.commandBufferCount&&!g.pCommandBufferDeviceMasks)||
               (g.waitSemaphoreCount&&!g.pWaitSemaphoreDeviceIndices)||(g.signalSemaphoreCount&&!g.pSignalSemaphoreDeviceIndices))return false;
            std::uint32_t devices=0;
            for(std::uint32_t i=0;i<g.commandBufferCount;++i){
                if(!g.pCommandBufferDeviceMasks[i])return false;
                devices|=g.pCommandBufferDeviceMasks[i];
            }
            for(std::uint32_t i=0;i<g.waitSemaphoreCount;++i){
                if(g.pWaitSemaphoreDeviceIndices[i]>=VK_MAX_DEVICE_GROUP_SIZE)return false;
                devices|=1u<<g.pWaitSemaphoreDeviceIndices[i];
            }
            for(std::uint32_t i=0;i<g.signalSemaphoreCount;++i){
                if(g.pSignalSemaphoreDeviceIndices[i]>=VK_MAX_DEVICE_GROUP_SIZE)return false;
                devices|=1u<<g.pSignalSemaphoreDeviceIndices[i];
            }
            if(devices&(devices-1))return false;
            // Every appended command would also need a new device-mask entry.
            seen_group=true;append=false;break;
        }
        default:
            // Forward opaque metadata unchanged. It may index the caller's commands.
            log_submit_structure_once(node->sType);append=false;break;
        }
    }
    if(can_append_commands)*can_append_commands=append;
    return true;
}
}
