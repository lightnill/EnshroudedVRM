#include "standalone_startup.hpp"
#include "standalone_files.hpp"
#include "standalone_package_members.hpp"
#include "standalone_shipped_members.hpp"
#include "native_owner_profile.hpp"
#include "sha256.hpp"
#include "../vendor/tinygltf/json.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <set>
#include <map>
#include <stdexcept>

namespace evrm {
struct RuntimePackageLease {std::vector<std::unique_ptr<detail::StandaloneFile>> files;};
namespace {
struct Declined {std::string reason;};
void startup_failure(std::string& out,const char* rule,const char* field="",const char* value="")noexcept {
    try { out.assign(rule).append(field).append(value); }
    catch(...) { out="out-of-memory"; }
}
struct LoadedBootstrap {
    HMODULE module=nullptr;
    ~LoadedBootstrap(){if(module)FreeLibrary(module);}
};
void need(bool good,const char* reason) {if(!good)throw Declined{reason};}
std::string hex(const detail::Sha256Digest& digest) {
    const char alphabet[]="0123456789abcdef";std::string output;output.reserve(64);
    for(const auto byte:digest){output+=alphabet[byte>>4];output+=alphabet[byte&15];}return output;
}
bool shallow(const std::string& data) {
    unsigned depth=0;bool string=false,escape=false;
    for(const char c:data) {
        if(string){if(escape)escape=false;else if(c=='\\')escape=true;else if(c=='"')string=false;}
        else if(c=='"')string=true;else if(c=='{' || c=='['){if(++depth>8)return false;}
        else if(c=='}' || c==']'){if(!depth)return false;--depth;}
    }
    return !string && !depth;
}
nlohmann::json manifest_json(const std::string& data) {
    need(shallow(data),"manifest-invalid");std::vector<std::set<std::string>> keys;bool duplicate=false;
    const auto parsed=nlohmann::json::parse(data,[&](int,nlohmann::json::parse_event_t event,nlohmann::json& value){
        if(event==nlohmann::json::parse_event_t::object_start)keys.emplace_back();
        else if(event==nlohmann::json::parse_event_t::key){if(keys.empty() || !keys.back().insert(value.get<std::string>()).second)duplicate=true;}
        else if(event==nlohmann::json::parse_event_t::object_end && !keys.empty())keys.pop_back();
        return true;
    },false);
    need(!duplicate && parsed.is_object(),"manifest-invalid");return parsed;
}
bool same_runtime_location(const std::filesystem::path& a,const std::filesystem::path& b) {
    if(detail::same_standalone_path(a,b))return true;
    try{
        detail::StandaloneFile first(a,false,detail::StandaloneReadPolicy::ImmutablePackage);
        detail::StandaloneFile second(b,false,detail::StandaloneReadPolicy::ImmutablePackage);
        return detail::same_standalone_path(first.path(),second.path());
    }catch(...){return false;}
}
bool prepare_state(RuntimeStartupContext& context,RuntimePackageLease& lease) {
    auto directory=detail::ensure_runtime_directory(context.state_directory);
    auto held=std::make_unique<detail::StandaloneFile>(directory->path(),true);
    context.state_directory=held->path();
    context.log_path=context.state_directory/L"runtime.log";
    lease.files.push_back(std::move(held));
    const auto probe=context.state_directory/(L".write-check-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    const auto file=CreateFileW(probe.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(file==INVALID_HANDLE_VALUE)return false;
    CloseHandle(file);return true;
}
}
RuntimeStartupContext evaluate_runtime_startup(const RuntimeStartupInput& input,const NativeOwnerImage* owner)noexcept {
    RuntimeStartupContext result;const auto begin=std::chrono::steady_clock::now();
    const char* stage="host-identification";
    std::string file_label;
    try {
        if(input.disabled){result.reason="disabled";return result;}
        if(!detail::same_standalone_path(input.executable_path.filename(),L"enshrouded.exe")){result.reason="other-process";return result;}
        result.status=RuntimeStartupStatus::Declined;
        if(!input.user_data_directory.empty()) {
            result.state_directory=input.user_data_directory/L"EnshroudedVRM/State";
            result.log_path=result.state_directory/L"runtime.log";
        }
        result.game_directory=input.executable_path.parent_path();result.mod_directory=result.game_directory/L"EnshroudedVRM";
        result.runtime_directory=result.mod_directory/L"Runtime";
        const bool installed_runtime=same_runtime_location(input.module_path,result.runtime_directory/L"enshrouded_vrm_runtime.dll");
        if(!owner || owner->base<0x10000 || (owner->base&0xffff) || owner->base>=0x800000000000ULL ||
           owner->size!=native_owner_profile::image_size || owner->timestamp!=native_owner_profile::image_timestamp) {
            // An unrelated renamed process that loaded a layer from elsewhere must
            // leave the installed game's current log and rotation history alone.
            if(!installed_runtime) {result.state_directory.clear();result.log_path.clear();}
            std::string reason="unsupported-game";
            if(owner && (owner->base||owner->size||owner->timestamp))reason+=native_image_observation(owner->size,owner->timestamp);
            throw Declined{std::move(reason)};
        }
        result.diagnostic_owner_verified=true;
        if(owner->steam_build_id!=native_owner_profile::steam_build_id)
            result.steam_build_warning="standalone.steam-build expected="+std::to_string(native_owner_profile::steam_build_id)+
                " observed="+(owner->steam_build_id?std::to_string(owner->steam_build_id):"unavailable");
        stage="package-layout";
        need(installed_runtime,"package-layout");
        auto lease=std::make_shared<RuntimePackageLease>();
        auto game=std::make_unique<detail::StandaloneFile>(result.game_directory,true);
        result.game_directory=game->path();lease->files.push_back(std::move(game));
        std::map<std::filesystem::path,std::filesystem::path> directories;
        const auto lock_directory=[&](const std::filesystem::path& relative){
            std::filesystem::path key,resolved=result.game_directory;
            for(const auto& component:relative){
                key/=component;
                const auto existing=directories.find(key);
                if(existing!=directories.end()){resolved=existing->second;continue;}
                file_label=key.generic_u8string();
                auto held=std::make_unique<detail::StandaloneFile>(resolved/component,true);
                resolved=held->path();directories.emplace(key,resolved);lease->files.push_back(std::move(held));
            }
            return resolved;
        };
        result.mod_directory=lock_directory(L"EnshroudedVRM");
        stage="manifest";
        file_label="EnshroudedVRM/release-manifest.json";
        auto manifest=std::make_unique<detail::StandaloneFile>(result.mod_directory/L"release-manifest.json",false,detail::StandaloneReadPolicy::ImmutablePackage);
        const auto json=manifest_json(manifest->read(64*1024));lease->files.push_back(std::move(manifest));
        need(json.value("schema","")=="enshrouded-vrm-standalone-v1","manifest-build");
        need(json.at("version").is_string(),"manifest-invalid");
        result.version=json.at("version").get<std::string>();
        need(!result.version.empty() && result.version.size()<=64 && std::all_of(result.version.begin(),result.version.end(),[](unsigned char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-'||c=='_';}),"manifest-version");
        const auto& files=json.at("files");
        need(files.is_array() && files.size()>=std::size(standalone_package_members) &&
             files.size()<=std::size(standalone_package_members)+std::size(standalone_shipped_members),"manifest-members");
        auto bootstrap_path=result.game_directory/L"dinput8.dll";
        const auto alias=result.game_directory/L"EnshroudedVRM.dll";LoadedBootstrap loaded;
        // A chained bootstrap is validated under its approved, actually mapped
        // root alias. An unused on-disk alias cannot replace the direct member.
        const auto requested_alias=input.executable_path.parent_path()/L"EnshroudedVRM.dll";
        if(GetModuleHandleExW(0,alias.c_str(),&loaded.module) ||
           (!detail::same_standalone_path(alias,requested_alias) && GetModuleHandleExW(0,requested_alias.c_str(),&loaded.module))) {
            std::array<wchar_t,32768> mapped{};
            const auto count=GetModuleFileNameW(loaded.module,mapped.data(),DWORD(mapped.size()));
            need(count && count<mapped.size() && same_runtime_location(mapped.data(),alias),"bootstrap-layout");
            bootstrap_path=alias;
        }
        stage="package-member";
        std::set<std::string> seen;
        for(const auto& entry:files) {
            need(entry.is_object() && entry.size()==2 && entry.at("path").is_string() && entry.at("sha256").is_string(),"manifest-members");
            const auto name=entry.at("path").get<std::string>(),digest=entry.at("sha256").get<std::string>();
            need(seen.insert(name).second,"manifest-members");
            // A manifest may list current shipped-only members. Only mandatory members require runtime verification.
            if(std::find(std::begin(standalone_shipped_members),std::end(standalone_shipped_members),name)!=std::end(standalone_shipped_members))continue;
            need(std::find(std::begin(standalone_package_members),std::end(standalone_package_members),name)!=std::end(standalone_package_members),"manifest-members");
            need(digest.size()==64 && std::all_of(digest.begin(),digest.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');}),"manifest-digest");
            const auto relative=std::filesystem::u8path(name);
            const auto path=name=="dinput8.dll"?bootstrap_path:lock_directory(relative.parent_path())/relative.filename();
            file_label=name=="dinput8.dll"?bootstrap_path.filename().generic_u8string():name;
            auto file=std::make_unique<detail::StandaloneFile>(path,false,detail::StandaloneReadPolicy::ImmutablePackage);const auto bytes=file->read(64*1024*1024);
            need(result.hashed_bytes<=128*1024*1024-bytes.size(),"package-size");
            if(hex(detail::sha256(bytes.data(),bytes.size()))!=digest)throw Declined{"member-hash-mismatch file="+file_label};
            if(name=="EnshroudedVRM/Runtime/enshrouded_vrm_runtime.dll"){
                need(same_runtime_location(file->path(),input.module_path),"package-layout");
                result.runtime_sha256=digest;
            }
            result.hashed_bytes+=bytes.size();++result.verified_files;lease->files.push_back(std::move(file));
        }
        need(result.verified_files==std::size(standalone_package_members),"manifest-members");
        stage="settings";
        result.owner=*owner;
        result.runtime_directory=lock_directory(L"EnshroudedVRM/Runtime");
        result.shaders_directory=lock_directory(L"EnshroudedVRM/Runtime/shaders");
        const auto compatibility=lock_directory(L"EnshroudedVRM/Compatibility");
        result.profile_path=compatibility/L"profile.json";result.catalog_path=compatibility/L"catalog.json";
        result.avatars_directory=result.mod_directory/L"Avatars";
        if(GetFileAttributesW(result.avatars_directory.c_str())!=INVALID_FILE_ATTRIBUTES)
            try{result.avatars_directory=lock_directory(L"EnshroudedVRM/Avatars");}catch(const detail::StandaloneFileError&){}
        if(!result.state_directory.empty()) {
            try {result.state_writable=prepare_state(result,*lease);}catch(...){result.state_writable=false;}
            if(result.state_writable)result.imports=migrate_standalone_settings(result.mod_directory/L"State",result.state_directory);
            result.capture_directory=result.state_directory/L"capture-cache";
        }
        result.lease=std::move(lease);
        result.reason=result.state_writable?"ready":"ready-settings-unavailable";result.status=RuntimeStartupStatus::Ready;
    }catch(Declined& error){result.reason.swap(error.reason);}
    catch(const detail::StandaloneFileError& error){startup_failure(result.reason,error.what()," file=",file_label.c_str());}
    catch(const nlohmann::json::exception&){startup_failure(result.reason,"manifest-invalid");}
    catch(const std::bad_alloc&){result.reason="out-of-memory";}
    catch(...){startup_failure(result.reason,"startup-exception"," stage=",stage);}
    if(!result.ready()) {
        result.status=RuntimeStartupStatus::Declined;
        result.lease.reset();
        result.owner={};
    }
    result.validation_microseconds=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
    return result;
}
}
