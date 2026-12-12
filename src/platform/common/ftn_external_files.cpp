#include "ftn_external_files.hpp"
#include <sodium.h>
#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <stdexcept>
#include "ftn_external_native.hpp"

namespace sfx::platform::external_ftn {
namespace {
namespace app=application;
using native::File;
using native::require;
using native::flush_parent;
const auto path_style = native::path_style();
std::string native_relative(std::string_view value){return app::ftn_external_physical_path(value,path_style);}
std::string canonical_relative(std::string_view value){
    // Existing host APIs and persisted records use this canonical namespace.
    // Native hook arguments are translated back before serializing a record.
    if(value.rfind("FTN/External/",0)==0)return std::string(value);
    return app::ftn_external_canonical_path(value,path_style);
}
std::string token(const app::Identifier128& id){std::string s;for(auto b:id.bytes){s+="0123456789abcdef"[b>>4];s+="0123456789abcdef"[b&15];}return s;}
std::filesystem::path checked(const std::filesystem::path& root,std::string_view relative,bool parents=false){
    native::require_installation_layout(root);
    const auto canonical=canonical_relative(relative);relative=canonical;
    require(root.is_absolute()&&root.lexically_normal()==root&&root!=root.root_path(),"ftn_external_root_invalid");
    require(app::valid_ftn_external_path(relative)&&relative.rfind("FTN/External/",0)==0,"ftn_external_path_invalid");
    native::directory(root,false);native::directory(root/(path_style==app::FtnExternalPathStyle::canonical?"FTN":"ftn"),false);
    const auto physical=native_relative(relative);require(!physical.empty(),"ftn_external_native_path_invalid");
    const auto path=root/std::filesystem::u8path(physical);auto current=root;
    const auto rel=path.parent_path().lexically_relative(root);
    for(const auto& part:rel){current/=part;native::directory(current,parents);}
    return path;
}
app::FtnDigest hash_file(File& file,const std::function<void(std::string_view)>& consume={},const std::function<bool()>& running={}){
    require(file.size()<=app::kFtnTransferMaximumBytes,"ftn_external_file_too_large");
    crypto_hash_sha256_state state{};crypto_hash_sha256_init(&state);std::array<char,16384> buffer{};std::uint64_t total{};
    for(;;){require(!running||running(),"ftn_external_cancelled");const auto n=file.read(buffer.data(),buffer.size());if(!n)break;total+=n;require(total<=file.size(),"ftn_external_file_changed");crypto_hash_sha256_update(&state,reinterpret_cast<const unsigned char*>(buffer.data()),n);if(consume)consume({buffer.data(),n});}
    require(total==file.size(),"ftn_external_file_changed");file.verify();app::FtnDigest digest{};crypto_hash_sha256_final(&state,digest.data());return digest;
}
std::string record_path(const app::FtnExternalReceiveRecord& r,const char* directory){return (r.run.empty()?app::ftn_external_root(r.network):std::string("FTN/External"))+"/"+directory+"/"+token(r.id)+".rec";}
// Reconcile only our exact metadata publication pair. General File/open and
// received payloads continue to reject hardlinks. No unrelated link is removed.
void reconcile_metadata_pair(const std::filesystem::path& path,std::string_view relative){
    const bool metadata=relative.find("/Records/")!=relative.npos||relative.find("/Consumed/")!=relative.npos||relative.find("/Journal/")!=relative.npos||relative.find("/Runs/")!=relative.npos||relative.find("/Tics/")!=relative.npos||(relative.size()>=8&&relative.substr(relative.size()-8)=="/Profile");
    if (metadata) native::reconcile_metadata_pair(path);
}
}
std::string read_small(const std::filesystem::path& root,std::string_view relative,std::size_t maximum){
    const auto canonical=canonical_relative(relative);relative=canonical;
    const auto path=checked(root,relative);reconcile_metadata_pair(path,relative);
    const bool secret=relative.find("/Runs/")!=relative.npos&&(path.filename()=="binkd.cfg"||path.filename()=="binkd.cfg.tmp");
    File file(path,false,false,secret);require(file.size()<=maximum,"ftn_external_record_too_large");std::string result;std::array<char,4096> buffer{};
    for(;;){const auto n=file.read(buffer.data(),buffer.size());if(!n)break;require(n<=maximum-result.size(),"ftn_external_record_too_large");result.append(buffer.data(),n);}file.verify();return result;
}
void publish_once(const std::filesystem::path& root,std::string_view relative,std::string_view bytes,const std::function<void(std::string_view)>& boundary){
    const auto canonical=canonical_relative(relative);relative=canonical;
    require(bytes.size()<=65536,"ftn_external_record_too_large");const auto path=checked(root,relative,true);
    if(std::filesystem::exists(path)){require(read_small(root,relative,65536)==bytes,"ftn_external_existing_record_conflict");return;}
    const auto temporary=std::string(relative)+".tmp";const auto stage=checked(root,temporary,true);
    if(std::filesystem::exists(stage))require(read_small(root,temporary,65536)==bytes,"ftn_external_partial_record_retained");
    else{const bool secret=relative.find("/Runs/")!=relative.npos&&path.filename()=="binkd.cfg";File file(stage,true,false,secret);file.write(bytes);file.flush();}
    native::publish_metadata(stage, path, boundary);
}
void prepare_profile(const std::filesystem::path& root,std::string_view network){
    const auto base=app::ftn_external_root(network);require(!base.empty(),"ftn_external_network_invalid");
    for(const auto* leaf:{"Inbound/Secure","Inbound/Nonsecure","Temp","Records","Consumed","Copies","Outbound","Journal"}){
        const auto sentinel=base+"/"+leaf+"/directory-check";(void)checked(root,sentinel,true);
    }
    publish_once(root,base+"/Profile","SFX-BINKD-PROFILE-1\n"+std::string(network)+"\n");
    for(const auto* leaf:{"Inbound/Secure","Inbound/Nonsecure","Temp","Records","Consumed","Runs"})(void)checked(root,std::string("FTN/External/")+leaf+"/probe",true);
}
#include "ftn_external_run.inc"
app::FtnExternalReceiveRecord record_completed(const std::filesystem::path& root,std::string_view network,std::string relative,bool protected_session,const std::vector<app::FtnAddress>& remote){
    const auto base=app::ftn_external_root(network);require(!base.empty()&&read_small(root,base+"/Profile")=="SFX-BINKD-PROFILE-1\n"+std::string(network)+"\n","ftn_external_profile_mismatch");
    std::replace(relative.begin(),relative.end(),'\\','/');
    app::FtnExternalReceiveRecord r;r.id.bytes[0]=1;r.network=network;r.relative_file=canonical_relative(relative);r.protected_session=protected_session;r.remote=remote;
    require(app::encode_ftn_external_receive(r).has_value(),"ftn_external_hook_context_invalid");
    File file(checked(root,r.relative_file));r.size=file.size();r.timestamp=file.timestamp();r.digest=hash_file(file);
    const auto initial=app::encode_ftn_external_receive(r);require(initial.has_value(),"ftn_external_hook_context_invalid");
    app::FtnDigest identity{};crypto_hash_sha256(identity.data(),reinterpret_cast<const unsigned char*>(initial->data()),initial->size());std::copy_n(identity.begin(),16,r.id.bytes.begin());
    const auto encoded=app::encode_ftn_external_receive(r);require(encoded.has_value(),"ftn_external_record_invalid");publish_once(root,record_path(r,"Records"),*encoded);return r;
}
std::vector<app::FtnExternalReceiveRecord> pending_records(const std::filesystem::path& root,std::string_view network,std::size_t maximum,const std::function<void(std::string_view)>& report,std::string_view after){
    require(maximum&&maximum<=128,"ftn_external_record_page_invalid");const auto base=network.empty()?std::string("FTN/External"):app::ftn_external_root(network);require(!base.empty(),"ftn_external_network_invalid");
    const auto directory_path=checked(root,base+"/Records/probe").parent_path();std::vector<std::string> names;
    for(const auto& entry:std::filesystem::directory_iterator(directory_path))if(entry.path().extension()==".rec"){require(names.size()<100000,"ftn_external_record_catalog_full");names.push_back(entry.path().filename().u8string());}
    std::sort(names.begin(),names.end());std::vector<app::FtnExternalReceiveRecord> result;
    for(const auto& name:names){
        if(!after.empty()&&name<=after)continue;
        try{
        const auto r=app::decode_ftn_external_receive(read_small(root,base+"/Records/"+name));require(r&&r->network==network&&token(r->id)+".rec"==name,"ftn_external_record_invalid");
        const auto consumed=record_path(*r,"Consumed");
        if(std::filesystem::exists(checked(root,consumed))){require(read_small(root,consumed)==*app::encode_ftn_external_receive(*r),"ftn_external_consumed_record_conflict");continue;}
        if(!r->run.empty())verify_run_record(root,*r);
        else require(!r->protected_session,"ftn_external_unbound_session_retained");
        result.push_back(*r);if(result.size()==maximum)break;
        }catch(const std::exception&){if(report)report("ftn_external_record_retained_for_review");}
    }return result;
}
void read_completed(const std::filesystem::path& root,const app::FtnExternalReceiveRecord& r,const std::function<void(std::string_view)>& consume,const std::function<bool()>& running){
    require(app::encode_ftn_external_receive(r).has_value(),"ftn_external_record_invalid");File file(checked(root,r.relative_file));require(file.size()==r.size,"ftn_external_received_size_changed");
    require(hash_file(file,consume,running)==r.digest,"ftn_external_received_hash_changed");
}
void mark_record_consumed(const std::filesystem::path& root,const app::FtnExternalReceiveRecord& r){
    const auto text=app::encode_ftn_external_receive(r);require(text.has_value(),"ftn_external_record_invalid");publish_once(root,record_path(r,"Consumed"),*text);
}
#include "ftn_external_publish.inc"
}
