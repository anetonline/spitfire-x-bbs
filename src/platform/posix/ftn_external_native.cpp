#include "ftn_external_native.hpp"

#include <algorithm>
#include "sfx/platform/linux/installation_layout.hpp"

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sfx::platform::external_ftn::native {

struct File::State {
    std::filesystem::path path_;
    int fd_ = -1;
    struct stat before_{};
};

application::FtnExternalPathStyle path_style() {
    return application::FtnExternalPathStyle::linux_lowercase_v1;
}

void require_installation_layout(const std::filesystem::path& root) {
    linux_host::layout::require_current(root);
}

void directory(const std::filesystem::path& path,bool create){
    struct stat st{};
    if(lstat(path.c_str(),&st)!=0&&create){require(errno==ENOENT,"ftn_external_directory_unavailable");require(mkdir(path.c_str(),0700)==0||errno==EEXIST,"ftn_external_directory_create_failed");}
    require(lstat(path.c_str(),&st)==0&&S_ISDIR(st.st_mode)&&st.st_uid==geteuid()&&(st.st_mode&0022)==0,"ftn_external_directory_invalid");
}

void private_profile_root(const std::filesystem::path& root){
    struct stat state{};require(lstat((root/"ftn").c_str(),&state)==0&&S_ISDIR(state.st_mode)&&state.st_uid==geteuid()&&(state.st_mode&0077)==0,"ftn_external_ftn_folder_not_private");
}

void require_preparing_account() {
}

std::string recorder_command(std::string text) {
    return text;
}

File::File(const std::filesystem::path& path, bool create, bool writable, bool secret)
    : state_(std::make_unique<State>()) {
    state_->path_ = path;
        state_->fd_=open(path.c_str(),(create?(O_RDWR|O_CREAT|O_EXCL):(writable?O_RDWR:O_RDONLY))|O_CLOEXEC|O_NOFOLLOW,0600);
        require(state_->fd_>=0,"ftn_external_file_open_failed");
        if(fstat(state_->fd_,&state_->before_)!=0||!S_ISREG(state_->before_.st_mode)||state_->before_.st_uid!=geteuid()||state_->before_.st_nlink!=1||(state_->before_.st_mode&0022)!=0){close(state_->fd_);state_->fd_=-1;require(false,"ftn_external_file_invalid");}
        if(secret&&(state_->before_.st_mode&0077)!=0){close(state_->fd_);state_->fd_=-1;require(false,"ftn_external_profile_not_private");}
}

File::~File() {
        if(state_->fd_>=0)close(state_->fd_);
}

std::uint64_t File::size() const {
        require(state_->before_.st_size>=0,"ftn_external_file_size_invalid");return static_cast<std::uint64_t>(state_->before_.st_size);
}

std::uint64_t File::timestamp() const {
        require(state_->before_.st_mtime>=0,"ftn_external_file_time_invalid");return static_cast<std::uint64_t>(state_->before_.st_mtime);
}

std::size_t File::read(char* data, std::size_t capacity) {
        ssize_t amount;do{amount=::read(state_->fd_,data,capacity);}while(amount<0&&errno==EINTR);
        require(amount>=0,"ftn_external_file_read_failed");return static_cast<std::size_t>(amount);
}

void File::write(std::string_view bytes) {
    while (!bytes.empty()) {
        const auto length=std::min<std::size_t>(65536,bytes.size());
        ssize_t amount;do{amount=::write(state_->fd_,bytes.data(),length);}while(amount<0&&errno==EINTR);require(amount>0,"ftn_external_file_write_failed");
        bytes.remove_prefix(static_cast<std::size_t>(amount));
    }
}
void File::flush() {
        require(fsync(state_->fd_)==0,"ftn_external_file_flush_failed");
}

void File::verify() const {
        struct stat after{},named{};require(fstat(state_->fd_,&after)==0&&lstat(state_->path_.c_str(),&named)==0&&after.st_dev==state_->before_.st_dev&&after.st_ino==state_->before_.st_ino&&named.st_dev==state_->before_.st_dev&&named.st_ino==state_->before_.st_ino&&after.st_size==state_->before_.st_size&&after.st_mtim.tv_sec==state_->before_.st_mtim.tv_sec&&after.st_mtim.tv_nsec==state_->before_.st_mtim.tv_nsec&&after.st_ctim.tv_sec==state_->before_.st_ctim.tv_sec&&after.st_ctim.tv_nsec==state_->before_.st_ctim.tv_nsec,"ftn_external_file_changed");
}


void flush_parent(const std::filesystem::path& path){
    const int fd=open(path.parent_path().c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);require(fd>=0,"ftn_external_parent_open_failed");const int rc=fsync(fd);close(fd);require(rc==0,"ftn_external_parent_flush_failed");
}

void reconcile_metadata_pair(const std::filesystem::path& path){
    struct stat published{},stage{};const auto temporary=std::filesystem::path(path.string()+".tmp");
    if(lstat(path.c_str(),&published)!=0||published.st_nlink!=2)return;
    require(S_ISREG(published.st_mode)&&published.st_uid==geteuid()&&(published.st_mode&0022)==0&&published.st_size>=0&&published.st_size<=65536&&
        lstat(temporary.c_str(),&stage)==0&&S_ISREG(stage.st_mode)&&stage.st_dev==published.st_dev&&stage.st_ino==published.st_ino&&stage.st_nlink==2,"ftn_external_metadata_links_conflict");
    const int fd=open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);require(fd>=0,"ftn_external_metadata_reconcile_failed");
    struct stat held{},current{},named{};const bool exact=fstat(fd,&held)==0&&held.st_dev==published.st_dev&&held.st_ino==published.st_ino&&held.st_nlink==2&&lstat(temporary.c_str(),&current)==0&&current.st_dev==held.st_dev&&current.st_ino==held.st_ino&&lstat(path.c_str(),&named)==0&&named.st_dev==held.st_dev&&named.st_ino==held.st_ino;
    if(!exact){close(fd);require(false,"ftn_external_metadata_reconcile_changed");}
    const int rc=unlink(temporary.c_str());const bool removed=rc==0||errno==ENOENT;
    const bool single=fstat(fd,&held)==0&&held.st_nlink==1;close(fd);
    require(removed&&single,"ftn_external_metadata_reconcile_failed");flush_parent(path);
}
void publish_metadata(const std::filesystem::path& stage, const std::filesystem::path& path,
                      const std::function<void(std::string_view)>& boundary) {
    require(link(stage.c_str(),path.c_str())==0,"ftn_external_record_publish_failed");flush_parent(path);
    if(boundary)boundary("after-link-before-stage-unlink");
    require(unlink(stage.c_str())==0||errno==ENOENT,"ftn_external_record_stage_retained");
    (void)boundary;
    flush_parent(path);
}

void rename_owned(const std::filesystem::path& from,const std::filesystem::path& to,bool replace){
    require(replace||!std::filesystem::exists(to),"ftn_external_publication_collision");
    // The caller holds this link's exclusive BSO busy file. Copy names are
    // unique to its database-owned job; only this publisher writes this pool.
    require(rename(from.c_str(),to.c_str())==0,"ftn_external_publication_rename_failed");
    flush_parent(to);
}
void remove_busy(const std::filesystem::path& path) {
    require(unlink(path.c_str())==0,"ftn_external_busy_release_failed");
    flush_parent(path);
}

}
