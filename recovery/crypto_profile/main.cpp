#include "profile.h"
#include "storage_checks.h"

#include <aidl/android/hardware/security/keymint/IKeyMintDevice.h>
#include <aidl/android/hardware/security/keymint/IKeyMintOperation.h>
#include <aidl/android/hardware/security/keymint/SecurityLevel.h>
#include <aidl/android/system/keystore2/IKeystoreSecurityLevel.h>
#include <aidl/android/system/keystore2/IKeystoreService.h>
#include <android-base/file.h>
#include <android-base/properties.h>
#include <android-base/scopeguard.h>
#include <android-base/unique_fd.h>
#include <android/binder_manager.h>
#include <android/binder_status.h>
#include <fs_mgr_dm_linear.h>
#include <fstab/fstab.h>
#include <libdm/dm.h>
#include <liblp/liblp.h>
#include <linux/fscrypt.h>
#include <openssl/mem.h>
#include <openssl/sha.h>

#include <array>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <iterator>
#include <memory>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <set>
#include <sstream>
#include <string>
#include <sys/mount.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using android::base::GetProperty;
using android::base::SetProperty;
using android::base::unique_fd;
using namespace std::chrono_literals;

namespace recovery_crypto {
namespace {

constexpr const char* kStatus = "vendor.recovery.crypto.profile";
constexpr const char* kModeProperty = "ro.recovery.crypto_profile";
constexpr const char* kSelectedFstab = "/tmp/tb373fu_selected.fstab";
constexpr const char* kServices[] = {
    "teei_daemon", "vendor.keymint-beanpod", "vendor.gatekeeper-beanpod", "keystore2",
};
constexpr const char* kParts[] = {
    "system", "vendor", "system_ext", "product", "odm", "my_product", "my_manifest",
    "my_engineering", "my_heytap", "my_carrier", "my_company", "my_stock", "my_region",
};
constexpr size_t kMaxPropertyBytes = 256 * 1024;
constexpr size_t kMaxKeyFileBytes = 64 * 1024;

bool Fail(std::string* error, const std::string& message) {
    *error = message;
    return false;
}

bool ReadInside(const std::string& root, const std::string& relative, size_t limit,
                std::string* output, bool optional, std::string* error) {
    output->clear();
    char resolved[PATH_MAX];
    const std::string requested = root + "/" + relative;
    if (!realpath(requested.c_str(), resolved)) {
        if (optional && errno == ENOENT) return true;
        return Fail(error, "unreadable:" + relative);
    }
    if (std::string(resolved).compare(0, root.size() + 1, root + "/") != 0)
        return Fail(error, "path_escapes_partition:" + relative);
    unique_fd fd(open(resolved, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct stat file{}, directory{};
    if (fd < 0 || fstat(fd.get(), &file) || stat(root.c_str(), &directory) ||
        !S_ISREG(file.st_mode) || file.st_dev != directory.st_dev ||
        file.st_size < 0 || static_cast<uint64_t>(file.st_size) > limit)
        return Fail(error, "invalid_file:" + relative);
    std::array<char, 4096> buffer;
    for (;;) {
        const ssize_t size = TEMP_FAILURE_RETRY(read(fd.get(), buffer.data(), buffer.size()));
        if (size < 0) return Fail(error, "read_failed:" + relative);
        if (!size) return true;
        if (output->size() + size > limit) return Fail(error, "oversized_file:" + relative);
        output->append(buffer.data(), size);
    }
}

bool HashMetadataRecord(const std::string& metadata, const std::string& key_directory,
                        std::string* digest, std::string* error) {
    constexpr const char* kFiles[] = {
        "version", "secdiscardable", "encrypted_key", "keymaster_key_blob",
    };
    SHA256_CTX hash;
    SHA256_Init(&hash);
    for (const char* name : kFiles) {
        std::string contents;
        if (!ReadInside(metadata, key_directory + name, kMaxKeyFileBytes, &contents, false, error))
            return false;
        const uint64_t size = contents.size();
        SHA256_Update(&hash, name, strlen(name));
        SHA256_Update(&hash, &size, sizeof(size));
        SHA256_Update(&hash, contents.data(), contents.size());
    }
    std::array<uint8_t, SHA256_DIGEST_LENGTH> raw{};
    SHA256_Final(raw.data(), &hash);
    constexpr char kHex[] = "0123456789abcdef";
    digest->clear();
    digest->reserve(raw.size() * 2);
    for (uint8_t byte : raw) {
        digest->push_back(kHex[byte >> 4]);
        digest->push_back(kHex[byte & 0xf]);
    }
    return true;
}

bool WriteSelectedFstab(const std::string& contents, std::string* digest, std::string* error) {
    std::array<uint8_t, SHA256_DIGEST_LENGTH> raw{};
    SHA256(reinterpret_cast<const uint8_t*>(contents.data()), contents.size(), raw.data());
    constexpr char kHex[] = "0123456789abcdef";
    digest->clear();
    digest->reserve(raw.size() * 2);
    for (uint8_t byte : raw) {
        digest->push_back(kHex[byte >> 4]);
        digest->push_back(kHex[byte & 0xf]);
    }

    const std::string temporary = std::string(kSelectedFstab) + ".new";
    unlink(temporary.c_str());
    unique_fd fd(open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW,
                      0600));
    if (fd < 0) return Fail(error, "selected_fstab_open_failed");
    size_t offset = 0;
    while (offset < contents.size()) {
        const ssize_t written = TEMP_FAILURE_RETRY(
                write(fd.get(), contents.data() + offset, contents.size() - offset));
        if (written <= 0) return Fail(error, "selected_fstab_write_failed");
        offset += static_cast<size_t>(written);
    }
    if (fsync(fd.get()) != 0) return Fail(error, "selected_fstab_fsync_failed");
    fd.reset();
    if (rename(temporary.c_str(), kSelectedFstab) != 0)
        return Fail(error, "selected_fstab_rename_failed");
    return true;
}

bool DirectoryEmpty(const std::string& path, std::string* error) {
    struct stat info{};
    if (lstat(path.c_str(), &info)) {
        if (errno == ENOENT) return true;
        return Fail(error, "unreadable_ota_directory");
    }
    if (!S_ISDIR(info.st_mode)) return Fail(error, "invalid_ota_directory");
    std::unique_ptr<DIR, int (*)(DIR*)> directory(opendir(path.c_str()), closedir);
    if (!directory) {
        if (errno == ENOENT) return true;
        return Fail(error, "unreadable_ota_directory");
    }
    errno = 0;
    while (dirent* entry = readdir(directory.get())) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
            return Fail(error, "snapshot_entries_present");
    }
    return errno == 0 || Fail(error, "ota_directory_read_failed");
}

bool IdleMetadata(const std::string& root, std::string* error) {
    for (const char* directory : {"ota", "gsi", "gsi/dsu"}) {
        struct stat info{};
        if (!lstat((root + "/" + directory).c_str(), &info)) {
            if (!S_ISDIR(info.st_mode)) return Fail(error, "invalid_metadata_state_directory");
        } else if (errno != ENOENT) return Fail(error, "unreadable_metadata_state_directory");
    }
    // "active" names an installed DSU slot even after it is disabled. Only
    // "booted" indicates guest mappings; host decryption remains separately
    // gated on ro.gsid state, physical partition identity and key verification.
    for (const char* marker : {"ota/snapshot-boot", "ota/rollback-indicator", "gsi/dsu/booted"}) {
        struct stat info{};
        if (!lstat((root + "/" + marker).c_str(), &info))
            return Fail(error, "unsupported_snapshot_or_dsu_state");
        if (errno != ENOENT) return Fail(error, "unreadable_snapshot_state");
    }
    struct stat state_info{};
    if (!lstat((root + "/ota/state").c_str(), &state_info) && !S_ISREG(state_info.st_mode))
        return Fail(error, "invalid_snapshot_state_file");
    std::string state;
    if (!ReadInside(root, "ota/state", 4096, &state, true, error)) return false;
    // Empty proto3 state is None. Legacy literal None is accepted too; every
    // other encoding is rejected instead of interpreting a parse error as idle.
    if (!state.empty() && state != "none" && state != "none\n")
        return Fail(error, "non_idle_or_unsupported_snapshot_state");
    return DirectoryEmpty(root + "/ota/snapshots", error);
}

bool LoadProperties(const std::string& root, bool system, Properties* result, std::string* error,
                    bool required = true) {
    const std::vector<std::string> paths = system
        ? std::vector<std::string>{"system/build.prop", "build.prop", "system/etc/build.prop", "etc/build.prop"}
        : std::vector<std::string>{"build.prop", "etc/build.prop"};
    bool found = false;
    for (const auto& path : paths) {
        std::string text;
        if (!ReadInside(root, path, kMaxPropertyBytes, &text, true, error)) return false;
        if (text.empty()) continue;
        found = true;
        if (text.find("import /my_manifest/build.prop") != std::string::npos ||
            text.find("import /my_product/build.prop") != std::string::npos)
            (*result)["recovery.internal.oplus_import"] = "1";
        Properties file;
        if (!ParseProperties(text, &file, error)) return false;
        for (const auto& [key, value] : file) {
            auto old = result->find(key);
            if (old != result->end() && old->second != value &&
                (key == "ro.build.version.release" || key == "ro.build.version.security_patch" ||
                 key == "ro.system.build.version.release" || key == "ro.system.build.version.security_patch" ||
                 key == "ro.vendor.build.security_patch"))
                return Fail(error, "conflicting_property_files:" + key);
            (*result)[key] = value;
        }
    }
    return found || !required || Fail(error, "no_build_properties");
}

bool EqualFiles(const std::string& vendor, const std::string& relative, std::string* error) {
    std::string installed, bundled;
    if (!ReadInside(vendor, relative, 32 * 1024 * 1024, &installed, false, error) ||
        !ReadInside("/vendor", relative, 32 * 1024 * 1024, &bundled, false, error)) return false;
    if (installed.empty() || installed != bundled)
        return Fail(error, "unsupported_vendor_bundle:" + relative);
    return true;
}

bool CompatibleVendor(const std::string& vendor, std::string* error) {
    for (const char* path : {
             "bin/teei_daemon", "bin/hw/android.hardware.security.keymint@3.0-service.beanpod",
             "bin/hw/android.hardware.gatekeeper-service.beanpod", "lib64/libkeymint.so",
             "lib64/libTEECommon.so", "lib64/libteei_daemon_vfs.so",
             "lib64/libkeymaster_messages.so", "lib64/libkeymaster_portable.so"}) {
        if (!EqualFiles(vendor, path, error)) return false;
    }
    std::unique_ptr<DIR, int (*)(DIR*)> directory(opendir("/vendor/thh/ta"), closedir);
    if (!directory) return Fail(error, "bundled_ta_directory_missing");
    unsigned count = 0;
    for (;;) {
        errno = 0;
        dirent* entry = readdir(directory.get());
        if (!entry) {
            if (errno) return Fail(error, "ta_inventory_read_failed");
            break;
        }
        const std::string name(entry->d_name);
        if (name.size() != 35 || name.substr(32) != ".ta") continue;
        if (name.find_first_not_of("0123456789abcdef", 0) < 32)
            return Fail(error, "invalid_ta_name");
        if (++count > 64 || !EqualFiles(vendor, "thh/ta/" + name, error)) return false;
    }
    return count > 0 || Fail(error, "unverified_ta_inventory");
}

struct VendorFile {
    std::string relative;
    std::string contents;
    mode_t mode;
};

bool WriteVendorFile(const VendorFile& file, std::string* error) {
    const std::string destination = "/vendor/" + file.relative;
    const std::string temporary = destination + ".new";
    unlink(temporary.c_str());
    unique_fd fd(open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW,
                      file.mode));
    if (fd < 0) return Fail(error, "vendor_stack_open_failed:" + file.relative);
    size_t offset = 0;
    while (offset < file.contents.size()) {
        const ssize_t written = TEMP_FAILURE_RETRY(
                write(fd.get(), file.contents.data() + offset, file.contents.size() - offset));
        if (written <= 0) return Fail(error, "vendor_stack_write_failed:" + file.relative);
        offset += static_cast<size_t>(written);
    }
    if (fsync(fd.get()) != 0) return Fail(error, "vendor_stack_fsync_failed:" + file.relative);
    fd.reset();
    if (rename(temporary.c_str(), destination.c_str()) != 0)
        return Fail(error, "vendor_stack_rename_failed:" + file.relative);
    chmod(destination.c_str(), file.mode);
    return true;
}

bool StageInstalledVendorStack(const std::string& vendor, std::string* error) {
    constexpr const char* kExecutables[] = {
        "bin/teei_daemon",
        "bin/hw/android.hardware.security.keymint@3.0-service.beanpod",
        "bin/hw/android.hardware.gatekeeper-service.beanpod",
    };
    constexpr const char* kLibraries[] = {
        "lib64/android.hardware.gatekeeper-V1-ndk.so",
        "lib64/android.hardware.security.keymint-V3-ndk.so",
        "lib64/android.hardware.security.rkp-V3-ndk.so",
        "lib64/android.hardware.security.secureclock-V1-ndk.so",
        "lib64/android.hardware.security.sharedsecret-V1-ndk.so",
        "lib64/lib_android_keymaster_keymint_utils.so",
        "lib64/libcppbor_external.so",
        "lib64/libcppcose_rkp.so",
        "lib64/libimsg_log.so",
        "lib64/libkeymaster_messages.so",
        "lib64/libkeymaster_portable.so",
        "lib64/libkeymint.so",
        "lib64/libpuresoftkeymasterdevice.so",
        "lib64/libsoft_attestation_cert.so",
        "lib64/libTEECommon.so",
        "lib64/libteei_daemon_vfs.so",
        "lib64/vendor.microtrust.hardware.thh@2.0.so",
    };
    std::vector<VendorFile> files;
    for (const char* relative : kExecutables) {
        VendorFile file{relative, {}, 0755};
        if (!ReadInside(vendor, relative, 32 * 1024 * 1024, &file.contents, false, error))
            return false;
        files.push_back(std::move(file));
    }
    for (const char* relative : kLibraries) {
        VendorFile file{relative, {}, 0644};
        if (!ReadInside(vendor, relative, 32 * 1024 * 1024, &file.contents, false, error))
            return false;
        files.push_back(std::move(file));
    }

    const std::string ta_root = vendor + "/thh/ta";
    std::unique_ptr<DIR, int (*)(DIR*)> source(opendir(ta_root.c_str()), closedir);
    if (!source) return Fail(error, "installed_ta_directory_missing");
    unsigned ta_count = 0;
    for (;;) {
        errno = 0;
        dirent* entry = readdir(source.get());
        if (!entry) {
            if (errno) return Fail(error, "installed_ta_inventory_read_failed");
            break;
        }
        const std::string name(entry->d_name);
        const bool trustlet = name.size() == 35 && name.substr(32) == ".ta" &&
                              name.find_first_not_of("0123456789abcdef", 0) >= 32;
        if (!trustlet && name != "isee_model.json") continue;
        if (trustlet && ++ta_count > 64) return Fail(error, "too_many_installed_trustlets");
        VendorFile file{"thh/ta/" + name, {}, 0644};
        if (!ReadInside(vendor, file.relative, 32 * 1024 * 1024, &file.contents, false, error))
            return false;
        files.push_back(std::move(file));
    }
    if (!ta_count) return Fail(error, "installed_ta_inventory_empty");

    std::unique_ptr<DIR, int (*)(DIR*)> target(opendir("/vendor/thh/ta"), closedir);
    if (!target) return Fail(error, "bundled_ta_directory_missing");
    for (;;) {
        errno = 0;
        dirent* entry = readdir(target.get());
        if (!entry) {
            if (errno) return Fail(error, "bundled_ta_inventory_read_failed");
            break;
        }
        const std::string name(entry->d_name);
        if ((name.size() == 35 && name.substr(32) == ".ta") || name == "isee_model.json")
            unlink((std::string("/vendor/thh/ta/") + name).c_str());
    }
    for (const auto& file : files)
        if (!WriteVendorFile(file, error)) return false;
    return true;
}

struct Context {
    std::string scratch;
    std::vector<std::string> mountpoints;
    std::vector<std::string> mapping_names;
    std::unique_ptr<android::fs_mgr::LpMetadata> metadata;
    std::string key_directory;
    std::string fstab_path;
    std::string fstab_contents;
    bool plaintext = false;
    bool namespace_ready = false;

    bool Mount(const std::string& source, const std::string& target, bool require_clean,
               std::string* error) {
        unique_fd fd(open(source.c_str(), O_RDONLY | O_CLOEXEC));
        FilesystemInfo info;
        if (fd < 0 || !InspectFilesystem(fd.get(), require_clean, &info, error)) return false;
        if (mount(source.c_str(), target.c_str(), info.type.c_str(),
                  MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, info.mount_options.c_str()))
            return Fail(error, "readonly_mount_failed:" + target + ":" + std::to_string(errno));
        mountpoints.push_back(target);
        return true;
    }

    bool MountMetadata(std::string* error) {
        const std::string target = scratch + "/metadata";
        struct stat block{}, mounted{};
        if (stat("/dev/block/by-name/metadata", &block) || !S_ISBLK(block.st_mode))
            return Fail(error, "metadata_device_missing");
        if (!stat("/metadata", &mounted) && mounted.st_dev == block.st_rdev) {
            // Existing recovery mount: create a read-only view, never remount
            // or detach the live filesystem or replay an on-disk checkpoint.
            if (mount("/metadata", target.c_str(), nullptr, MS_BIND | MS_REC, nullptr))
                return Fail(error, "metadata_bind_failed");
            mountpoints.push_back(target);
            if (mount(nullptr, target.c_str(), nullptr,
                      MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, nullptr))
                return Fail(error, "metadata_readonly_bind_failed");
        } else if (!Mount("/dev/block/by-name/metadata", target, true, error)) return false;
        return IdleMetadata(target, error);
    }

    bool MountLogical(size_t index, const std::string& suffix, bool optional, std::string* error) {
        const std::string partition_name = std::string(kParts[index]) + suffix;
        const LpMetadataPartition* partition = nullptr;
        for (const auto& item : metadata->partitions) {
            if (android::fs_mgr::GetPartitionName(item) == partition_name) partition = &item;
        }
        if (!partition || partition->num_extents == 0)
            return optional || Fail(error, "active_partition_missing:" + partition_name);
        if (partition->num_extents > 4096 || partition->first_extent_index > metadata->extents.size() ||
            partition->num_extents > metadata->extents.size() - partition->first_extent_index)
            return Fail(error, "invalid_partition_extents");
        android::fs_mgr::CreateLogicalPartitionParams params;
        params.block_device = "/dev/block/by-name/super";
        params.metadata = metadata.get();
        params.partition = partition;
        params.partition_name = partition_name;
        params.device_name = mapping_names[index];
        params.timeout_ms = 1500ms;
        params.force_writable = false;
        android::dm::DmTable table;
        if (!android::fs_mgr::CreateDmTable(params, &table)) return Fail(error, "dm_table_failed");
        table.set_readonly(true);
        std::string path;
        auto& dm = android::dm::DeviceMapper::Instance();
        if (!dm.CreateDevice(params.device_name, table, &path, params.timeout_ms))
            return Fail(error, "readonly_mapping_failed");
        auto info = dm.GetDetailedInfo(params.device_name);
        if (!info || !info->IsReadOnly()) return Fail(error, "mapping_is_not_readonly");
        return Mount(path, scratch + "/" + kParts[index], true, error);
    }

    bool Unmount() {
        bool result = true;
        for (auto it = mountpoints.rbegin(); it != mountpoints.rend(); ++it)
            if (umount(it->c_str())) result = false;
        mountpoints.clear();
        return result;
    }
};

struct FstabCandidate {
    std::string root;
    std::string relative;
    int priority = 100;
};

bool SafeFstabName(const std::string& name) {
    return name.compare(0, 6, "fstab.") == 0 && name.size() <= 128 &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") ==
                   std::string::npos;
}

bool AddFstabDirectory(const std::string& root, const std::string& relative,
                       int priority, std::vector<FstabCandidate>* candidates,
                       std::string* error) {
    const std::string directory_path = root + "/" + relative;
    std::unique_ptr<DIR, int (*)(DIR*)> directory(opendir(directory_path.c_str()), closedir);
    if (!directory) return errno == ENOENT || Fail(error, "fstab_directory_unreadable:" + relative);
    std::vector<std::string> names;
    for (;;) {
        errno = 0;
        dirent* entry = readdir(directory.get());
        if (!entry) {
            if (errno) return Fail(error, "fstab_directory_read_failed:" + relative);
            break;
        }
        const std::string name(entry->d_name);
        if (SafeFstabName(name)) names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    for (const auto& name : names) candidates->push_back({root, relative + "/" + name, priority});
    return true;
}

bool MountMetadataForStartup(std::string* error) {
    unique_fd misc(open("/dev/block/by-name/misc", O_RDONLY | O_CLOEXEC));
    if (misc < 0 || !CheckIdleVirtualAb(misc.get(), error)) return false;
    unique_fd fd(open("/dev/block/by-name/metadata", O_RDONLY | O_CLOEXEC));
    FilesystemInfo filesystem;
    if (fd < 0 || !InspectFilesystem(fd.get(), false, &filesystem, error)) return false;
    if ((filesystem.type != "f2fs" && filesystem.type != "ext4") || !filesystem.replay_safe)
        return Fail(error, "metadata_requires_manual_filesystem_check");
    struct stat device{}, directory{};
    if (fstat(fd.get(), &device) || !S_ISBLK(device.st_mode))
        return Fail(error, "metadata_device_missing");
    if (!stat("/metadata", &directory) && directory.st_dev == device.st_rdev) {
        struct statvfs filesystem_flags{};
        if (statvfs("/metadata", &filesystem_flags)) return Fail(error, "metadata_mount_state_unreadable");
        if ((filesystem_flags.f_flag & ST_RDONLY) && !filesystem.clean)
            return Fail(error, "readonly_metadata_needs_normal_recovery");
        return true;
    }
    if (mkdir("/metadata", 0770) && errno != EEXIST) return Fail(error, "metadata_mountpoint_missing");
    // This is the same ordinary Metadata mount recovery normally performs.
    // Let the kernel replay a valid journal/checkpoint before inspecting OTA
    // state; never read a stale norecovery view as if it were an idle filesystem.
    if (mount("/dev/block/by-name/metadata", "/metadata", filesystem.type.c_str(),
              MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_NOATIME, nullptr))
        return Fail(error, "normal_metadata_mount_failed:" + std::to_string(errno));
    return true;
}

bool ReadEncryptionPolicy(Context* context, std::string* error) {
    const auto hardware = GetProperty("ro.hardware", "");
    if (!hardware.empty() &&
        hardware.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                std::string::npos) {
        return Fail(error, "invalid_hardware_identifier");
    }

    std::vector<FstabCandidate> candidates;
    std::set<std::string> seen;
    const auto add = [&](const std::string& root, const std::string& relative, int priority) {
        const std::string path = root + "/" + relative;
        if (!seen.insert(path).second || access(path.c_str(), R_OK) != 0) return;
        candidates.push_back({root, relative, priority});
    };
    const std::vector<std::string> roots = {
        context->scratch + "/vendor", context->scratch + "/odm",
        context->scratch + "/system", context->scratch + "/product",
    };
    for (const auto& root : roots) {
        if (!hardware.empty()) {
            add(root, "etc/fstab." + hardware, 0);
            add(root, "system/etc/fstab." + hardware, 0);
        }
        int priority = 10;
        for (const char* name : {"fstab.mt8792", "fstab.mt6897", "fstab.default"}) {
            add(root, std::string("etc/") + name, priority);
            add(root, std::string("system/etc/") + name, priority);
            priority += 10;
        }
    }
    for (const auto& root : roots) {
        if (!AddFstabDirectory(root, "etc", 100, &candidates, error) ||
            !AddFstabDirectory(root, "system/etc", 100, &candidates, error)) return false;
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const auto& left, const auto& right) {
                         return left.priority < right.priority;
                     });

    std::string last_error = "fstab_has_no_usable_data_entry";
    std::string selected_policy;
    std::string selected_directory;
    std::string selected_path;
    std::string selected_contents;
    int selected_priority = -1;
    for (const auto& candidate : candidates) {
        if (selected_priority >= 0 && candidate.priority > selected_priority) break;
        std::string contents;
        std::string candidate_error;
        if (!ReadInside(candidate.root, candidate.relative, kMaxPropertyBytes, &contents, true,
                        &candidate_error)) {
            last_error = candidate_error;
            continue;
        }
        if (contents.empty()) continue;
        android::fs_mgr::Fstab fstab;
        // This only parses flags. Never invoke mount/check/format/resize actions
        // from the installed ROM's fstab during profile discovery.
        if (!android::fs_mgr::ReadFstabFromFile(candidate.root + "/" + candidate.relative, &fstab)) {
            last_error = "invalid_fstab:" + candidate.relative;
            continue;
        }
        std::string candidate_directory;
        std::string data_policy;
        std::string metadata_policy;
        std::string data_line;
        std::string metadata_line;
        bool data_is_derived = false;
        const auto original_line = [&](const std::string& block_device,
                                       const std::string& mount_point) {
            std::istringstream input(contents);
            std::string line;
            while (std::getline(input, line)) {
                std::istringstream fields(line);
                std::string block, mount;
                if (fields >> block >> mount && block == block_device && mount == mount_point)
                    return line;
            }
            return std::string();
        };
        bool candidate_valid = true;
        for (const auto& entry : fstab) {
            if (entry.mount_point == "/metadata") {
                metadata_policy = entry.blk_device + "|" + entry.fs_type;
                metadata_line = original_line(entry.blk_device, entry.mount_point);
                continue;
            }
            if (entry.mount_point != "/data") continue;
            const bool derived = entry.blk_device.find("dm-userdata") != std::string::npos ||
                                 entry.blk_device.compare(0, 13, "/dev/block/dm") == 0;
            if (!data_policy.empty() && !data_is_derived && derived) continue;
            if (entry.fs_type != "f2fs" && entry.fs_type != "ext4") {
                last_error = "unsupported_data_filesystem:" + candidate.relative;
                candidate_valid = false;
                break;
            }
            const std::string& directory = entry.metadata_key_dir;
            if (directory.compare(0, 10, "/metadata/") != 0 || directory.size() > 200 ||
                directory.find("..") != std::string::npos ||
                directory.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-/") !=
                        std::string::npos) {
                last_error = "unsupported_metadata_key_directory:" + candidate.relative;
                candidate_valid = false;
                break;
            }
            std::string relative = directory.substr(10);
            while (!relative.empty() && relative.back() == '/') relative.pop_back();
            if (relative.empty()) {
                last_error = "invalid_metadata_key_directory:" + candidate.relative;
                candidate_valid = false;
                break;
            }
            relative += "/key/";
            if (!candidate_directory.empty() && candidate_directory != relative) {
                last_error = "conflicting_data_fstab_entries:" + candidate.relative;
                candidate_valid = false;
                break;
            }
            candidate_directory = relative;
            data_policy = entry.blk_device + "|" + entry.fs_type + "|" + entry.metadata_key_dir +
                          "|" + entry.encryption_options + "|" +
                          entry.metadata_encryption_options;
            data_line = original_line(entry.blk_device, entry.mount_point);
            data_is_derived = derived;
        }
        if (!candidate_valid || candidate_directory.empty() || metadata_policy.empty() ||
            data_line.empty() || metadata_line.empty()) continue;
        const std::string policy = data_policy + "|" + metadata_policy;
        if (selected_policy.empty()) {
            selected_policy = policy;
            selected_priority = candidate.priority;
            selected_directory = candidate_directory;
            selected_path = candidate.root + "/" + candidate.relative;
            selected_contents = metadata_line + "\n" + data_line + "\n";
        } else if (selected_policy != policy) {
            return Fail(error, "conflicting_installed_fstab_policies:" + candidate.relative);
        }
    }
    if (selected_policy.empty())
        return Fail(error, candidates.empty() ? "installed_rom_fstab_not_found" : last_error);
    context->key_directory = selected_directory;
    context->fstab_path = selected_path;
    context->fstab_contents = selected_contents;
    return true;
}

std::string FilterCommaList(const std::string& input,
                            const std::vector<std::string>& rejected_prefixes) {
    std::istringstream stream(input);
    std::string item, output;
    while (std::getline(stream, item, ',')) {
        bool rejected = false;
        for (const auto& prefix : rejected_prefixes)
            if (item == prefix || item.compare(0, prefix.size(), prefix) == 0) rejected = true;
        if (rejected || item.empty()) continue;
        if (!output.empty()) output += ',';
        output += item;
    }
    return output;
}

bool SanitizePlaintextFstab(Context* context, std::string* error) {
    std::istringstream input(context->fstab_contents);
    std::string line, output;
    bool found_data = false;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        std::vector<std::string> values;
        std::string value;
        while (fields >> value) values.push_back(value);
        if (values.size() < 5) return Fail(error, "plaintext_fstab_parse_failed");
        if (values[1] == "/data") {
            values[0] = "/dev/block/by-name/userdata";
            values[3] = FilterCommaList(values[3], {"inlinecrypt"});
            values[4] = FilterCommaList(values[4], {"fileencryption=", "metadata_encryption=",
                                                     "keydirectory=", "forceencrypt=", "encryptable="});
            found_data = true;
        }
        for (size_t index = 0; index < values.size(); ++index) {
            if (index) output += ' ';
            output += values[index];
        }
        output += '\n';
    }
    if (!found_data) return Fail(error, "plaintext_data_entry_missing");
    context->fstab_contents = output;
    return true;
}

bool RawDataIsPlaintext(Context* context) {
    const std::string mount_point = context->scratch + "/data_plain";
    if (mkdir(mount_point.c_str(), 0700) != 0 && errno != EEXIST) return false;
    constexpr unsigned long flags = MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC;
    bool mounted = mount("/dev/block/by-name/userdata", mount_point.c_str(), "f2fs", flags,
                         "norecovery") == 0;
    if (!mounted)
        mounted = mount("/dev/block/by-name/userdata", mount_point.c_str(), "ext4", flags,
                        "noload") == 0;
    if (!mounted) {
        rmdir(mount_point.c_str());
        return false;
    }
    auto cleanup = android::base::make_scope_guard([&]() {
        umount2(mount_point.c_str(), MNT_DETACH);
        rmdir(mount_point.c_str());
    });
    for (const char* relative : {"system_de/0", "misc_de/0", "media/0"}) {
        const std::string path = mount_point + "/" + relative;
        unique_fd directory(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (directory < 0) {
            if (errno == ENOENT) continue;
            return false;
        }
        struct fscrypt_get_policy_ex_arg policy {};
        policy.policy_size = sizeof(policy.policy);
        if (ioctl(directory.get(), FS_IOC_GET_ENCRYPTION_POLICY_EX, &policy) == 0) return false;
        if (errno != ENODATA && errno != ENOTTY && errno != EOPNOTSUPP) return false;
    }
    return true;
}

bool Discover(Context* context, Profile* profile, std::string* error) {
    if (!context->namespace_ready) {
        if (unshare(CLONE_NEWNS) || mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr))
            return Fail(error, "private_namespace_failed");
        context->namespace_ready = true;
    }
    const std::string suffix = GetProperty("ro.boot.slot_suffix", "");
    if (suffix != "_a" && suffix != "_b") return Fail(error, "unknown_booted_slot");
    const auto gsi = GetProperty("ro.gsid.image_running", "0");
    if ((gsi != "0" && gsi != "false") || !GetProperty("ro.gsid.dsu_slot", "").empty())
        return Fail(error, "dsu_not_supported");
    unique_fd misc(open("/dev/block/by-name/misc", O_RDONLY | O_CLOEXEC));
    unique_fd super(open("/dev/block/by-name/super", O_RDONLY | O_CLOEXEC));
    const uint32_t slot = suffix == "_a" ? 0 : 1;
    if (misc < 0 || super < 0 || !CheckIdleVirtualAb(misc.get(), error) ||
        !CheckSuperGeometry(super.get(), slot, error) || !context->MountMetadata(error)) return false;
    context->metadata = android::fs_mgr::ReadMetadata("/dev/block/by-name/super", slot);
    if (!context->metadata || context->metadata->partitions.size() > 128 ||
        context->metadata->extents.size() > 4096 || context->metadata->block_devices.size() != 1 ||
        (context->metadata->header.flags & LP_HEADER_FLAG_OVERLAYS_ACTIVE))
        return Fail(error, "unsupported_logical_metadata");
    for (size_t i = 0; i < std::size(kParts); ++i)
        if (!context->MountLogical(i, suffix, i >= 2, error)) return false;
    Properties system, vendor;
    if (!LoadProperties(context->scratch + "/system", true, &system, error) ||
        !LoadProperties(context->scratch + "/vendor", false, &vendor, error)) return false;
    if (!ResolveProfile(system, vendor, profile, error)) return false;
    std::string vendor_patch_override;
    for (const char* name : {"vendor", "system_ext", "product", "odm", "my_product",
                             "my_manifest", "my_engineering", "my_heytap", "my_carrier",
                             "my_company", "my_stock", "my_region"}) {
        const std::string root = context->scratch + "/" + name;
        bool mounted = false;
        for (const auto& item : context->mountpoints) if (item == root) mounted = true;
        if (!mounted) continue;
        Properties extra;
        if (!LoadProperties(root, false, &extra, error, false)) return false;
        const bool is_oplus_overlay = (strcmp(name, "my_manifest") == 0 ||
                                       strcmp(name, "my_product") == 0);
        for (const auto& key : {"ro.build.version.release", "ro.build.version.security_patch"}) {
            const auto found = extra.find(key);
            if (found == extra.end()) continue;
            const std::string& base = (std::string(key) == "ro.build.version.release")
                                      ? profile->release : profile->system_patch;
            if (found->second == base) continue;
            if (is_oplus_overlay) {
                system[key] = found->second;
                const std::string sys_key = std::string("ro.system.") + (key + 3);
                if (system.find(sys_key) != system.end())
                    system[sys_key] = found->second;
                fprintf(stderr, "crypto_profile: applying %s override %s=%s (was %s)\n",
                        name, key, found->second.c_str(), base.c_str());
            } else {
                fprintf(stderr, "crypto_profile: ignoring %s %s=%s mismatch (system=%s)\n",
                        name, key, found->second.c_str(), base.c_str());
            }
        }
        const auto vendor_patch = extra.find("ro.vendor.build.security_patch");
        if (strcmp(name, "vendor") != 0 && vendor_patch != extra.end()) {
            if (!vendor_patch_override.empty() && vendor_patch_override != vendor_patch->second)
                return Fail(error, "conflicting_vendor_patch_overlays");
            vendor_patch_override = vendor_patch->second;
        }
    }
    if (!vendor_patch_override.empty())
        vendor["ro.vendor.build.security_patch"] = vendor_patch_override;
    const auto is_oplus_fingerprint = [](const std::string& value) {
        return value.find("oplus/") != std::string::npos ||
               value.find("OPLUS/") != std::string::npos ||
               value.find("ColorOS/") != std::string::npos ||
               value.find("coloros/") != std::string::npos;
    };
    const auto build_fingerprint = system.find("ro.build.fingerprint");
    const auto system_fingerprint = system.find("ro.system.build.fingerprint");
    const bool build_is_oplus = build_fingerprint != system.end() &&
                                is_oplus_fingerprint(build_fingerprint->second);
    const bool system_is_oplus = system_fingerprint != system.end() &&
                                 is_oplus_fingerprint(system_fingerprint->second);
    if (build_fingerprint != system.end() && system_fingerprint != system.end() &&
        build_is_oplus != system_is_oplus)
        fprintf(stderr, "crypto_profile: mixed Oplus/base fingerprint (port build), continuing\n");
    const bool oplus_fingerprint = build_is_oplus || system_is_oplus;
    if (vendor_patch_override.empty() &&
        (oplus_fingerprint || system.find("recovery.internal.oplus_import") != system.end() ||
             vendor.find("recovery.internal.oplus_import") != vendor.end() ||
             system.find("ro.build.version.oplusrom") != system.end() ||
             system.find("ro.build.version.oplusrom.display") != system.end())) {
        const auto system_patch = system.find("ro.build.version.security_patch");
        if (system_patch == system.end()) return Fail(error, "oplus_system_patch_missing");
        vendor["ro.vendor.build.security_patch"] = system_patch->second;
        fprintf(stderr, "crypto_profile: using Oplus imported vendor patch=%s\n",
                system_patch->second.c_str());
    }
    if (!ResolveProfile(system, vendor, profile, error)) return false;
    if (!ReadEncryptionPolicy(context, error)) return false;
    if (RawDataIsPlaintext(context)) {
        if (!SanitizePlaintextFstab(context, error)) return false;
        context->plaintext = true;
        fprintf(stderr, "crypto_profile: detected plaintext userdata; skipping KeyMint\n");
        return true;
    }
    std::string vendor_warning;
    if (!CompatibleVendor(context->scratch + "/vendor", &vendor_warning)) {
        // Installed vendor files are useful provenance, but a byte mismatch is
        // not itself a compatibility verdict. The bundled recovery stack is
        // admitted only after it authenticates the original metadata record.
        fprintf(stderr, "crypto_profile: vendor_bundle=%s; requiring direct KeyMint proof\n",
                vendor_warning.c_str());
        if (!StageInstalledVendorStack(context->scratch + "/vendor", error)) return false;
        fprintf(stderr, "crypto_profile: staged installed vendor crypto stack\n");
    }
    fprintf(stderr, "crypto_profile: selected_fstab=%s\n", context->fstab_path.c_str());
    return true;
}

ndk::SpAIBinder WaitForBinder(const char* name, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        ndk::SpAIBinder binder(AServiceManager_checkService(name));
        if (binder.get()) return binder;
        usleep(100000);
    } while (std::chrono::steady_clock::now() < deadline);
    return {};
}

bool ProbeMetadata(const std::string& metadata, const std::string& key_dir, std::string* error) {
    using namespace aidl::android::hardware::security::keymint;
    std::string version, blob_string, secdiscardable, encrypted;
    if (!ReadInside(metadata, key_dir + "version", 16, &version, false, error) ||
        !ReadInside(metadata, key_dir + "keymaster_key_blob", 32768, &blob_string, false, error) ||
        !ReadInside(metadata, key_dir + "secdiscardable", 16384, &secdiscardable, false, error) ||
        !ReadInside(metadata, key_dir + "encrypted_key", 512, &encrypted, false, error)) return false;
    if ((version != "1" && version != "1\n") || blob_string.empty() || secdiscardable.size() != 16384 ||
        encrypted.size() < 28) return Fail(error, "unsupported_metadata_key_record");
    std::vector<uint8_t> app_id(SHA512_DIGEST_LENGTH), plaintext, tail;
    auto erase = android::base::make_scope_guard([&]() {
        OPENSSL_cleanse(secdiscardable.data(), secdiscardable.size());
        OPENSSL_cleanse(app_id.data(), app_id.size());
        OPENSSL_cleanse(plaintext.data(), plaintext.size());
        OPENSSL_cleanse(tail.data(), tail.size());
    });
    std::array<uint8_t, SHA512_CBLOCK> prefix{};
    constexpr char domain[] = "Android secdiscardable SHA512";
    memcpy(prefix.data(), domain, sizeof(domain) - 1);
    SHA512_CTX hash;
    SHA512_Init(&hash);
    SHA512_Update(&hash, prefix.data(), prefix.size());
    SHA512_Update(&hash, secdiscardable.data(), secdiscardable.size());
    SHA512_Final(app_id.data(), &hash);
    const std::string instance = std::string(IKeyMintDevice::descriptor) + "/default";
    ndk::SpAIBinder binder = WaitForBinder(instance.c_str(), 20s);
    auto device = IKeyMintDevice::fromBinder(binder);
    if (!device) return Fail(error, "keymint_not_registered");
    std::vector<uint8_t> blob(blob_string.begin(), blob_string.end());
    std::vector<KeyCharacteristics> characteristics;
    auto status = device->getKeyCharacteristics(blob, app_id, {}, &characteristics);
    if (!status.isOk()) return Fail(error, "metadata_characteristics_refused:" + std::to_string(status.getServiceSpecificError()));
    for (const auto& entry : characteristics) {
        for (const auto& param : entry.authorizations) {
            if (param.tag == Tag::USAGE_COUNT_LIMIT || param.tag == Tag::MAX_USES_PER_BOOT ||
                param.tag == Tag::MIN_SECONDS_BETWEEN_OPS)
                return Fail(error, "usage_limited_metadata_key");
        }
    }
    auto parameter = [](Tag tag, KeyParameterValue value) {
        KeyParameter result;
        result.tag = tag;
        result.value = std::move(value);
        return result;
    };
    std::vector<KeyParameter> parameters = {
        parameter(Tag::APPLICATION_ID, KeyParameterValue::make<KeyParameterValue::blob>(app_id)),
        parameter(Tag::ALGORITHM, KeyParameterValue::make<KeyParameterValue::algorithm>(Algorithm::AES)),
        parameter(Tag::BLOCK_MODE, KeyParameterValue::make<KeyParameterValue::blockMode>(BlockMode::GCM)),
        parameter(Tag::PADDING, KeyParameterValue::make<KeyParameterValue::paddingMode>(PaddingMode::NONE)),
        parameter(Tag::MAC_LENGTH, KeyParameterValue::make<KeyParameterValue::integer>(128)),
        parameter(Tag::NONCE, KeyParameterValue::make<KeyParameterValue::blob>(
            std::vector<uint8_t>(encrypted.begin(), encrypted.begin() + 12))),
    };
    BeginResult begin;
    status = device->begin(KeyPurpose::DECRYPT, blob, parameters, std::nullopt, &begin);
    // Never call upgradeKey: an incompatible startup profile must not convert
    // the original record into a form the installed ROM can no longer use.
    if (!status.isOk() || !begin.operation)
        return Fail(error, "metadata_begin_refused:" + std::to_string(status.getServiceSpecificError()));
    auto abort = android::base::make_scope_guard([&]() { begin.operation->abort(); });
    std::vector<uint8_t> ciphertext(encrypted.begin() + 12, encrypted.end());
    status = begin.operation->update(ciphertext, std::nullopt, std::nullopt, &plaintext);
    if (!status.isOk()) return Fail(error, "metadata_update_refused");
    status = begin.operation->finish(std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, &tail);
    if (!status.isOk()) return Fail(error, "metadata_authentication_failed");
    abort.Disable();
    if (plaintext.size() + tail.size() != 32 && plaintext.size() + tail.size() != 64)
        return Fail(error, "unsupported_metadata_key_length");
    return true;
}

bool ProbeServiceStack(std::string* error) {
    namespace keymint = aidl::android::hardware::security::keymint;
    namespace ks2 = aidl::android::system::keystore2;
    constexpr const char* kKeystore = "android.system.keystore2.IKeystoreService/default";
    constexpr const char* kGatekeeper = "android.hardware.gatekeeper.IGatekeeper/default";
    constexpr const char* kAuthorization = "android.security.authorization";

    auto binder = WaitForBinder(kKeystore, 20s);
    auto keystore = ks2::IKeystoreService::fromBinder(binder);
    if (!keystore) return Fail(error, "keystore2_not_registered");
    std::shared_ptr<ks2::IKeystoreSecurityLevel> security_level;
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    do {
        auto status = keystore->getSecurityLevel(keymint::SecurityLevel::TRUSTED_ENVIRONMENT,
                                                 &security_level);
        if (status.isOk() && security_level) break;
        security_level.reset();
        usleep(200000);
    } while (std::chrono::steady_clock::now() < deadline);
    if (!security_level) return Fail(error, "keystore2_tee_security_level_unavailable");
    if (!WaitForBinder(kGatekeeper, 10s).get()) return Fail(error, "gatekeeper_not_registered");
    if (!WaitForBinder(kAuthorization, 10s).get()) return Fail(error, "authorization_not_registered");
    return true;
}

struct Report {
    uint32_t magic = 0x43505246;
    bool success = false;
    bool plaintext = false;
    char release[16]{};
    char system_patch[16]{};
    char vendor_patch[16]{};
    char metadata_digest[65]{};
    char fstab_digest[65]{};
    char error[192]{};
};

bool ServicesStopped() {
    for (const auto* name : kServices) {
        const auto state = GetProperty(std::string("init.svc.") + name, "stopped");
        if (state != "stopped") return false;
    }
    return true;
}

bool WaitChildUntil(pid_t child, int* status, std::chrono::steady_clock::time_point deadline) {
    do {
        const pid_t result = waitpid(child, status, WNOHANG);
        if (result == child) return true;
        if (result < 0 && errno != EINTR) return false;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        usleep(10000);
    } while (true);
}

bool ResetProperty(const char* key, const std::string& value,
                   std::chrono::steady_clock::time_point deadline) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    pid_t child = fork();
    if (child == 0) {
        execl("/system/bin/resetprop", "resetprop", "-n", key, value.c_str(), nullptr);
        _exit(127);
    }
    if (child < 0) return false;
    int status = 0;
    if (!WaitChildUntil(child, &status, deadline)) {
        kill(child, SIGKILL);
        WaitChildUntil(child, &status, std::chrono::steady_clock::now() + 250ms);
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 && GetProperty(key, "") == value;
}

int Run(const std::string& mode) {
    const auto deadline = std::chrono::steady_clock::now() + 100s;
    const bool prepare = mode == "--prepare", verify = mode == "--verify";
    const bool check_key = verify || mode == "--check";
    if ((prepare || verify) && GetProperty(kModeProperty, "") != "adaptive") {
        fprintf(stderr, "crypto_profile: adaptive mode is not enabled\n");
        return 1;
    }
    if (prepare && !ServicesStopped()) {
        fprintf(stderr, "crypto_profile: refusing to reconfigure an initialized TEE\n");
        return 1;
    }
    if (verify && GetProperty(kStatus, "") != "configured") return 1;
    const std::string tag = "rcrypto_" + std::to_string(getpid());
    const std::string scratch = "/tmp/" + tag;
    auto& dm = android::dm::DeviceMapper::Instance();
    Context context;
    context.scratch = scratch;
    for (const char* part : kParts) {
        const std::string name = tag + "_" + part;
        if (dm.GetState(name) != android::dm::DmDeviceState::INVALID) return 1;
        context.mapping_names.push_back(name);
    }
    if (mkdir(scratch.c_str(), 0700)) return 1;
    std::vector<std::string> directories{scratch + "/metadata"};
    for (const auto* part : kParts) directories.push_back(scratch + "/" + part);
    for (const auto& dir : directories) if (mkdir(dir.c_str(), 0700)) return 1;
    int descriptors[2];
    if (pipe2(descriptors, O_CLOEXEC)) return 1;
    unique_fd read_end(descriptors[0]), write_end(descriptors[1]);
    pid_t child = fork();
    if (child == 0) {
        read_end.reset();
        Profile profile;
        std::string error;
        // Plaintext userdata does not require Metadata or KeyMint. Probe it in
        // a private namespace before encrypted-storage checkpoint checks.
        bool ok = true;
        if (prepare) {
            if (unshare(CLONE_NEWNS) || mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr)) {
                ok = Fail(&error, "private_namespace_failed");
            } else {
                context.namespace_ready = true;
                if (RawDataIsPlaintext(&context)) {
                    context.plaintext = true;
                    context.fstab_path = "generated:plaintext";
                    context.fstab_contents =
                        "/dev/block/by-name/metadata /metadata f2fs "
                        "noatime,nosuid,nodev,discard wait,check,formattable,first_stage_mount\n"
                        "/dev/block/by-name/userdata /data f2fs "
                        "noatime,nosuid,nodev,discard,noflush_merge,fsync_mode=nobarrier "
                        "wait,check,formattable,quota,latemount,resize,reservedsize=128m,checkpoint=fs,fsverity\n";
                    fprintf(stderr, "crypto_profile: detected plaintext userdata before metadata checks\n");
                } else {
                    ok = MountMetadataForStartup(&error);
                }
            }
        }
        if (ok && !context.plaintext) ok = Discover(&context, &profile, &error);
        std::string fstab_digest;
        if (ok) ok = WriteSelectedFstab(context.fstab_contents, &fstab_digest, &error);
        if (ok && verify && (GetProperty("ro.build.version.release", "") != profile.release ||
            GetProperty("ro.build.version.security_patch", "") != profile.system_patch ||
            GetProperty("ro.vendor.build.security_patch", "") != profile.vendor_patch))
            ok = Fail(&error, "configured_profile_changed");
        if (ok && verify &&
            GetProperty("vendor.recovery.crypto.fstab_digest", "") != fstab_digest)
            ok = Fail(&error, "configured_fstab_changed");
        std::string metadata_digest;
        if (ok && check_key && !context.plaintext) {
            std::string digest_after;
            ok = HashMetadataRecord(scratch + "/metadata", context.key_directory,
                                    &metadata_digest, &error) &&
                 ProbeMetadata(scratch + "/metadata", context.key_directory, &error) &&
                 ProbeServiceStack(&error) &&
                 HashMetadataRecord(scratch + "/metadata", context.key_directory,
                                    &digest_after, &error);
            if (ok && metadata_digest != digest_after)
                ok = Fail(&error, "metadata_key_changed_during_probe");
        }
        if (!context.Unmount()) ok = Fail(&error, "readonly_mount_cleanup_failed");
        Report report;
        report.success = ok;
        report.plaintext = context.plaintext;
        snprintf(report.release, sizeof(report.release), "%s", profile.release.c_str());
        snprintf(report.system_patch, sizeof(report.system_patch), "%s", profile.system_patch.c_str());
        snprintf(report.vendor_patch, sizeof(report.vendor_patch), "%s", profile.vendor_patch.c_str());
        snprintf(report.metadata_digest, sizeof(report.metadata_digest), "%s", metadata_digest.c_str());
        snprintf(report.fstab_digest, sizeof(report.fstab_digest), "%s", fstab_digest.c_str());
        snprintf(report.error, sizeof(report.error), "%s", error.c_str());
        const bool delivered = android::base::WriteFully(write_end.get(), &report, sizeof(report));
        _exit(ok && delivered ? 0 : 1);
    }
    write_end.reset();
    Report report;
    bool received = false;
    bool reaped = child < 0;
    int status = 0;
    if (child > 0) {
        pollfd descriptor{read_end.get(), POLLIN, 0};
        fcntl(read_end.get(), F_SETFL, O_NONBLOCK);
        const auto io_deadline = std::chrono::steady_clock::now() + 90s;
        while (std::chrono::steady_clock::now() < io_deadline) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                io_deadline - std::chrono::steady_clock::now()).count();
            const int result = poll(&descriptor, 1, remaining > 0 ? remaining : 0);
            if (result > 0) {
                // The report is smaller than PIPE_BUF, so its write is atomic.
                received = read(read_end.get(), &report, sizeof(report)) == static_cast<ssize_t>(sizeof(report));
                break;
            }
            if (!result || errno != EINTR) break;
        }
        if (!received) kill(child, SIGKILL);
        reaped = WaitChildUntil(child, &status, deadline);
        if (!reaped) {
            kill(child, SIGKILL);
            reaped = WaitChildUntil(child, &status, std::chrono::steady_clock::now() + 250ms);
        }
    }
    bool cleaned = reaped;
    if (reaped) {
        for (const auto& name : context.mapping_names) {
            if (dm.GetState(name) != android::dm::DmDeviceState::INVALID && !dm.DeleteDevice(name, 500ms)) cleaned = false;
        }
        for (auto it = directories.rbegin(); it != directories.rend(); ++it) if (rmdir(it->c_str())) cleaned = false;
        if (rmdir(scratch.c_str())) cleaned = false;
    }
    bool ok = child > 0 && received && report.magic == 0x43505246 && report.success &&
              WIFEXITED(status) && WEXITSTATUS(status) == 0 && cleaned;
    if (ok && prepare) {
        if (report.plaintext) {
            ok = SetProperty("vendor.recovery.crypto.fstab", kSelectedFstab) &&
                 SetProperty("vendor.recovery.crypto.fstab_digest", report.fstab_digest) &&
                 SetProperty(kStatus, "plaintext") && SetProperty("crypto.ready", "1");
        } else if (!ServicesStopped() ||
            !ResetProperty("ro.build.version.release", report.release, deadline) ||
            !ResetProperty("ro.build.version.security_patch", report.system_patch, deadline) ||
            !ResetProperty("ro.vendor.build.security_patch", report.vendor_patch, deadline) ||
            !SetProperty("vendor.recovery.crypto.fstab", kSelectedFstab) ||
            !SetProperty("vendor.recovery.crypto.fstab_digest", report.fstab_digest) ||
            !SetProperty(kStatus, "configured")) ok = false;
        if (ok && !report.plaintext) {
            // ctl.start is handled while init waits for exec. A queued property
            // action could otherwise run after the early-boot verification gate.
            for (const char* service : kServices) {
                if (std::chrono::steady_clock::now() >= deadline || !SetProperty("ctl.start", service)) {
                    ok = false;
                    break;
                }
            }
        }
    } else if (ok && verify) {
        ok = (report.metadata_digest[0] == '\0' ||
              SetProperty("vendor.recovery.crypto.metadata_digest", report.metadata_digest)) &&
             SetProperty(kStatus, "ready") && SetProperty("crypto.ready", "1");
    }
    if (!ok && (prepare || verify)) SetProperty(kStatus, "blocked");
    const char* failure = !reaped ? "worker_cleanup_pending" :
        (!received ? "worker_failed_or_timed_out" : (report.error[0] ? report.error : "profile_commit_failed"));
    const char* success_status = report.plaintext ? "plaintext" : (prepare ? "configured" : "verified");
    printf("crypto_profile: status=%s release=%s system_patch=%s vendor_patch=%s key_check=%s error=%s\n",
           ok ? success_status : "blocked", report.release, report.system_patch,
           report.vendor_patch, check_key ? "requested" : "not_requested", ok ? "" : failure);
    return ok ? 0 : 1;
}

}  // namespace
}  // namespace recovery_crypto

int main(int argc, char** argv) {
    const std::string mode = argc == 2 ? argv[1] : "--inspect";
    if (argc == 2 && mode == "--prepare") {
        unique_fd log(open("/tmp/tb373fu_crypto_prepare.log",
                           O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (log < 0 || dup2(log.get(), STDOUT_FILENO) < 0 || dup2(log.get(), STDERR_FILENO) < 0)
            return 1;
    }
    if (argc == 2 && mode == "--check-metadata-storage") {
        unique_fd fd(open("/dev/block/by-name/metadata", O_RDONLY | O_CLOEXEC));
        recovery_crypto::FilesystemInfo filesystem;
        std::string error;
        const bool ok = fd >= 0 && recovery_crypto::InspectFilesystem(fd.get(), true, &filesystem, &error);
        printf("crypto_profile: metadata_cold_read=%s type=%s clean=%d error=%s\n",
               ok ? "allowed" : "blocked", filesystem.type.c_str(), filesystem.clean, error.c_str());
        return ok ? 0 : 1;
    }
    if (argc > 2 || (mode != "--inspect" && mode != "--check" && mode != "--prepare" && mode != "--verify")) {
        fprintf(stderr, "usage: tb373fu_crypto_profile [--inspect|--check|--check-metadata-storage|--prepare|--verify]\n");
        return 2;
    }
    return recovery_crypto::Run(mode);
}
