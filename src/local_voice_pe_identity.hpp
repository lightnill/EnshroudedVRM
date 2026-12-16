#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <limits>
#include <vector>

namespace evrm::detail {
struct VoiceFile {
    HANDLE value=INVALID_HANDLE_VALUE;
    ~VoiceFile(){if(value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
};
inline bool voice_disk_image(HMODULE module,std::vector<std::uint8_t>& bytes){
    wchar_t executable[32768]{};
    const auto length=GetModuleFileNameW(module,executable,32768);
    if(!length||length>=32768)return false;
    VoiceFile file{CreateFileW(executable,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    BY_HANDLE_FILE_INFORMATION file_info{};LARGE_INTEGER size{};
    if(file.value==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(file.value,&file_info)||
        (file_info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||
        !GetFileSizeEx(file.value,&size)||size.QuadPart<static_cast<LONGLONG>(sizeof(IMAGE_NT_HEADERS64))||size.QuadPart>128*1024*1024)return false;
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read=0;
    if(!ReadFile(file.value,bytes.data(),static_cast<DWORD>(bytes.size()),&read,nullptr)||read!=bytes.size())return false;
    return true;
}
inline bool image_read(HMODULE module,std::size_t rva,void* output,std::size_t size,bool executable=false){
    const auto base=reinterpret_cast<std::uintptr_t>(module);
    if(rva>std::numeric_limits<std::uintptr_t>::max()-base||
        size>std::numeric_limits<std::uintptr_t>::max()-(base+rva))return false;
    const auto address=base+rva,end=address+size;
    for(auto at=address;at<end;){
        MEMORY_BASIC_INFORMATION memory{};
        if(!VirtualQuery(reinterpret_cast<const void*>(at),&memory,sizeof memory)||
            memory.AllocationBase!=module||memory.State!=MEM_COMMIT||memory.Type!=MEM_IMAGE||
            (memory.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
        const auto protection=memory.Protect&0xff;
        const bool readable=protection==PAGE_READONLY||protection==PAGE_READWRITE||protection==PAGE_WRITECOPY||
            protection==PAGE_EXECUTE_READ||protection==PAGE_EXECUTE_READWRITE||protection==PAGE_EXECUTE_WRITECOPY;
        if(!readable||(executable&&protection!=PAGE_EXECUTE_READ&&protection!=PAGE_EXECUTE_READWRITE&&
            protection!=PAGE_EXECUTE_WRITECOPY))return false;
        const auto region_end=reinterpret_cast<std::uintptr_t>(memory.BaseAddress)+memory.RegionSize;
        if(region_end<=at)return false;
        at=std::min(end,region_end);
    }
    SIZE_T copied=0;
    return ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(address),output,size,&copied)&&copied==size;
}
template<class T> bool disk_read(const std::vector<std::uint8_t>& bytes,std::size_t offset,T& value){
    if(offset>bytes.size()||sizeof value>bytes.size()-offset)return false;
    std::memcpy(&value,bytes.data()+offset,sizeof value);return true;
}
inline bool disk_anchor(const std::vector<std::uint8_t>& bytes,std::size_t nt_offset,const IMAGE_NT_HEADERS64& nt,
    std::uint32_t rva,const std::uint8_t* expected,std::size_t size){
    const auto sections=nt_offset+offsetof(IMAGE_NT_HEADERS64,OptionalHeader)+nt.FileHeader.SizeOfOptionalHeader;
    if(nt.FileHeader.NumberOfSections>96)return false;
    for(unsigned n=0;n<nt.FileHeader.NumberOfSections;++n){
        IMAGE_SECTION_HEADER section{};
        if(!disk_read(bytes,sections+n*sizeof section,section))return false;
        if(rva<section.VirtualAddress)continue;
        const auto relative=std::uint64_t(rva)-section.VirtualAddress;
        if(relative>section.SizeOfRawData||size>section.SizeOfRawData-relative)continue;
        const auto offset=std::uint64_t(section.PointerToRawData)+relative;
        return (section.Characteristics&IMAGE_SCN_MEM_EXECUTE)&&offset<=bytes.size()&&size<=bytes.size()-offset&&
            std::memcmp(bytes.data()+offset,expected,size)==0;
    }
    return false;
}
inline bool voice_pe_headers_match(const IMAGE_NT_HEADERS64& disk,const IMAGE_NT_HEADERS64& loaded,std::uintptr_t actual_base)noexcept {
    if(!actual_base||(loaded.OptionalHeader.ImageBase!=disk.OptionalHeader.ImageBase&&
        loaded.OptionalHeader.ImageBase!=actual_base))return false;
    // Match the existing native-owner guard: normalize only a trusted load base
    // in this local copy. File hashes, other header bytes and code stay exact.
    auto normalized=loaded;
    normalized.OptionalHeader.ImageBase=disk.OptionalHeader.ImageBase;
    return std::memcmp(&disk,&normalized,sizeof disk)==0;
}
}
