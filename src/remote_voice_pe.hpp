#pragma once
#include "local_voice_pe_identity.hpp"
#include "native_owner_profile.hpp"
#include "remote_voice_contract.hpp"

namespace evrm::remote_voice {
// The MinHook targets and object reads depend on raw instructions. Decline
// just this feature if either the installed file or loaded code has drifted.
// A null result means success. Caller uniqueness is an offline proof:
// unknown native return addresses always forward at the detour.
template<class Read>
const char* remote_image_failure(const std::vector<std::uint8_t>& disk,std::uintptr_t base,Read read){
    IMAGE_DOS_HEADER dos{},loaded{};
    IMAGE_NT_HEADERS64 nt{},live{};
    if(!detail::disk_read(disk,0,dos)||dos.e_magic!=IMAGE_DOS_SIGNATURE||
       dos.e_lfanew<0||dos.e_lfanew>1024*1024||!detail::disk_read(disk,dos.e_lfanew,nt)||
       nt.Signature!=IMAGE_NT_SIGNATURE||nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64||
       nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC||
       nt.FileHeader.SizeOfOptionalHeader!=sizeof(IMAGE_OPTIONAL_HEADER64))return "disk-headers";
    if(!read(0,&loaded,sizeof loaded,false)||loaded.e_magic!=dos.e_magic||
       loaded.e_lfanew!=dos.e_lfanew||!read(dos.e_lfanew,&live,sizeof live,false))return "memory-headers";
    if(!detail::voice_pe_headers_match(nt,live,base))return "header-mismatch";
    if(!native_owner_profile::matches_image(nt.FileHeader.TimeDateStamp,nt.OptionalHeader.SizeOfImage))
        return "build-identity";
    const auto check=[&](const auto& pin,const char* file_error,const char* memory_error)->const char*{
        auto bytes=pin.bytes;
        if(!detail::disk_anchor(disk,dos.e_lfanew,nt,pin.rva,bytes.data(),bytes.size()))return file_error;
        if(!read(pin.rva,bytes.data(),bytes.size(),true)||bytes!=pin.bytes)return memory_error;
        return nullptr;
    };
    if(auto reason=check(decoder,"disk-decoder","memory-decoder"))return reason;
    if(auto reason=check(decoderCall,"disk-decoderCall","memory-decoderCall"))return reason;
    if(auto reason=check(receive,"disk-receive","memory-receive"))return reason;
    if(auto reason=check(receiveCall,"disk-receiveCall","memory-receiveCall"))return reason;
    if(auto reason=check(table,"disk-table","memory-table"))return reason;
    if(auto reason=check(stream,"disk-stream","memory-stream"))return reason;
    if(auto reason=check(output,"disk-output","memory-output"))return reason;
    if(auto reason=check(identity,"disk-identity","memory-identity"))return reason;
    return nullptr;
}
inline const char* source_identity(HMODULE module){
    if(!module)return "module";
    std::vector<std::uint8_t> disk;
    if(!detail::voice_disk_image(module,disk))return "disk-read";
    return remote_image_failure(disk,reinterpret_cast<std::uintptr_t>(module),
        [module](std::size_t rva,void* out,std::size_t size,bool code){
            return detail::image_read(module,rva,out,size,code);
        });
}
}
