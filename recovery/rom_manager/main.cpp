// SPDX-License-Identifier: Apache-2.0
// Recovery frontend to the same libfiemap/liblp implementation used by Android DSU.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <android-base/file.h>
#include <android-base/properties.h>
#include <android-base/unique_fd.h>
#include <libfiemap/image_manager.h>
#include <libfiemap/split_fiemap_writer.h>
#include <liblp/liblp.h>
#include <openssl/sha.h>

using android::fiemap::ImageManager;
using android::fiemap::IImageManager;
using namespace std::chrono_literals;
static const std::string meta = "/metadata/gsi/dsu/";
static const std::string data = "/data/gsi/dsu/";
static const std::string prefs = "/metadata/gsi/fox/";
static constexpr uint64_t GiB = 1ULL << 30;
static const std::set<std::string> allowed = {"system", "system_ext", "product", "vendor",
    "odm", "system_dlkm", "vendor_dlkm", "odm_dlkm"};

static void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message + (errno ? ": " + std::string(strerror(errno)) : ""));
}
struct AlignedBuffer {
    void* bytes=nullptr; size_t length;
    explicit AlignedBuffer(size_t size):length(size) {
        check(posix_memalign(&bytes,4096,size)==0,"Allocate aligned I/O buffer");
    }
    ~AlignedBuffer() { free(bytes); }
    char* data() { return static_cast<char*>(bytes); }
    size_t size() const { return length; }
    AlignedBuffer(const AlignedBuffer&)=delete;
    AlignedBuffer& operator=(const AlignedBuffer&)=delete;
};
static std::string text(const std::string& path) {
    std::string out;
    android::base::ReadFileToString(path, &out, false);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}
static bool regular(const std::string& path) {
    struct stat st{}; return !lstat(path.c_str(), &st) && S_ISREG(st.st_mode);
}
static bool symlink(const std::string& path) {
    struct stat st{}; return !lstat(path.c_str(), &st) && S_ISLNK(st.st_mode);
}
static bool exists(const std::string& path) {
    struct stat st{}; return !lstat(path.c_str(), &st);
}
static void removeTree(const std::string& path) {
    struct stat st{};
    if (lstat(path.c_str(), &st)) { check(errno == ENOENT, "Inspect deletion path"); return; }
    check(!S_ISLNK(st.st_mode), "Symlink in deletion path");
    if (!S_ISDIR(st.st_mode)) { check(!unlink(path.c_str()), "Remove slot record"); return; }
    DIR* dir=opendir(path.c_str()); check(dir,"Open deletion directory");
    std::vector<std::string> entries;
    while (auto* e=readdir(dir)) if (strcmp(e->d_name,".") && strcmp(e->d_name,"..")) entries.push_back(e->d_name);
    closedir(dir);
    for (const auto& e:entries) removeTree(path+"/"+e);
    check(!rmdir(path.c_str()), "Remove slot directory");
}
static void directory(const std::string& path) {
    struct stat st{};
    if (lstat(path.c_str(), &st) != 0) check(mkdir(path.c_str(), 0700) == 0, "Create " + path);
    else check(S_ISDIR(st.st_mode), "Unsafe directory " + path);
}
static void slotName(const std::string& slot) {
    check(!slot.empty() && slot.size() <= 64 && slot != "stock", "Invalid slot");
    for (unsigned char c : slot) check(isalnum(c) || c == '_' || c == '-', "Invalid slot");
}
static bool mounted(const std::string& path) {
    std::ifstream f("/proc/mounts"); std::string dev, point, rest;
    while (f >> dev >> point) { std::getline(f, rest); if (point == path) return true; }
    return false;
}
static void recovery() {
    check(getuid() == 0 && (access("/system/bin/recovery", X_OK) == 0 ||
                           access("/sbin/recovery", X_OK) == 0), "Recovery is required");
    check(mounted("/metadata"), "Mount Metadata first");
    directory("/metadata/gsi"); directory("/metadata/gsi/dsu"); directory("/metadata/gsi/fox");
}
static void hostData() {
    check(mounted("/data"), "Unlock host data first");
    check(android::base::GetProperty("ro.gsid.image_running", "0") != "1", "Host recovery required");
    directory("/data/gsi"); directory("/data/gsi/dsu");
    int fd = open("/data/gsi", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    check(fd >= 0, "Open backing directory");
    int flags = 0; int result = ioctl(fd, FS_IOC_GETFLAGS, &flags); close(fd);
    check(result == 0 && !(flags & FS_ENCRYPT_FL), "Backing directory must not inherit file encryption");
}
static int command(const std::vector<std::string>& args, std::string* output = nullptr) {
    int pipes[2] = {-1,-1}; if (output) check(pipe(pipes) == 0, "Create command pipe");
    pid_t child = fork(); check(child >= 0, "Fork command");
    if (!child) {
        if (output) { close(pipes[0]); dup2(pipes[1], 1); close(pipes[1]); }
        std::vector<char*> argv; for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr); execv(argv[0], argv.data()); _exit(127);
    }
    if (output) {
        close(pipes[1]); std::array<char,4096> b{}; ssize_t n;
        output->clear(); while ((n = read(pipes[0], b.data(), b.size())) > 0) output->append(b.data(), n);
        close(pipes[0]);
    }
    int status = 0; while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}
struct RawSuper {
    std::string path, temporary;
    RawSuper(const std::string& source, uint64_t reserve=0):path(source) {
        int fd=open(source.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        check(fd>=0,"Open selected image");
        struct stat st{}; uint32_t header[7]{};
        bool ok=!fstat(fd,&st) && S_ISREG(st.st_mode) && pread(fd,header,sizeof(header),0)==sizeof(header);
        close(fd); check(ok,"Read image header");
        if(header[0]!=0xed26ff3a) return;
        check((header[1]&65535)==1 && (header[2]&65535)>=28 &&
              (header[2]>>16)>=12 && header[3]>=4 && header[3]<=1048576 &&
              header[3]%4==0 && header[4]>0,"Invalid sparse image header");
        uint64_t size=uint64_t(header[3])*header[4];
        check(size<=1024*GiB,"Sparse image is too large");
        hostData(); struct statvfs space{};
        check(!statvfs("/data",&space),"Check sparse conversion space");
        uint64_t required=size+reserve+(reserve?size:0)+2*GiB;
        check(uint64_t(space.f_bavail)*space.f_frsize>=required,
              "Not enough space for temporary raw super and installation");
        char name[]="/data/local/tmp/fox-raw-super-XXXXXX";
        fd=mkstemp(name); check(fd>=0,"Create temporary raw image"); close(fd);
        temporary=name;
        android::base::SetProperty("fox.rm.progress","Converting sparse super image");
        int status;
        try { status=command({"/system/bin/simg2img",source,temporary}); }
        catch(...) { unlink(temporary.c_str()); temporary.clear(); throw; }
        struct stat raw{};
        if(status!=0 || stat(temporary.c_str(),&raw) || uint64_t(raw.st_size)!=size) {
            unlink(temporary.c_str()); temporary.clear();
            check(false,"Sparse-to-raw conversion failed");
        }
        path=temporary;
    }
    ~RawSuper() { if(!temporary.empty()) unlink(temporary.c_str()); }
    RawSuper(const RawSuper&)=delete;
    RawSuper& operator=(const RawSuper&)=delete;
};
static void writeFile(const std::string& path, const std::string& value, mode_t mode = 0600) {
    check(!symlink(path), "Symlink refused: " + path);
    std::string tmp = path + ".fox-new";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode);
    check(fd >= 0, "Create " + tmp);
    bool ok = android::base::WriteFully(fd, value.data(), value.size()) && fsync(fd) == 0;
    close(fd); if (!ok) { unlink(tmp.c_str()); check(false, "Write " + path); }
    check(rename(tmp.c_str(), path.c_str()) == 0, "Commit " + path);
    int parent = open(path.substr(0,path.find_last_of('/')).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent >= 0) { fsync(parent); close(parent); }
}
static void labelMetadata(const std::string& path) {
    // Existing recovery provides restorecon; preserve Android's metadata labels.
    check(command({"/system/bin/restorecon", "-R", path}) == 0, "Restore metadata labels");
}
static std::string pretty(const std::string& value) {
    check(!value.empty() && value.size() <= 48, "Use a ROM name of 1 to 48 characters");
    for (unsigned char c : value) check(isalnum(c) || c == ' ' || c == '_' || c == '-' || c == '.', "Use letters, numbers, spaces, dots or dashes");
    return value;
}
static std::unique_ptr<ImageManager> manager(const std::string& slot) {
    slotName(slot);
    check(!symlink(meta + slot) && !symlink(data + slot), "Symlinked slot refused");
    return ImageManager::Open(meta + slot, data + slot, {.is_recovery = true});
}
static std::unique_ptr<android::fs_mgr::LpMetadata> metadata(const std::string& slot, bool complete = true) {
    slotName(slot);
    check(!symlink(meta + slot), "Symlinked slot refused");
    if (complete) check(text(meta + slot + "/complete") == "OK", "Installation is incomplete");
    auto result = android::fs_mgr::ReadFromImageFile(meta + slot + "/lp_metadata");
    check(bool(result), "Invalid slot metadata");
    return result;
}
static uint64_t partitionSize(const android::fs_mgr::LpMetadata& m, const std::string& name) {
    for (const auto& p : m.partitions) if (android::fs_mgr::GetPartitionName(p) == name) {
        check(uint64_t(p.first_extent_index) + p.num_extents <= m.extents.size(), "Invalid extents");
        uint64_t size = 0;
        for (size_t i=0; i<p.num_extents; ++i) size += m.extents[p.first_extent_index+i].num_sectors * 512;
        return size;
    }
    return 0;
}
static std::vector<std::string> slots() {
    std::vector<std::string> out;
    DIR* dir=opendir(meta.c_str()); check(dir,"Open ROM list");
    while (auto* entry=readdir(dir)) {
        std::string slot=entry->d_name;
        if (slot=="." || slot==".." || symlink(meta+slot)) continue;
        if (regular(meta+slot+"/lp_metadata")) out.push_back(slot);
    }
    closedir(dir);
    std::sort(out.begin(), out.end()); return out;
}
static void select(const std::string& slot, bool once) {
    if (slot != "stock") {
        hostData();
        auto m = metadata(slot);
        check(partitionSize(*m, "system_gsi") && partitionSize(*m, "userdata_gsi"), "Required partitions missing");
        auto images = manager(slot);
        check(images->ValidateImageMaps(), "Backing files are missing or moved; this slot cannot boot");
        for (const auto& name : images->GetAllBackingImages()) check(!images->IsImageDisabled(name), "Image was disabled");
    }
    writeFile(meta + "install_status", "disabled", 0644);
    if (slot == "stock") { labelMetadata(meta); return; }
    writeFile(meta + "active", slot, 0664);
    if (once) writeFile(meta + "one_shot_boot", "1", 0644);
    else check(unlink((meta + "one_shot_boot").c_str()) == 0 || errno == ENOENT, "Clear one-shot mode");
    labelMetadata(meta);
    writeFile(meta + "install_status", "0", 0644);
    labelMetadata(meta);
    sync();
}
static std::string hashDevice(int fd, uint64_t bytes) {
    SHA256_CTX sha; SHA256_Init(&sha); AlignedBuffer b(4 << 20); uint64_t at = 0;
    while (at < bytes) {
        size_t n = std::min<uint64_t>(b.size(), bytes-at);
        check(android::base::ReadFullyAtOffset(fd, b.data(), n, at), "Read verification blocks");
        SHA256_Update(&sha, b.data(), n); at += n;
    }
    unsigned char digest[32]; SHA256_Final(digest, &sha); std::ostringstream out;
    for (auto c : digest) out << std::hex << std::setfill('0') << std::setw(2) << int(c);
    return out.str();
}
static void reconcileProtection();
static void ensureMainProtection();
static void removeSlot(const std::string& slot) {
    hostData(); auto m = metadata(slot, false); auto images = manager(slot);
    for (const auto& name : images->GetAllBackingImages()) {
        if (images->IsImageMapped(name) && text(meta+slot+"/complete")!="OK" && regular(meta+slot+"/"+name+".status"))
            check(images->UnmapImageDevice(name), "Unmap interrupted import");
        check(!images->IsImageMapped(name), "Slot has a mounted image");
    }
    if (text(meta + "active") == slot) select("stock", false);
    unlink((meta + slot + "/complete").c_str());
    for (const auto& name : images->GetAllBackingImages()) check(images->DeleteBackingImage(name), "Delete backing image " + name);
    // Only remove canonical, fixed slot paths after ImageManager releases pinned extents.
    std::string key = "/metadata/vold/metadata_encryption/dsu/" + slot;
    check(!symlink(key), "Symlinked key directory refused");
    removeTree(key); removeTree(data + slot); removeTree(meta + slot);
    if (text(prefs + "default") == slot) writeFile(prefs + "default", "stock");
    sync(); reconcileProtection();
}

static void install(const std::string& selectedSource, const std::string& name, uint64_t userdata) {
    hostData(); pretty(name); check(userdata >= GiB && userdata <= 512*GiB, "Data size must be 1 to 512 GiB");
    RawSuper raw(selectedSource,userdata); const auto& source=raw.path;
    int input = open(source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    check(input >= 0, "Open super image");
    struct stat st{}; check(!fstat(input, &st) && S_ISREG(st.st_mode), "Select a regular super.img file");
    uint32_t magic = 0; check(pread(input, &magic, 4, 0) == 4, "Read image header");
    check(magic != 0xed26ff3a, "Sparse conversion did not produce a raw image");
    auto sourceMeta = android::fs_mgr::ReadMetadata(source, 0);
    check(bool(sourceMeta) && sourceMeta->block_devices.size() == 1, "Unsupported super metadata");
    struct Part { std::string name; uint64_t size; std::vector<LpMetadataExtent> extents; };
    std::vector<Part> parts; uint64_t needed = userdata + 2*GiB;
    for (const auto& p : sourceMeta->partitions) {
        std::string n = android::fs_mgr::GetPartitionName(p);
        if (n.size() < 3 || n.substr(n.size()-2) != "_a" || !p.num_extents) continue;
        n.resize(n.size()-2); check(allowed.count(n), "Unsupported partition: " + n);
        check(uint64_t(p.first_extent_index) + p.num_extents <= sourceMeta->extents.size(), "Invalid source extents");
        Part part{n,0,{}};
        for (size_t i=0; i<p.num_extents; ++i) {
            auto e = sourceMeta->extents[p.first_extent_index+i];
            check(e.target_type <= 1 && e.target_source == 0, "Unsupported extent type");
            check(e.num_sectors <= uint64_t(st.st_size)/512, "Extent too large");
            if (!e.target_type) check(e.target_data <= uint64_t(st.st_size)/512-e.num_sectors, "Truncated image");
            part.size += e.num_sectors*512; part.extents.push_back(e);
        }
        needed += part.size; parts.push_back(part);
    }
    check(std::any_of(parts.begin(), parts.end(), [](const Part& p){return p.name=="system";}), "Slot A has no system image");
    struct statvfs space{}; check(!statvfs("/data/gsi", &space), "Read available storage");
    android::base::SetProperty("fox.rm.progress","Checking main ROM DSU protection");
    ensureMainProtection();
    check(uint64_t(space.f_bavail)*space.f_frsize > needed, "Not enough free host storage");
    check(slots().size() < 16, "This UI supports up to 16 secondary ROMs");
    std::string slot = "ofx_" + std::to_string(time(nullptr)) + "_" + std::to_string(getpid());
    check(!exists(meta+slot) && !exists(data+slot), "Slot already exists");
    directory(meta+slot); directory(data+slot);
    writeFile(meta+slot+"/install_dir", data+slot+"/");
    writeFile(meta+slot+"/name", name); writeFile(meta+slot+"/installing", "1");
    auto images = manager(slot);
    int fd=-1;
    struct Cleanup {
        ImageManager* images; int* fd; std::string slot;
        ~Cleanup() {
            if(*fd>=0) close(*fd);
            for(const auto& n:images->GetAllBackingImages())
                if(regular(meta+slot+"/"+n+".status") && images->IsImageMapped(n)) images->UnmapImageDevice(n);
        }
    } cleanup{images.get(),&fd,slot};
    auto create = [&](const std::string& n, uint64_t bytes, bool ro) {
        android::base::SetProperty("fox.rm.progress","Allocating "+n);
        std::cout << "Allocating " << n << " (" << bytes/GiB << " GiB)" << std::endl;
        auto result = images->CreateBackingImage(n+"_gsi", bytes, ro ? IImageManager::CREATE_IMAGE_READONLY : 0, nullptr);
        check(result.is_ok(), "Allocate " + n + ": " + result.string());
    };
    std::set<std::string> directImports;
    auto mapped = [&](const std::string& n) {
        std::string device;
        if (!images->MapImageDevice(n+"_gsi", 10s, &device)) {
            // A directly mounted plaintext userdata partition cannot also be
            // claimed by dm-linear. Import through its pinned file instead;
            // first-stage DSU still uses the original physical extent map.
            check(android::base::GetProperty("vendor.recovery.crypto.profile", "") == "plaintext", "Map " + n);
            std::vector<std::string> files;
            check(android::fiemap::SplitFiemap::GetSplitFileList(data+slot+"/"+n+"_gsi.img", &files)
                  && files.size()==1, "Plaintext import requires one backing file per image");
            android::base::unique_fd backing(open(files[0].c_str(),O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_DIRECT));
            struct stat st{};
            check(backing>=0 && !fstat(backing.get(),&st) && S_ISREG(st.st_mode), "Open pinned backing file");
            directImports.insert(n);
            std::cout << "Using pinned-file direct import for " << n << std::endl;
            return backing.release();
        }
        int fd = open(device.c_str(), O_RDWR | O_CLOEXEC); check(fd >= 0, "Open mapped image"); return fd;
    };
    auto unmapped = [&](const std::string& n) {
        if (directImports.erase(n)) return true;
        return images->UnmapImageDevice(n+"_gsi");
    };
    create("userdata", userdata, false);
    fd = mapped("userdata"); alignas(4096) std::array<char,4096> zero{};
    check(android::base::WriteFully(fd, zero.data(), zero.size()) && !fsync(fd), "Initialize private userdata");
    close(fd); fd=-1; check(unmapped("userdata"), "Unmap userdata");
    AlignedBuffer buffer(4 << 20);
    for (const auto& p : parts) {
        create(p.name, p.size, true); fd = mapped(p.name); SHA256_CTX sha; SHA256_Init(&sha);
        std::cout << "Importing " << p.name << std::endl;
        android::base::SetProperty("fox.rm.progress","Importing "+p.name);
        for (const auto& e : p.extents) {
            uint64_t remaining=e.num_sectors*512, offset=e.target_data*512;
            while (remaining) {
                size_t bytes=std::min<uint64_t>(remaining, buffer.size());
                if (e.target_type == 1) memset(buffer.data(),0,bytes);
                else check(android::base::ReadFullyAtOffset(input, buffer.data(), bytes, offset), "Read source image");
                check(android::base::WriteFully(fd,buffer.data(),bytes), "Write mapped image");
                SHA256_Update(&sha,buffer.data(),bytes); remaining-=bytes; offset+=bytes;
            }
        }
        check(!fsync(fd), "Flush mapped image"); unsigned char digest[32]; SHA256_Final(digest,&sha);
        std::ostringstream expected; for (auto c:digest) expected<<std::hex<<std::setfill('0')<<std::setw(2)<<int(c);
        android::base::SetProperty("fox.rm.progress","Verifying "+p.name);
        check(hashDevice(fd,p.size)==expected.str(), "Readback checksum mismatch: "+p.name);
        close(fd); fd=-1; check(unmapped(p.name), "Unmap "+p.name);
        std::cout << p.name << " verified" << std::endl;
    }
    close(input); check(images->ValidateImageMaps(), "Pinned backing files moved");
    writeFile(meta+slot+"/complete", "OK", 0644); unlink((meta+slot+"/installing").c_str());
    if (!regular(meta+"install_status")) writeFile(meta+"install_status", "disabled", 0644);
    labelMetadata(meta); sync(); reconcileProtection(); std::cout << "Installed: " << slot << std::endl;
}

static void list() {
    std::cout << "Stock | physical system | host storage\n";
    for (const auto& slot : slots()) {
        try {
            auto m=metadata(slot); auto name=text(meta+slot+"/name"); if(name.empty()) name=slot;
            std::cout << slot << " | " << name << " | " << partitionSize(*m,"userdata_gsi")/GiB << " GiB data\n";
        } catch(const std::exception&) { std::cout << slot << " | incomplete installation\n"; }
    }
    std::cout << "Default: " << text(prefs+"default") << "\n";
}
#include "protection.h"
static void ensureMainProtection() {
    if(dsuSetting(text("/data/system/users/0/package-restrictions.xml")).state!=3 || text(prefs+"dsu-protection")!="enabled") protectMain(true);
    check(dsuSetting(text("/data/system/users/0/package-restrictions.xml")).state==3,"Main ROM DSU installer is not disabled");
    std::cout << "Main user DSU installer disabled: verified" << std::endl;
}
static void reconcileProtection() {
    if(!mounted("/data")) return;
    bool secondary=false;
    for(const auto& slot:slots()) if(exists(data+slot)) { secondary=true; break; }
    bool owned=text(prefs+"dsu-protection")=="enabled";
    if(secondary) {
        auto current=dsuSetting(text("/data/system/users/0/package-restrictions.xml"));
        if(current.state!=3 || !owned) protectMain(true);
    } else if(owned) protectMain(false);
}
static void probeSuper() {
    auto selectedSource=android::base::GetProperty("fox.rm.source","");
    auto prop=[](const std::string& key,const std::string& value){ android::base::SetProperty("fox.rm.info_"+key,value.substr(0,90)); };
    android::base::SetProperty("fox.rm.error","");
    for(auto key:{"rom","android","build","patch","fingerprint1","fingerprint2","size"}) prop(key,"Unknown");
    RawSuper raw(selectedSource); const auto& source=raw.path;
    auto metadata=android::fs_mgr::ReadMetadata(source,0);
    check(bool(metadata),"Cannot read super metadata");
    uint64_t total=0; size_t count=0;
    for(const auto& p:metadata->partitions) if(p.num_extents) {
        ++count; for(size_t i=0;i<p.num_extents;i++) total+=metadata->extents.at(p.first_extent_index+i).num_sectors*512;
    }
    prop("size",std::to_string(total/(1024*1024))+" MiB / "+std::to_string(count)+" partitions");
    int input=open(source.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW); check(input>=0,"Open selected super");
    std::map<std::string,std::string> values;
    for(const auto& p:metadata->partitions) {
        auto name=android::fs_mgr::GetPartitionName(p);
        if(name!="system_a" && name!="product_a" && name!="system_ext_a") continue;
        if(p.num_extents!=1) continue;
        auto e=metadata->extents.at(p.first_extent_index); if(e.target_type!=0 || e.target_source!=0) continue;
        int control=open("/dev/loop-control",O_RDWR|O_CLOEXEC);
        if(control<0) continue; int number=ioctl(control,LOOP_CTL_GET_FREE); close(control); if(number<0) continue;
        std::string device="/dev/block/loop"+std::to_string(number);
        int loop=open(device.c_str(),O_RDWR|O_CLOEXEC); if(loop<0) continue;
        if(ioctl(loop,LOOP_SET_FD,input)) { close(loop); continue; }
        loop_info64 info{}; info.lo_offset=e.target_data*512; info.lo_sizelimit=e.num_sectors*512; info.lo_flags=LO_FLAGS_READ_ONLY;
        std::string target="/tmp/fox-super-probe"; mkdir(target.c_str(),0700);
        bool mountedOk=false;
        if(!ioctl(loop,LOOP_SET_STATUS64,&info)) {
            mountedOk=!mount(device.c_str(),target.c_str(),"ext4",MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC,"noload");
            if(!mountedOk) mountedOk=!mount(device.c_str(),target.c_str(),"erofs",MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC,nullptr);
        }
        if(mountedOk) {
            for(auto rel:{"/build.prop","/system/build.prop","/etc/build.prop"}) {
                std::ifstream file(target+rel); std::string line; size_t bytes=0;
                while(std::getline(file,line) && (bytes+=line.size())<131072) {
                    auto split=line.find('='); if(split==std::string::npos || line.empty() || line[0]=='#') continue;
                    auto key=line.substr(0,split), value=line.substr(split+1);
                    if(!value.empty() && value.back()=='\r') value.pop_back();
                    if(!values.count(key)) values[key]=value;
                }
            }
            umount(target.c_str());
        }
        ioctl(loop,LOOP_CLR_FD,0); close(loop);
    }
    close(input);
    auto choose=[&](std::initializer_list<const char*> keys){ for(auto key:keys) if(values.count(key) && !values[key].empty()) return values[key]; return std::string("Unknown"); };
    prop("rom",choose({"ro.lineage.version","ro.crdroid.version","ro.modversion","ro.build.display.id","ro.product.system.brand"}));
    prop("android",choose({"ro.build.version.release","ro.system.build.version.release"}));
    prop("build",choose({"ro.build.id","ro.system.build.id"}));
    prop("patch",choose({"ro.build.version.security_patch","ro.system.build.version.security_patch"}));
    auto fingerprint=choose({"ro.build.fingerprint","ro.system.build.fingerprint","ro.product.build.fingerprint"});
    prop("fingerprint1",fingerprint.substr(0,55));
    prop("fingerprint2",fingerprint.size()>55?fingerprint.substr(55,55):"");
}
static void scanSuper() {
    std::vector<std::string> found; size_t visited=0;
    std::function<void(const std::string&,int)> walk=[&](const std::string& path,int depth) {
        DIR* dir=opendir(path.c_str()); if(!dir) return;
        while(auto* entry=readdir(dir)) {
            if(++visited>12000 || found.size()>=16) break;
            std::string name=entry->d_name; if(name.empty() || name[0]=='.') continue;
            std::string file=path+"/"+name; struct stat st{};
            if(lstat(file.c_str(),&st)) continue;
            if(S_ISDIR(st.st_mode) && depth<3 && name!="Android" && name!="Fox") walk(file,depth+1);
            if(!S_ISREG(st.st_mode) || name.size()<4 || name.substr(name.size()-4)!=".img" || file.size()>90) continue;
            int fd=open(file.c_str(),O_RDONLY|O_CLOEXEC); if(fd<0) continue;
            uint32_t magic=0; bool valid=pread(fd,&magic,4,4096)==4 && magic==0x616c4467;
            close(fd); if(valid) found.push_back(file);
        }
        closedir(dir);
    };
    walk("/sdcard",0); std::sort(found.begin(),found.end());
    for(size_t i=0;i<16;i++) {
        std::string key="fox.rm.super"+std::to_string(i);
        android::base::SetProperty(key,i<found.size()?found[i]:"");
        android::base::SetProperty(key+"_present",i<found.size()?"1":"0");
    }
    android::base::SetProperty("fox.rm.super_count",std::to_string(found.size()));
}
static void uiScan() {
    reconcileProtection();
    auto all=slots(); check(all.size()<=16,"More than 16 ROMs; manage extras through CLI");
    std::string def=text(prefs+"default"); if(def.empty()) def="stock";
    std::string stockName=text(prefs+"stock_name"); if(stockName.empty()) stockName="Stock";
    std::string defaultLabel=stockName;
    std::string selected=android::base::GetProperty("fox.rm.selected","stock");
    if(selected!="stock" && std::find(all.begin(),all.end(),selected)==all.end()) {
        selected="stock"; android::base::SetProperty("fox.rm.selected",selected);
    }
    std::string selectedLabel=stockName, selectedDetail="Main ROM - physical system and host data";
    bool selectedComplete=true;
    for(size_t i=0;i<16;++i) {
        std::string index=std::to_string(i), slot=i<all.size()?all[i]:"";
        std::string name=slot, detail=""; bool complete=false;
        if(!slot.empty()) {
            auto stored=text(meta+slot+"/name"); if(!stored.empty()) name=stored;
            try {
                auto m=metadata(slot);
                check(!mounted("/data") || manager(slot)->ValidateImageMaps(), "Backing files missing");
                detail=std::to_string(partitionSize(*m,"userdata_gsi")/GiB)+" GiB private data"; complete=true;
            }
            catch(const std::exception&) { detail="Incomplete - delete to reclaim storage"; }
            if(def==slot) { defaultLabel=name; name+="  [default]"; }
            if(selected==slot) { selectedLabel=stored.empty()?slot:stored; selectedDetail=detail; selectedComplete=complete; }
        }
        android::base::SetProperty("fox.rm.id"+index,slot);
        android::base::SetProperty("fox.rm.name"+index,name);
        android::base::SetProperty("fox.rm.detail"+index,detail);
        android::base::SetProperty("fox.rm.present"+index,slot.empty()?"0":"1");
        android::base::SetProperty("fox.rm.complete"+index,complete?"1":"0");
    }
    android::base::SetProperty("fox.rm.count",std::to_string(all.size()));
    android::base::SetProperty("fox.rm.default",defaultLabel);
    android::base::SetProperty("fox.rm.stock_label",stockName+" (Main ROM)"+(def=="stock"?" [default]":""));
    android::base::SetProperty("fox.rm.default_id",def);
    android::base::SetProperty("fox.rm.selected_name",selectedLabel);
    android::base::SetProperty("fox.rm.selected_detail",selectedDetail);
    android::base::SetProperty("fox.rm.selected_complete",selectedComplete?"1":"0");
    android::base::SetProperty("fox.rm.selected_manage",selected=="stock"?"0":"1");
    android::base::SetProperty("fox.rm.host_ready",mounted("/data")?"1":"0");
    std::string protection="Not enabled";
    try { if(dsuSetting(text("/data/system/users/0/package-restrictions.xml")).state==3) protection="DSU installer disabled (main user)"; } catch(...) {}
    android::base::SetProperty("fox.rm.protection",protection);
}
static int guiInstall() {
    android::base::SetProperty("fox.rm.result","");
    android::base::SetProperty("fox.rm.error","");
    android::base::SetProperty("fox.rm.progress","Preparing installation");
    android::base::SetProperty("fox.rm.busy","1");
    pid_t child=fork(); check(child>=0,"Start installer"); if(child) return 0;
    setsid(); int log=open("/tmp/fox-rom-manager.log",O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
    if(log>=0) { dup2(log,1); dup2(log,2); close(log); }
    std::string error;
    try {
        // The foreground ftls action must finish before the single CLI read.
        // All strings reach execv as arguments, never as interpolated shell code.
        usleep(400000);
        std::string source=android::base::GetProperty("fox.rm.source","");
        while(!source.empty() && (source.back()=='\n'||source.back()=='\r')) source.pop_back();
        check(source.size()<480 && source.find('\n')==std::string::npos,"Image path is too long or contains a newline");
        check(!source.empty() && source[0]=='/',"Choose a super.img first");
        recovery(); int lock=open((prefs+"manager.lock").c_str(),O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
        check(lock>=0 && !flock(lock,LOCK_EX|LOCK_NB),"Another ROM operation is running");
        std::string name=android::base::GetProperty("fox.rm.input_name","Secondary ROM");
        std::string size=android::base::GetProperty("fox.rm.input_size","32");
        check(!size.empty() && size.find_first_not_of("0123456789")==std::string::npos,"Invalid userdata size");
        install(source,name,std::stoull(size)*GiB); uiScan();
    } catch(const std::exception& e) { error=e.what(); }
    android::base::SetProperty("fox.rm.result",error.empty()?"Installation completed":"Installation failed");
    android::base::SetProperty("fox.rm.error",error.substr(0,90));
    android::base::SetProperty("fox.rm.progress",error.empty()?"Verification finished":"Installation stopped");
    android::base::SetProperty("fox.rm.busy","0");
    command({"/system/bin/twrp",error.empty()?"changepage=roms":"changepage=rm_install_finished"});
    _exit(error.empty()?0:1);
}
int main(int argc,char** argv) {
    try {
        if(argc==2 && std::string(argv[1])=="gui-install") return guiInstall();
        recovery(); int lock=open((prefs+"manager.lock").c_str(),O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
        check(lock>=0 && !flock(lock,LOCK_EX|LOCK_NB),"Another ROM operation is running");
        std::string action=argc>1?argv[1]:"list";
        if(action=="list" && argc<=2) list();
        else if(action=="scan" && argc==2) uiScan();
        else if(action=="scan-super" && argc==2) scanSuper();
        else if(action=="probe-super" && argc==2) probeSuper();
        else if(action=="boot-default" && argc==2) {
            auto slot=text(prefs+"default"); if(slot.empty()) slot="stock";
            reconcileProtection(); select(slot,false);
            android::base::SetProperty("fox.rm.error","");
        }
        else if(action=="protect-main" && argc==3) { check(std::string(argv[2])=="on" || std::string(argv[2])=="off","Use on or off"); protectMain(std::string(argv[2])=="on"); uiScan(); }
        else if(action=="ui" && argc==3) {
            std::string op=argv[2], slot=android::base::GetProperty("fox.rm.selected","stock");
            if(op=="boot") select(slot,text(prefs+"default")!=slot);
            else if(op=="default") { select(slot,false); writeFile(prefs+"default",slot); }
            else if(op=="rename") { if(slot!="stock") metadata(slot,false); writeFile(slot=="stock"?prefs+"stock_name":meta+slot+"/name",pretty(android::base::GetProperty("fox.rm.input_name",""))); }
            else if(op=="delete") removeSlot(slot);
            else throw std::runtime_error("Unknown UI action");
            uiScan(); android::base::SetProperty("fox.rm.error","");
        }
        else if(action=="boot-once" && argc==3) select(argv[2],true);
        else if(action=="default" && argc==3) { select(argv[2],false); writeFile(prefs+"default",argv[2]); }
        else if(action=="primary" && argc==2) select("stock",false);
        else if(action=="rename" && argc==4) { metadata(argv[2],false); writeFile(meta+std::string(argv[2])+"/name",pretty(argv[3])); }
        else if(action=="delete" && argc==3) removeSlot(argv[2]);
        else if(action=="install" && argc==5) install(argv[2],argv[3],std::stoull(argv[4])*GiB);
        else throw std::runtime_error("Usage: fox_rom_manager list|boot-once SLOT|default SLOT|primary|rename SLOT NAME|delete SLOT|install SUPER NAME DATA_GiB");
        return 0;
    } catch(const std::exception& e) {
        if(argc==2 && std::string(argv[1])=="gui-install") {
            android::base::SetProperty("fox.rm.result","Unable to start installation");
            android::base::SetProperty("fox.rm.busy","0");
        }
        android::base::SetProperty("fox.rm.error",std::string(e.what()).substr(0,90));
        std::cerr<<"ROM manager: "<<e.what()<<std::endl; return 1;
    }
}
