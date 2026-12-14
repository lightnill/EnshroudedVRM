#include "standalone_files.hpp"
#include <array>
#include <stdexcept>

namespace evrm::detail {
namespace {
void need(bool valid,const char* rule) { if(!valid)throw StandaloneFileError(rule); }
}
bool same_standalone_path(const std::filesystem::path& left,const std::filesystem::path& right) {
    const auto a=left.lexically_normal().wstring(),b=right.lexically_normal().wstring();
    return a.size()<32768 && b.size()<32768 && a.size()==b.size() &&
        CompareStringOrdinal(a.data(),int(a.size()),b.data(),int(b.size()),TRUE)==CSTR_EQUAL;
}
bool local_standalone_path(const std::filesystem::path& path,bool allow_missing) {
    try{
        if(!runtime_path_form(path))return false;
        const auto attributes=GetFileAttributesW(path.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES){
            const auto error=GetLastError();
            if(!allow_missing || (error!=ERROR_FILE_NOT_FOUND && error!=ERROR_PATH_NOT_FOUND))return false;
            const auto parent=path.parent_path();
            return parent!=path && local_standalone_path(parent,true);
        }
        if(attributes&FILE_ATTRIBUTE_DIRECTORY){RuntimeDirectory directory(path);return true;}
        bool missing=false;return runtime_file_status(path,missing) && !missing;
    }catch(...){return false;}
}
StandaloneFile::StandaloneFile(const std::filesystem::path& requested,bool directory,StandaloneReadPolicy policy) {
    if(directory){
        directory_=std::make_unique<RuntimeDirectory>(requested,FILE_SHARE_READ);
        path_=directory_->path();
        return;
    }
    need(runtime_path_form(requested),runtime_path_form_rule);
    handle_=CreateFileW(requested.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if(handle_==INVALID_HANDLE_VALUE){
        const auto error=GetLastError();
        throw StandaloneFileError(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND?"path-not-found":"file-open-failed");
    }
    try{
        BY_HANDLE_FILE_INFORMATION info{};
        need(GetFileInformationByHandle(handle_,&info)!=FALSE,"file-attributes-unavailable");
        need(GetFileType(handle_)==FILE_TYPE_DISK,"file-not-disk");
        need(!(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT),"file-reparse-point");
        need(!(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY),"file-type-mismatch");
        need(policy==StandaloneReadPolicy::ImmutablePackage||info.nNumberOfLinks==1,"file-multiple-links");
        path_=runtime_handle_path(handle_);
    }catch(...){CloseHandle(handle_);handle_=INVALID_HANDLE_VALUE;throw;}
}
StandaloneFile::~StandaloneFile(){if(handle_!=INVALID_HANDLE_VALUE)CloseHandle(handle_);}
std::string StandaloneFile::read(std::size_t limit)const {
    LARGE_INTEGER length{},zero{};need(GetFileSizeEx(handle_,&length)!=FALSE,"file-size-unavailable");
    need(length.QuadPart>0 && std::uint64_t(length.QuadPart)<=limit,"file-size-out-of-range");
    need(SetFilePointerEx(handle_,zero,nullptr,FILE_BEGIN)!=FALSE,"file-seek-failed");std::string bytes(std::size_t(length.QuadPart),'\0');
    for(std::size_t at=0;at<bytes.size();) {
        const auto wanted=DWORD(std::min<std::size_t>(65536,bytes.size()-at));DWORD count=0;
        need(ReadFile(handle_,bytes.data()+at,wanted,&count,nullptr) && count==wanted,"file-read-incomplete");at+=count;
    }
    char extra=0;DWORD count=0;need(ReadFile(handle_,&extra,1,&count,nullptr) && count==0,"file-end-check-failed");return bytes;
}
std::string StandaloneFile::tail(std::size_t limit)const {
    LARGE_INTEGER length{};need(GetFileSizeEx(handle_,&length) && length.QuadPart>=0,"file-size-unavailable");
    const auto count=std::min<std::uint64_t>(std::uint64_t(length.QuadPart),limit);
    LARGE_INTEGER start{};start.QuadPart=length.QuadPart-static_cast<LONGLONG>(count);
    need(SetFilePointerEx(handle_,start,nullptr,FILE_BEGIN)!=FALSE,"file-seek-failed");std::string bytes(static_cast<std::size_t>(count),'\0');DWORD read=0;
    need(count<=MAXDWORD && ReadFile(handle_,bytes.data(),DWORD(count),&read,nullptr) && read==count,"file-read-incomplete");return bytes;
}
}
