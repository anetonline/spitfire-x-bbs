#include "ftn_external_native.hpp"

#include <algorithm>
#include <windows.h>
#include <sddl.h>
#include "sfx/platform/win32/storage_dacl_policy.hpp"

namespace sfx::platform::external_ftn::native {

struct File::State {
    std::filesystem::path path_;
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION before_{};
};

application::FtnExternalPathStyle path_style() {
    return application::FtnExternalPathStyle::canonical;
}

void require_installation_layout(const std::filesystem::path& root) {
    (void)root;
}

void directory(const std::filesystem::path& path,bool create){
    auto attributes=GetFileAttributesW(path.c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES&&create){require(GetLastError()==ERROR_FILE_NOT_FOUND||GetLastError()==ERROR_PATH_NOT_FOUND,"ftn_external_directory_unavailable");require(CreateDirectoryW(path.c_str(),nullptr)!=0||GetLastError()==ERROR_ALREADY_EXISTS,"ftn_external_directory_create_failed");attributes=GetFileAttributesW(path.c_str());}
    require(attributes!=INVALID_FILE_ATTRIBUTES&&(attributes&FILE_ATTRIBUTE_DIRECTORY)&&!(attributes&FILE_ATTRIBUTE_REPARSE_POINT),"ftn_external_directory_invalid");
}

void private_profile_root(const std::filesystem::path& root){
    require(win32::WindowsStorageDaclPolicy(win32::current_process_user_sid_string()).assess(root/"FTN",win32::StorageDaclObjectKind::directory).status.succeeded(),"ftn_external_ftn_folder_not_private");
}

void require_preparing_account() {
    // Sysop preparation owns the secret snapshot, including when a System mailer uses it.
    require(win32::current_process_user_sid_string() != L"S-1-5-18",
            "ftn_external_prepare_requires_sysop_account");
}

std::string recorder_command(std::string text) {
    std::string escaped;
    for (char c : text) {
        if (c == '/') escaped += "\\\\";
        else escaped += c;
    }
    return escaped;
}

File::File(const std::filesystem::path& path, bool create, bool writable, bool secret)
    : state_(std::make_unique<State>()) {
    state_->path_ = path;
        const auto owner=win32::current_process_user_sid_string();PSECURITY_DESCRIPTOR descriptor{};
        if(create&&secret){const auto sddl=L"O:"+owner+L"D:P(A;;FA;;;"+owner+L")(A;;FA;;;SY)(A;;FA;;;BA)";require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),SDDL_REVISION_1,&descriptor,nullptr)!=FALSE,"ftn_external_private_descriptor_failed");}
        SECURITY_ATTRIBUTES attributes{sizeof(attributes),descriptor,FALSE};
        state_->handle_=CreateFileW(path.c_str(),(create||writable)?(GENERIC_READ|GENERIC_WRITE):GENERIC_READ,FILE_SHARE_READ,descriptor?&attributes:nullptr,create?CREATE_NEW:OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
        if(descriptor)LocalFree(descriptor);
        require(state_->handle_!=INVALID_HANDLE_VALUE,"ftn_external_file_open_failed");
        if(secret&&!win32::WindowsStorageDaclPolicy(owner).assess(path,win32::StorageDaclObjectKind::file).status){CloseHandle(state_->handle_);state_->handle_=INVALID_HANDLE_VALUE;require(false,"ftn_external_profile_not_private");}
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(state_->handle_,&info)||(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||info.nNumberOfLinks!=1){CloseHandle(state_->handle_);state_->handle_=INVALID_HANDLE_VALUE;require(false,"ftn_external_file_invalid");}
        state_->before_=info;
}

File::~File() {
        if(state_->handle_!=INVALID_HANDLE_VALUE)CloseHandle(state_->handle_);
}

std::uint64_t File::size() const {
        return (static_cast<std::uint64_t>(state_->before_.nFileSizeHigh)<<32)|state_->before_.nFileSizeLow;
}

std::uint64_t File::timestamp() const {
        const auto value=(static_cast<std::uint64_t>(state_->before_.ftLastWriteTime.dwHighDateTime)<<32)|state_->before_.ftLastWriteTime.dwLowDateTime;
        require(value>=116444736000000000ULL,"ftn_external_file_time_invalid");return (value-116444736000000000ULL)/10000000;
}

std::size_t File::read(char* data, std::size_t capacity) {
        DWORD amount{};require(capacity<=65536&&ReadFile(state_->handle_,data,static_cast<DWORD>(capacity),&amount,nullptr),"ftn_external_file_read_failed");return amount;
}

void File::write(std::string_view bytes) {
    while (!bytes.empty()) {
        const auto length=std::min<std::size_t>(65536,bytes.size());
        DWORD amount{};require(WriteFile(state_->handle_,bytes.data(),static_cast<DWORD>(length),&amount,nullptr)&&amount,"ftn_external_file_write_failed");
        bytes.remove_prefix(static_cast<std::size_t>(amount));
    }
}
void File::flush() {
        require(FlushFileBuffers(state_->handle_)!=0,"ftn_external_file_flush_failed");
}

void File::verify() const {
        BY_HANDLE_FILE_INFORMATION after{};require(GetFileInformationByHandle(state_->handle_,&after)!=0&&after.dwVolumeSerialNumber==state_->before_.dwVolumeSerialNumber&&after.nFileIndexHigh==state_->before_.nFileIndexHigh&&after.nFileIndexLow==state_->before_.nFileIndexLow&&after.nFileSizeHigh==state_->before_.nFileSizeHigh&&after.nFileSizeLow==state_->before_.nFileSizeLow&&CompareFileTime(&after.ftLastWriteTime,&state_->before_.ftLastWriteTime)==0,"ftn_external_file_changed");
}


void flush_parent(const std::filesystem::path& path){
    (void)path; // MoveFileEx WRITE_THROUGH below supplies rename durability.
}

void reconcile_metadata_pair(const std::filesystem::path& path){
    (void)path;
}
void publish_metadata(const std::filesystem::path& stage, const std::filesystem::path& path,
                      const std::function<void(std::string_view)>& boundary) {
    require(MoveFileExW(stage.c_str(),path.c_str(),MOVEFILE_WRITE_THROUGH)!=0,"ftn_external_record_publish_failed");
    (void)boundary;
    flush_parent(path);
}

void rename_owned(const std::filesystem::path& from,const std::filesystem::path& to,bool replace){
    require(replace||!std::filesystem::exists(to),"ftn_external_publication_collision");
    require(MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_WRITE_THROUGH|(replace?MOVEFILE_REPLACE_EXISTING:0))!=0,"ftn_external_publication_rename_failed");
    flush_parent(to);
}
void remove_busy(const std::filesystem::path& path) {
    require(DeleteFileW(path.c_str())!=0,"ftn_external_busy_release_failed");
    flush_parent(path);
}

}
