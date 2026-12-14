#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <array>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace evrm::detail {
class StandaloneFileError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

inline bool runtime_drive_path(std::wstring_view name) noexcept {
    return name.size()>=3 && ((name[0]>=L'A' && name[0]<=L'Z') || (name[0]>=L'a' && name[0]<=L'z')) &&
        name[1]==L':' && (name[2]==L'\\' || name[2]==L'/');
}
// Supported inputs have an absolute drive root or an extended UNC/volume prefix.
inline constexpr char runtime_path_form_rule[]="path-requires-drive-root-or-extended-unc-or-volume";
inline bool runtime_path_form(const std::filesystem::path& path) {
    const auto& n=path.native();
    return n.size()<32768 && n.find(L'\0')==n.npos && (runtime_drive_path(n) ||
        n.compare(0,8,L"\\\\?\\UNC\\")==0 || n.compare(0,11,L"\\\\?\\Volume{")==0 ||
        (n.compare(0,4,L"\\\\?\\")==0 && runtime_drive_path(n.substr(4))));
}
// A selected mapped drive can produce a canonical UNC identity. Resolving
// a local drive or volume alias into a share does not select that share.
inline bool runtime_avatar_target_allowed(const std::filesystem::path& selected,const std::filesystem::path& target,
                                         decltype(&GetDriveTypeW) drive_type=GetDriveTypeW) {
    constexpr std::wstring_view unc=L"\\\\?\\UNC\\";
    const std::wstring_view destination=target.native();
    if(destination.substr(0,unc.size())!=unc)return true;
    std::wstring_view source=selected.native();
    if(source.substr(0,unc.size())==unc)return true;
    if(source.substr(0,4)==L"\\\\?\\")source.remove_prefix(4);
    if(!runtime_drive_path(source))return false; // Includes local Volume{GUID} identities.
    const wchar_t root[]={source[0],L':',L'\\',0};
    return drive_type(root)==DRIVE_REMOTE;
}
inline std::filesystem::path runtime_handle_path(HANDLE handle) {
    std::array<wchar_t,32768> name{};
    auto count=GetFinalPathNameByHandleW(handle,name.data(),DWORD(name.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    if(!count)count=GetFinalPathNameByHandleW(handle,name.data(),DWORD(name.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_GUID);
    if(!count || count>=name.size())throw StandaloneFileError("file-final-path-unavailable");
    std::wstring final(name.data(),count);
    if(final.compare(0,4,L"\\\\?\\")==0 && runtime_drive_path(final.substr(4)) && count<MAX_PATH)
        final.erase(0,4);
    if(!runtime_path_form(final))throw StandaloneFileError("file-final-path-unavailable");
    return final;
}
inline bool runtime_regular_handle(HANDLE handle,bool unique) noexcept {
    BY_HANDLE_FILE_INFORMATION info{};
    return handle!=INVALID_HANDLE_VALUE && GetFileType(handle)==FILE_TYPE_DISK &&
        GetFileInformationByHandle(handle,&info) && !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
        (!unique || info.nNumberOfLinks==1);
}

// Adopt the target returned by the directory handle. A later change to the
// requested junction or drive mapping cannot redirect a child name built here.
class RuntimeDirectory {
public:
    explicit RuntimeDirectory(const std::filesystem::path& requested,DWORD sharing=FILE_SHARE_READ|FILE_SHARE_WRITE) {
        if(!runtime_path_form(requested))throw StandaloneFileError(runtime_path_form_rule);
        handle_=CreateFileW(requested.c_str(),FILE_READ_ATTRIBUTES,sharing,
                            nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
        if(handle_==INVALID_HANDLE_VALUE) {
            const auto error=GetLastError();
            throw StandaloneFileError(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND?"path-not-found":"file-open-failed");
        }
        try {
            BY_HANDLE_FILE_INFORMATION info{};
            if(GetFileType(handle_)!=FILE_TYPE_DISK || !GetFileInformationByHandle(handle_,&info) ||
               !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY))throw StandaloneFileError("file-type-mismatch");
            path_=runtime_handle_path(handle_);
        }catch(...){CloseHandle(handle_);throw;}
    }
    ~RuntimeDirectory(){CloseHandle(handle_);}
    RuntimeDirectory(const RuntimeDirectory&)=delete;
    RuntimeDirectory& operator=(const RuntimeDirectory&)=delete;
    const std::filesystem::path& path()const noexcept{return path_;}
private:
    HANDLE handle_=INVALID_HANDLE_VALUE;
    std::filesystem::path path_;
};
inline std::unique_ptr<RuntimeDirectory> ensure_runtime_directory(const std::filesystem::path& path) {
    try{return std::make_unique<RuntimeDirectory>(path);}
    catch(const StandaloneFileError& error){
        if(std::string_view(error.what())!="path-not-found" || path==path.root_path())throw;
    }
    auto parent=ensure_runtime_directory(path.parent_path());
    const auto child=parent->path()/path.filename();
    if(!CreateDirectoryW(child.c_str(),nullptr) && GetLastError()!=ERROR_ALREADY_EXISTS)
        throw StandaloneFileError("directory-create-failed");
    return std::make_unique<RuntimeDirectory>(child);
}
// Settings APIs historically accept relative names as well as selected absolute
// paths. Resolve them once before locking the directory for the entire operation.
inline std::filesystem::path runtime_settings_parent(const std::filesystem::path& path) {
    if(path.empty())throw StandaloneFileError("path-not-found");
    return (path.is_absolute()?path:std::filesystem::absolute(path)).parent_path();
}
inline bool runtime_file_status(const std::filesystem::path& path,bool& missing,bool unique=false) {
    missing=false;
    const auto handle=CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                  nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    if(handle==INVALID_HANDLE_VALUE){
        const auto error=GetLastError();
        missing=error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND;
        return missing;
    }
    const bool valid=runtime_regular_handle(handle,unique);
    CloseHandle(handle);
    return valid;
}
}
