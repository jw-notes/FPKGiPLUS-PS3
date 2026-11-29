// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// RAP conversion/RIF layout adapted from PKGi-PS3 by bucanero,
// source/rifrap.c, (c) flatz and PS3XploitTeam. See NOTICE.
#include "store/ps3_license.h"
#include "store/ps3_pkg.h"
#include "store/ps3_edat.h"
#include "store/ps3_license_signer.h"
#include "core/fs.h"
#include "core/log.h"
#include "core/text.h"
#include "net/http.h"
#include "platform/platform.h"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <sys/types.h>
#ifdef LIB_PS3
#include <ppu-lv2.h>
#endif

namespace store::license {
namespace {
const uint8_t rap_initial_key[16] = {
    0x86, 0x9F, 0x77, 0x45, 0xC1, 0x3F, 0xD8, 0x90, 
    0xCC, 0xF2, 0x91, 0x88, 0xE3, 0xCC, 0x3E, 0xDF
};
const uint8_t pbox[16] = {
    0x0C, 0x03, 0x06, 0x04, 0x01, 0x0B, 0x0F, 0x08, 
    0x02, 0x07, 0x00, 0x05, 0x0A, 0x0E, 0x0D, 0x09
};
const uint8_t e1[16] = {
    0xA9, 0x3E, 0x1F, 0xD6, 0x7C, 0x55, 0xA3, 0x29, 
    0xB7, 0x5F, 0xDD, 0xA6, 0x2A, 0x95, 0xC7, 0xA5
};
const uint8_t e2[16] = {
    0x67, 0xD4, 0x5D, 0xA3, 0x29, 0x6D, 0x00, 0x6A, 
    0x4E, 0x7C, 0x53, 0x7B, 0xF5, 0x53, 0x8C, 0x74
};

// npdrm_const /klicenseeConst
const uint8_t idps_key_const[16] = {
    0x5E, 0x06, 0xE0, 0x4F, 0xD9, 0x4A, 0x71, 0xBF, 
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01 
};

// NP_rif_key /actdatIndexDecKey
const uint8_t rif_key_const[16] = {
    0xDA, 0x7D, 0x4B, 0x5E, 0x49, 0x9A, 0x4F, 0x53, 
    0xB1, 0xC1, 0xA1, 0x4A, 0x74, 0x84, 0x44, 0x3B 
};

#ifdef LIB_PS3
int console_id(Key& idps) {
    lv2syscall2(867, (uint64_t)0x19003, (uint64_t)idps.data());
    return_to_user_prog(int);
}
#endif
int digit(char c) {
    if (c >= '0' && c <= '9') return c-'0';
    if (c >= 'a' && c <= 'f') return c-'a'+10;
    if (c >= 'A' && c <= 'F') return c-'A'+10;
    return -1;
}
void put32(uint8_t* p, uint32_t v) {
    for (int i=0; i<4; ++i) p[i] = (uint8_t)(v >> (24-8*i));
}
uint32_t get32(const uint8_t* p) {
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}
std::string raw_rif_path(const std::string& path) {
#ifdef LIB_PS3
    // Cobra's open-path hook regenerates normal .rif paths on read. Like
    // Cobra itself, use a leading double slash to access the actual file.
    if (lib::starts_with(path, "/dev_hdd0/home/")) return "/" + path;
#endif
    return path;
}
std::string rap_text(const Key& rap) {
    const char* hex = "0123456789abcdef";
    std::string out(32, '0');
    for (size_t i=0; i<rap.size(); ++i) {
        out[2*i] = hex[rap[i]>>4];
        out[2*i+1] = hex[rap[i]&15];
    }
    return out;
}
bool save(const std::string& path, const std::string& data, std::string& problem) {
    // Checked and written through the real file (raw_rif_path): Cobra
    // intercepts a RIF's normal path. Checked there, it made a RIF when none
    // existed ("an existing licence differs"); written there (a temporary
    // file, then a rename) it failed ("could not save licence"). Both worked
    // when tried again (2026-11-29).
    const std::string real = raw_rif_path(path);
    std::string old;
    if (lib::file_exists(real)) {
        if (lib::read_file(real, old, 4096) && old == data) return true;
        problem = "An existing licence differs: " + path + ". It was kept.";
        return false;
    }
    if (real != path) {
        // Written in one go (a RIF is 152 bytes; no rename through the
        // bypass), then read back.
        if (FILE* f = lib::open_file(real, "wb")) {
            const bool written = fwrite(data.data(), 1, data.size(), f) == data.size();
            fclose(f);
            std::string back;
            if (written && lib::read_file(real, back, 4096) && back == data) {
                LOG("licence: saved %s (real path)", path.c_str());
                return true;
            }
            LOG("licence: writing %s through the real path did not hold; trying the normal path", path.c_str());
        } else {
            LOG("licence: %s could not be opened through the real path; trying the normal path", path.c_str());
        }
    }
    if (lib::write_file_atomic(path, data)) return true;
    problem = "Could not save licence: " + path;
    return false;
}
}

bool rap_absent(const std::string& text) {
    const std::string value = lib::trim(text);
    return value.empty() || lib::iequals(value, "MISSING") || lib::iequals(value, "NOT REQUIRED");
}

bool rap_missing(const std::string& text) {
    return lib::iequals(lib::trim(text), "MISSING");
}

bool valid_content_id(const std::string& id) {
    if (id.size()!=36 || id[6]!='-' || id[16]!='_' || id[19]!='-') return false;
    for (size_t i=0; i<id.size(); ++i) {
        const char c=id[i];
        if (i==6 || i==16 || i==19) continue;
        if (!((c>='A' && c<='Z') || (c>='0' && c<='9') || c=='_')) return false;
    }
    return true;
}
bool decode_rap(const std::string& text, Key& rap) {
    const std::string value=lib::trim(text);
    if (value.size()!=32) return false;
    Key decoded{};
    for (int i=0; i<16; ++i) {
        const int a=digit(value[2*i]), b=digit(value[2*i+1]);
        if (a<0 || b<0) return false;
        decoded[i]=(uint8_t)((a<<4)|b);
    }
    rap=decoded;
    return true;
}
void rap_to_key(const Key& rap, Key& key) {
    ps3pkg::aes128_decrypt_block(rap_initial_key, rap.data(), key.data());
    for (int round=0; round<5; ++round) {
        for (int i=0; i<16; ++i) key[pbox[i]] ^= e1[pbox[i]];
        for (int i=15; i>=1; --i) key[pbox[i]] ^= key[pbox[i-1]];
        int borrow=0;
        for (int i=0; i<16; ++i) {
            const int p=pbox[i];
            const uint8_t k=(uint8_t)(key[p]-borrow);
            if (borrow!=1 || k!=0xFF) borrow=k<e2[p] ? 1 : 0;
            key[p]=(uint8_t)(k-e2[p]);
        }
    }
}
void key_to_rap(const Key& key, Key& rap) {
    Key value = key;
    // Invert each round: add the permuted multi-byte constant, undo the
    // chained XOR from the low byte upwards, then undo the fixed XOR.
    for (int round=0; round<5; ++round) {
        unsigned carry = 0;
        for (int i=0; i<16; ++i) {
            const int p = pbox[i];
            const unsigned sum = value[p] + e2[p] + carry;
            value[p] = (uint8_t)sum;
            carry = sum >> 8;
        }
        for (int i=1; i<16; ++i) value[pbox[i]] ^= value[pbox[i-1]];
        for (int i=0; i<16; ++i) value[pbox[i]] ^= e1[pbox[i]];
    }
    ps3pkg::aes128_encrypt_block(rap_initial_key, value.data(), rap.data());
}

bool rif_to_rap(const std::string& rif, const std::string& content_id, const std::string& act,
                const Key& idps, Key& rap) {
    if (!valid_content_id(content_id) || rif.size()!=0x98 || act.size()!=0x1038 ||
        rif.compare(0x10,36,content_id)!=0 || rif.compare(8,8,act,8,8)!=0 ||
        std::all_of(act.begin()+8,act.begin()+16,[](char c){return c==0;}) ||
        std::all_of(idps.begin(),idps.end(),[](uint8_t b){return b==0;})) return false;
    const auto* bytes = (const uint8_t*)rif.data();
    if (get32(bytes)!=1 || get32(bytes+4)!=0x00010002) return false;
    uint8_t index[16], console_key[16], act_key[16];
    ps3pkg::aes128_decrypt_block(rif_key_const,bytes+0x40,index);
    const uint32_t slot = get32(index+12);
    if (slot>=128) return false;
    ps3pkg::aes128_encrypt_block(idps.data(),idps_key_const,console_key);
    ps3pkg::aes128_decrypt_block(console_key,(const uint8_t*)act.data()+0x10+slot*16,act_key);
    Key key{};
    ps3pkg::aes128_decrypt_block(act_key,bytes+0x50,key.data());
    key_to_rap(key,rap);
    return true;
}

bool npumdimg_candidate(const std::string& header,const std::string& content_id,Key& rap) {
    if (header.size()!=256 || header.compare(0,8,"NPUMDIMG")!=0 || !valid_content_id(content_id) ||
        header.compare(16,36,content_id)!=0) return false;
    // PSP BBMAC type 3: the stored MAC encrypts (CMAC xor the format mask
    // xor the content key). Invert those two AES layers to recover a
    // candidate. Format constants and relation documented by PPSSPP/libkirk
    // (amctrl BBMAC, Core/FileSystems/BlockDevices.cpp); original adapter.
    const uint8_t mac_key[16]={0x12,0x46,0x8D,0x7E,0x1C,0x42,0x20,0x9B,0xBA,0x54,0x26,0x83,0x5E,0xB0,0x33,0x03};
    const uint8_t wrap_key[16]={0x9C,0x9B,0x13,0x72,0xF8,0xC6,0x40,0xCF,0x1C,0x62,0xF5,0xD5,0x92,0xDD,0xB5,0x82};
    const uint8_t mask[16]={0xE3,0x50,0xED,0x1D,0x91,0x0A,0x1F,0xD0,0x29,0xBB,0x1C,0x3E,0xF3,0x40,0x77,0xFB};
    uint8_t mac[16], unwrapped[16];
    ps3edat::aes_cmac(mac_key,(const uint8_t*)header.data(),0xC0,mac);
    ps3pkg::aes128_decrypt_block(wrap_key,(const uint8_t*)header.data()+0xC0,unwrapped);
    ps3pkg::aes128_decrypt_block(mac_key,unwrapped,unwrapped);
    Key key{};
    for (int i=0; i<16; ++i) key[i]=mac[i]^mask[i]^unwrapped[i];
    key_to_rap(key,rap);
    return true;
}

namespace {
// Checks the candidate against an installed EDAT when one is available.
// No matching encrypted payload means "not checked", not a claim it plays.
bool check_payload(const Item& item, const Key& rap, bool& checked) {
    checked = false;
#ifdef LIB_PS3
    const std::vector<std::string> paths = {
        "/dev_hdd0/theme/"+item.content_id+".p3t.edat",
        "/dev_hdd0/game/"+item.title_id+"/USRDIR/ISO.BIN.EDAT",
        "/dev_hdd0/game/"+item.title_id+"/USRDIR/MINIS.EDAT"
    };
    Key key{};
    rap_to_key(rap,key);
    for (const auto& path : paths) {
        if (!lib::file_exists(path)) continue;
        ps3edat::Header header;
        std::string problem;
        if (!ps3edat::read_header(path,header,problem) || header.content_id!=item.content_id ||
            header.license!=ps3edat::kLocal) continue;
        FILE* file = lib::open_file(path);
        if (!file) return false;
        const ps3edat::Reader read = [file](uint64_t at,size_t size,uint8_t* out) {
            return fseeko(file,(off_t)at,SEEK_SET)==0 && fread(out,1,size,file)==size;
        };
        ps3edat::Opened edat;
        std::string block;
        const bool ok = edat.open(read,lib::file_size(path),lib::file_name(path),&key,problem) &&
                        edat.read_block(0,block,problem);
        fclose(file);
        if (!ok) return false;
        checked = true;
    }
#else
    (void)item; (void)rap;
#endif
    return true;
}
bool accept(Recovery& result,const Item& item,const Key& rap,const char* source) {
    bool checked = false;
    if (!check_payload(item,rap,checked)) {
        result.problem = "A matching license was found, but its key did not pass the installed content's integrity check.";
        return false;
    }
    result.found = true;
    result.rap = rap;
    result.source = source;
    result.payload_checked = checked;
    return true;
}
bool record_recovery(const std::string& folder,const Item& item,const Recovery& recovered) {
    static std::mutex lock;
    std::lock_guard<std::mutex> guard(lock);
    const std::string path = lib::join_path(folder,"FPKGi_Plus_PS3-recovery.json");
    lib::Json records = lib::Json::object();
    std::string existing;
    if (lib::file_exists(path)) {
        bool ok = false;
        if (!lib::read_file(path,existing,1<<20)) return false;
        records = lib::Json::parse(existing,&ok);
        if (!ok || !records.is_object()) return false;
    }
    lib::Json entry = lib::Json::object();
    entry.set("label","FPKGi_Plus_PS3");
    entry.set("content_id",item.content_id);
    entry.set("source",recovered.source);
    entry.set("payload_check",recovered.payload_checked ? "EDAT integrity passed" : "not available");
    records.set(item.content_id,entry);
    return lib::write_file_atomic(path,records.dump());
}
}

Recovery recover_at(const Item& item,const std::vector<std::string>& rap_folders,const std::string& home,
                    const std::function<bool(Key&)>& read_idps) {
    Recovery result;
    if (!valid_content_id(item.content_id) || item.content_id.substr(7,9)!=item.title_id) {
        result.problem = "License recovery needs a valid matching content ID.";
        return result;
    }
    std::vector<std::string> backup_rifs;
    for (const auto& folder : rap_folders) {
        for (const char* extension : {".rap",".RAP"}) {
            std::string bytes;
            if (!lib::read_file(lib::join_path(folder,item.content_id+extension),bytes,16) || bytes.size()!=16) continue;
            Key rap{};
            memcpy(rap.data(),bytes.data(),16);
            if (accept(result,item,rap,"Existing RAP on console or USB")) return result;
        }
        for (const char* extension : {".rif",".RIF"}) {
            std::string bytes;
            if (lib::read_file(raw_rif_path(lib::join_path(folder,item.content_id+extension)),bytes,0x98) &&
                bytes.size()==0x98) backup_rifs.push_back(std::move(bytes));
        }
        // Cobra rap.bin: fixed 80-byte records, magic, content ID at 0x10,
        // RAP at 0x40. Stream it; do not load/export unrelated entries.
        FILE* archive = lib::open_file(lib::join_path(folder,"rap.bin"));
        if (!archive) continue;
        uint8_t record[80];
        for (size_t i=0; i<(1u<<20) && fread(record,1,sizeof(record),archive)==sizeof(record); ++i) {
            if (get32(record)!=0xFAF0FAF0 || memcmp(record+16,item.content_id.data(),36)!=0) continue;
            Key rap{};
            memcpy(rap.data(),record+64,16);
            if (accept(result,item,rap,"Matching rap.bin record")) {
                fclose(archive);
                return result;
            }
        }
        fclose(archive);
    }
    std::vector<lib::DirEntry> users;
    lib::list_dir(home,users,false);
    std::sort(users.begin(),users.end(),[](const auto& a,const auto& b){return a.name<b.name;});
    Key idps{};
    bool tried_idps = false, have_idps = false;
    for (const auto& user : users) {
        if (!user.is_dir || user.name.size()!=8 || user.name.find_first_not_of("0123456789")!=std::string::npos) continue;
        const std::string folder = lib::join_path(lib::join_path(home,user.name),"exdata");
        for (const char* extension : {".rap",".RAP"}) {
            std::string bytes;
            if (!lib::read_file(folder+"/"+item.content_id+extension,bytes,16) || bytes.size()!=16) continue;
            Key rap{};
            memcpy(rap.data(),bytes.data(),16);
            if (accept(result,item,rap,"Existing RAP in a user profile")) return result;
        }
        std::vector<std::string> rifs = backup_rifs;
        for (const char* extension : {".rif",".RIF"}) {
            std::string bytes;
            if (lib::read_file(raw_rif_path(folder+"/"+item.content_id+extension),bytes,0x98) &&
                bytes.size()==0x98) rifs.push_back(std::move(bytes));
        }
        if (rifs.empty()) continue;
        std::string act;
        if (!lib::read_file(folder+"/act.dat",act,0x1038)) continue;
        if (!tried_idps) { tried_idps=true; have_idps=read_idps(idps); }
        if (!have_idps) continue;
        for (const auto& rif : rifs) {
            Key rap{};
            if (rif_to_rap(rif,item.content_id,act,idps,rap) &&
                accept(result,item,rap,"Existing RIF and its owning activation")) return result;
        }
    }
    if (!item.rap_url.empty() &&
        (lib::starts_with(item.rap_url,"https://") || lib::starts_with(item.rap_url,"http://"))) {
        lib::HttpRequest request;
        request.url = item.rap_url;
        request.max_bytes = 64;
        request.timeout_seconds = 15;
        const auto response = lib::http_request(request);
        if (response.ok() && lib::lower(response.content_type).find("html")==std::string::npos) {
            Key rap{};
            bool parsed = decode_rap(response.body,rap);
            if (!parsed && response.body.size()==16 && lib::lower(response.content_type).find("text/")==std::string::npos) {
                memcpy(rap.data(),response.body.data(),16);
                parsed = true;
            }
            if (parsed && accept(result,item,rap,"Separate RAP download supplied by list")) return result;
        }
        result.problem = "The list's separate RAP download did not provide a usable matching key.";
    }
    return result;
}
bool make_rif(const Key& rap, const std::string& content_id, const std::string& act,
              const Key& idps, std::string& rif, std::string& problem) {
    rif.clear();
    problem.clear();
    if (!valid_content_id(content_id)) { problem="Invalid licence content ID."; return false; }
    if (act.size()!=0x1038 || std::all_of(act.begin()+8, act.begin()+16, [](char c){return c==0;})) {
        problem="Invalid or incomplete act.dat; RAP was kept.";
        return false;
    }
    if (std::all_of(idps.begin(), idps.end(), [](uint8_t b){return b==0;})) {
        problem="Could not read the console ID; RAP was kept.";
        return false;
    }
    uint8_t bytes[0x98]={}, idps_const[16], act_key[16], digest[20];
    put32(bytes,1); put32(bytes+4,0x00010002);
    memcpy(bytes+8,act.data()+8,8);
    memcpy(bytes+0x10,content_id.data(),content_id.size());
    Key key{};
    rap_to_key(rap,key);
    ps3pkg::aes128_encrypt_block(idps.data(),idps_key_const,idps_const);
    ps3pkg::aes128_decrypt_block(idps_const,(const uint8_t*)act.data()+0x10,act_key);
    ps3pkg::aes128_encrypt_block(act_key,key.data(),bytes+0x50);
    ps3pkg::aes128_encrypt_block(rif_key_const,bytes+0x40,bytes+0x40);
    // Timestamp 0x0000012F415C0000, expiration zero, all big endian.
    put32(bytes+0x60,0x0000012F); put32(bytes+0x64,0x415C0000);
    ps3pkg::sha1(bytes,0x70,digest);
    if (!sign_rif_digest(digest, bytes+0x70)) {
        problem="Could not sign and verify the RIF; RAP was kept.";
        return false;
    }
    rif.assign((const char*)bytes,sizeof bytes);
    return true;
}
Result prepare_at(const Item& item, const std::string& rap_folder, const std::string& home,
                  const std::function<bool(Key&)>& read_idps,
                  const std::vector<std::string>& recovery_folders) {
    Result result;
    if (rap_missing(item.rap) || (lib::trim(item.rap).empty() && valid_content_id(item.content_id))) {
        std::vector<std::string> folders{rap_folder};
        for (const auto& folder : recovery_folders)
            if (std::find(folders.begin(),folders.end(),folder)==folders.end()) folders.push_back(folder);
        const Recovery recovered = recover_at(item,folders,home,read_idps);
        if (recovered.found) {
            Item found = item;
            found.rap = rap_text(recovered.rap);
            Result prepared = prepare_at(found,rap_folder,home,read_idps);
            if (prepared.ok) {
                prepared.message = "FPKGi_Plus_PS3 recovered a RAP from " + recovered.source + ". " + prepared.message;
                if (!record_recovery(rap_folder,item,recovered))
                    prepared.message += " The recovery label could not be saved.";
            }
            return prepared;
        }
        if (rap_missing(item.rap))
            return {true, "No matching license was recovered from local files, archives, profiles or the list's RAP link. "
                          "The PKG can be preserved, but it may not be usable without its license." +
                          (recovered.problem.empty() ? "" : " " + recovered.problem)};
    }
    if (rap_absent(item.rap)) return result;
    Key rap{};
    if (!decode_rap(item.rap,rap)) return {false,"The list's RAP must contain exactly 32 hexadecimal digits."};
    if (!valid_content_id(item.content_id) || item.content_id.substr(7,9)!=item.title_id)
        return {false,"The list has no valid matching content ID for its RAP."};
    std::string problem;
    if (!lib::make_dirs(rap_folder) ||
        !save(lib::join_path(rap_folder,item.content_id+".rap"),
              std::string((const char*)rap.data(),rap.size()),problem))
        return {false,problem.empty() ? "Could not create the RAP folder." : problem};
    std::vector<lib::DirEntry> users;
    lib::list_dir(home,users,false);
    std::sort(users.begin(),users.end(),[](const auto& a,const auto& b){return a.name<b.name;});
    std::string folder;
    for (const auto& user:users) {
        if (!user.is_dir || user.name.size()!=8 ||
            user.name.find_first_not_of("0123456789")!=std::string::npos) continue;
        const std::string at=lib::join_path(lib::join_path(home,user.name),"exdata");
        if (lib::file_exists(lib::join_path(at,"act.dat"))) { folder=at; break; }
    }
    if (folder.empty()) return {true,"RAP saved. No activated account (act.dat) was found; RIF skipped."};
    std::string act,rif;
    Key idps{};
    if (!lib::read_file(lib::join_path(folder,"act.dat"),act,0x1038))
        return {false,"Could not read act.dat; RAP was kept."};
    if (!read_idps(idps)) return {false,"Could not read the console ID; RAP was kept."};
    if (!make_rif(rap,item.content_id,act,idps,rif,problem)) return {false,problem};
    const std::string target=lib::join_path(folder,item.content_id+".rif");
    // Existing valid licences can have a different signature/timestamp.
    std::string old;
    if (lib::read_file(raw_rif_path(target),old,0x98) && old.size()==rif.size() &&
        old.compare(0,0x60,rif,0,0x60)==0) return {true,"RAP saved; existing RIF kept."};
    if (!save(target,rif,problem)) return {false,problem};
    return {true,"RAP and RIF saved."};
}
Result prepare(const Item& item) {
#ifdef LIB_PS3
    std::vector<std::string> folders{"/dev_hdd0/game/PS3XPLOIT/USRDIR"};
    for (const auto& drive : platform::usb_mount_points()) folders.push_back(lib::join_path(drive,"exdata"));
    return prepare_at(item,"/dev_hdd0/exdata","/dev_hdd0/home",[](Key& idps) {
        return console_id(idps)==0;
    },folders);
#else
    (void)item;
    return {};
#endif
}
}

