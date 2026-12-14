#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "runtime_file_path.hpp"
#include <memory>
#include <filesystem>
#include <string>
#include <stdexcept>

namespace evrm::detail {
bool same_standalone_path(const std::filesystem::path&,const std::filesystem::path&);
bool local_standalone_path(const std::filesystem::path&,bool allow_missing=false);
// Read-only handle retains identity and denies writes/deletion. No contents stay
// cached in this owner after startup hashing. Never used under loader lock.
enum class StandaloneReadPolicy { UniqueFile, ImmutablePackage };
class StandaloneFile {
public:
    // ImmutablePackage permits hardlinks while retaining the checked path's
    // read lock. Startup validates package contents. The Kiln input adapter
    // verifies and pins the already-mapped provider at its expected path.
    // User state and standalone diagnostic reads use UniqueFile.
    explicit StandaloneFile(const std::filesystem::path&,bool directory=false,
                            StandaloneReadPolicy=StandaloneReadPolicy::UniqueFile);
    ~StandaloneFile();
    StandaloneFile(const StandaloneFile&)=delete;
    StandaloneFile& operator=(const StandaloneFile&)=delete;
    const std::filesystem::path& path()const noexcept{return path_;}
    std::string read(std::size_t limit)const;
    std::string tail(std::size_t limit)const;
private:
    std::filesystem::path path_;
    std::unique_ptr<RuntimeDirectory> directory_;
    HANDLE handle_=INVALID_HANDLE_VALUE;
};
}
