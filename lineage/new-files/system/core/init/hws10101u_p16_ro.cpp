/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <sstream>
#include <string>
#include <vector>

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>
#include <android-base/unique_fd.h>

#include "block_dev_initializer.h"
#include "reboot_utils.h"
#include "switch_root.h"

namespace android {
namespace init {
namespace {

using android::base::ReadFileToString;
using android::base::Split;
using android::base::Trim;
using android::base::unique_fd;

constexpr char kP16[] = "/dev/block/mmcblk0p16";
constexpr char kP16Sysfs[] = "/sys/class/block/mmcblk0p16/";
constexpr char kSystem[] = "/system";
/*
 * hws10101u 2026-12-01: the identity check used to compare an exact ext4 UUID
 * and an exact ro.lineage.version line.  Every rebuild of system.img mints a
 * new UUID and a new version date, so the freshly flashed image failed with
 * "FAIL stage5 ext4 UUID; PID 1 held" and the board never left the boot logo.
 * Keep the structural identity (ext4 magic, an ARM ELF init with the execute
 * bit, sdk=30, the LineageOS version line for this device) and compare the
 * version by prefix/suffix instead of by exact match.
 */
constexpr char kStage5VersionPrefix[] = "ro.lineage.version=18.1-";
constexpr char kStage5VersionSuffix[] = "-UNOFFICIAL-hws10101u";

bool HasField(const std::string& text, const char* field, const char* delimiters) {
    auto fields = Split(text, delimiters);
    return std::find(fields.begin(), fields.end(), field) != fields.end();
}

bool HasOurVersionLine(const std::string& build_prop) {
    const std::string prefix(kStage5VersionPrefix);
    const std::string suffix(kStage5VersionSuffix);

    for (const auto& line : Split(build_prop, "\n")) {
        if (line.size() >= prefix.size() + suffix.size() &&
            line.compare(0, prefix.size(), prefix) == 0 &&
            line.compare(line.size() - suffix.size(), suffix.size(), suffix) == 0) {
            return true;
        }
    }
    return false;
}

bool ReadP16Field(const char* attribute, std::string* result) {
    return ReadFileToString(std::string(kP16Sysfs) + attribute, result);
}

bool FindSystem(dev_t* device) {
    BlockDevInitializer block_devices;
    if (!block_devices.InitDeviceMapper() || !block_devices.InitDevices({"mmcblk0p16"})) {
        return false;
    }

    std::string uevent, start, size, number;
    if (!ReadP16Field("uevent", &uevent) || !ReadP16Field("start", &start) ||
        !ReadP16Field("size", &size) || !ReadP16Field("dev", &number) ||
        !HasField(uevent, "DEVTYPE=partition", "\n") ||
        !HasField(uevent, "DEVNAME=mmcblk0p16", "\n") ||
        !HasField(uevent, "PARTN=16", "\n") || !HasField(uevent, "PARTNAME=system", "\n") ||
        Trim(start) != "909312" || Trim(size) != "4194304") {
        return false;
    }

    unsigned int major_number, minor_number;
    char extra;
    if (sscanf(number.c_str(), "%u:%u %c", &major_number, &minor_number, &extra) != 2 ||
        major_number == 0) {
        return false;
    }
    *device = makedev(major_number, minor_number);
    return true;
}

bool IsStage5(int fd) {
    std::array<unsigned char, 1024> superblock;
    return TEMP_FAILURE_RETRY(pread(fd, superblock.data(), superblock.size(), 1024)) ==
                   static_cast<ssize_t>(superblock.size()) &&
           superblock[56] == 0x53 && superblock[57] == 0xef;
}

bool IsBlockReadOnly(int fd) {
    int read_only = 0;
    return ioctl(fd, BLKROGET, &read_only) == 0 && read_only == 1;
}

bool IsDirectory(const std::string& path) {
    struct stat info;
    return lstat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

bool CheckSystemFiles(const std::string& root) {
    std::string build_prop;
    if (!ReadFileToString(root + "/system/build.prop", &build_prop, false) ||
        !HasField(build_prop, "ro.build.version.sdk=30", "\n") ||
        !HasOurVersionLine(build_prop)) {
        return false;
    }
    unique_fd init(open((root + "/system/bin/init").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct stat info;
    Elf32_Ehdr header;
    return init >= 0 && fstat(init, &info) == 0 && S_ISREG(info.st_mode) &&
           (info.st_mode & 0111) && android::base::ReadFully(init, &header, sizeof(header)) &&
           memcmp(header.e_ident, ELFMAG, SELFMAG) == 0 &&
           header.e_ident[EI_CLASS] == ELFCLASS32 && header.e_ident[EI_DATA] == ELFDATA2LSB &&
           header.e_machine == EM_ARM;
}

struct PseudoMount {
    const char* path;
    const char* type;
    bool moved;
};

constexpr PseudoMount kPseudoMounts[] = {
        {"/dev", "tmpfs", true},      {"/dev/pts", "devpts", false},
        {"/proc", "proc", true},      {"/sys", "sysfs", true},
        {"/sys/fs/selinux", "selinuxfs", false},
        {"/mnt", "tmpfs", true},      {"/debug_ramdisk", "tmpfs", true},
};

// SwitchRoot moves all top-level mounts. Only the known pseudo-filesystems may move
// onto the read-only root, and their destination directories must already exist.
bool CheckMounts(dev_t device, bool switched) {
    std::string text;
    if (!ReadFileToString("/proc/self/mountinfo", &text)) return false;
    const auto number = std::to_string(major(device)) + ":" + std::to_string(minor(device));
    const char* system_mount = switched ? "/" : kSystem;
    bool system_found = false;
    for (const auto& line : Split(text, "\n")) {
        if (line.empty()) continue;
        std::istringstream fields(line);
        std::string id, parent, dev, root, target, options, field, type, source, super_options;
        if (!(fields >> id >> parent >> dev >> root >> target >> options)) return false;
        while (fields >> field && field != "-") {
        }
        if (field != "-" || !(fields >> type >> source >> super_options)) return false;

        if (dev == number && root == "/" && target == system_mount && type == "ext4" &&
            HasField(options, "ro", ",") && HasField(super_options, "ro", ",")) {
            system_found = true;
            continue;
        }
        if (dev.compare(0, 2, "0:") != 0 || root != "/") return false;
        if (target == "/" && (type == "rootfs" || type == "ramfs" || type == "tmpfs")) continue;
        auto known = std::find_if(std::begin(kPseudoMounts), std::end(kPseudoMounts),
                                  [&](const PseudoMount& entry) {
                                      return target == entry.path && type == entry.type;
                                  });
        if (known == std::end(kPseudoMounts) ||
            (!switched && known->moved && !IsDirectory(std::string(kSystem) + known->path))) {
            LOG(ERROR) << "hws10101u-p16-ro: unexpected mount or missing target: " << target;
            return false;
        }
    }
    return system_found;
}

[[noreturn]] void Fail(const char* step) {
    LOG(ERROR) << "hws10101u-p16-ro: FAIL " << step << "; PID 1 held";
    HoldHws10101uBootDiagnostic();
}

bool IsMountedOverlayRoot() {
    std::string text;
    if (!ReadFileToString("/proc/self/mountinfo", &text)) return false;
    for (const auto& line : Split(text, "\n")) {
        if (line.empty()) continue;
        std::istringstream fields(line);
        std::string id, parent, dev, root, target, options, field, type, source, super_options;
        if (!(fields >> id >> parent >> dev >> root >> target >> options)) return false;
        while (fields >> field && field != "-") {
        }
        if (field != "-" || !(fields >> type >> source >> super_options)) return false;
        if (target == "/" && type == "overlay") return true;
    }
    return false;
}

// hws10101u: switch to the overlay root without moving /system. SwitchRoot()
// would move every top-level mount into the new root, including the p16 mount
// that is the overlay's own lower layer, which shadows the merged tree at
// /system and defeats runtime injection. Only the pseudo filesystems move; the
// p16 mount stays attached to the old rootfs (now detached) but remains pinned
// by the overlay.
void HwsSwitchRootOverlay(const std::string& new_root) {
    static const char* const kMoves[] = {"/dev", "/proc", "/sys", "/debug_ramdisk"};
    for (const char* path : kMoves) {
        std::string target = new_root + path;
        if (mkdir(target.c_str(), 0755) != 0 && errno != EEXIST) {
            LOG(ERROR) << "hws10101u: overlay mkdir failed: " << target;
            continue;
        }
        if (mount(path, target.c_str(), nullptr, MS_MOVE, nullptr) != 0) {
            LOG(ERROR) << "hws10101u: overlay move failed: " << path << " errno=" << errno;
        }
    }
    if (chdir(new_root.c_str()) != 0) Fail("overlay chdir");
    if (mount(new_root.c_str(), "/", nullptr, MS_MOVE, nullptr) != 0) Fail("overlay root move");
    if (chroot(".") != 0) Fail("overlay chroot");
}

}  // namespace

bool CopyFileTo(const std::string& src, const std::string& dst) {
    unique_fd in(open(src.c_str(), O_RDONLY | O_CLOEXEC));
    if (in < 0) return false;
    struct stat info;
    if (fstat(in, &info) != 0 || !S_ISREG(info.st_mode)) return false;
    unique_fd out(open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                       info.st_mode & 0777));
    if (out < 0) return false;
    char buffer[65536];
    ssize_t n;
    while ((n = TEMP_FAILURE_RETRY(read(in, buffer, sizeof(buffer)))) > 0) {
        ssize_t done = 0;
        while (done < n) {
            ssize_t w = TEMP_FAILURE_RETRY(write(out, buffer + done, n - done));
            if (w <= 0) return false;
            done += w;
        }
    }
    return n == 0;
}

void CopyPayloadTree(const std::string& src, const std::string& dst, bool top_level) {
    DIR* dir = opendir(src.c_str());
    if (dir == nullptr) {
        PLOG(ERROR) << "hws10101u: payload opendir " << src;
        return;
    }
    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (top_level && !strcmp(entry->d_name, "build.prop.extra")) continue;
        const std::string from = src + "/" + entry->d_name;
        const std::string to = dst + "/" + entry->d_name;
        struct stat info;
        if (lstat(from.c_str(), &info) != 0) continue;
        if (S_ISDIR(info.st_mode)) {
            if (mkdir(to.c_str(), info.st_mode & 0777) != 0 && errno != EEXIST) {
                PLOG(ERROR) << "hws10101u: payload mkdir " << to;
                continue;
            }
            CopyPayloadTree(from, to, false);
        } else if (S_ISREG(info.st_mode)) {
            if (!CopyFileTo(from, to)) LOG(ERROR) << "hws10101u: payload copy failed: " << to;
        }
    }
    closedir(dir);
}

// hws10101u: copy the ramdisk payload into the overlay upper (before switch) and
// append bring-up properties to the merged /system/build.prop.
void InjectOverlayPayload(const std::string& overlay_root) {
    std::vector<std::string> sources;
    if (IsDirectory("/hws_payload")) sources.push_back("/hws_payload");
    {
        // The 24 MB graphics payload does not fit the 8 MiB boot partition and
        // the GPT has no free space, so the big pieces are parked on the
        // scratch cache partition (p15) and mounted read-only here. First stage
        // /dev is a tmpfs where only the devices we mknod exist, so create the
        // node from sysfs before mounting.
        constexpr char kCacheSrc[] = "/cache_src";
        auto ensure_block_node = [](const char* name) {
            std::string number;
            if (!ReadFileToString(std::string("/sys/class/block/") + name + "/dev", &number)) {
                return false;
            }
            unsigned int major_number, minor_number;
            char extra;
            if (sscanf(number.c_str(), "%u:%u %c", &major_number, &minor_number, &extra) != 2 ||
                major_number == 0) {
                return false;
            }
            mkdir("/dev/block", 0755);
            const std::string path = std::string("/dev/block/") + name;
            return (mknod(path.c_str(), S_IFBLK | 0600,
                           makedev(major_number, minor_number)) == 0 ||
                    errno == EEXIST);
        };
        if ((mkdir(kCacheSrc, 0755) == 0 || errno == EEXIST) && IsDirectory(kCacheSrc) &&
            ensure_block_node("mmcblk0p15")) {
            if (mount("/dev/block/mmcblk0p15", kCacheSrc, "ext4", MS_RDONLY | MS_NODEV,
                      "noload") == 0) {
                const std::string candidate = std::string(kCacheSrc) + "/gfx-payload";
                if (IsDirectory(candidate)) sources.push_back(candidate);
                else LOG(INFO) << "hws10101u: cache has no gfx-payload";
            } else {
                PLOG(ERROR) << "hws10101u: cache payload mount failed";
            }
        }
    }
    if (sources.empty()) {
        LOG(INFO) << "hws10101u: no overlay payload available";
        return;
    }
    std::string extra;
    for (const auto& source : sources) {
        LOG(INFO) << "hws10101u: injecting overlay payload from " << source;
        CopyPayloadTree(source, overlay_root, true);
        std::string source_extra;
        if (ReadFileToString(source + "/build.prop.extra", &source_extra)) {
            if (!source_extra.empty() && source_extra.back() != '\n') source_extra += '\n';
            extra += source_extra;
        }
    }
    {
        // hws10101u: payload v4 added vndservicemanager.rc / hws-diag.rc but
        // no service appeared, so log what actually landed in the upper layer.
        static const char* const kProbe[] = {
                "/system/etc/init/vndservicemanager.rc",
                "/system/etc/init/hws-diag.rc",
                "/system/etc/init/android.hardware.graphics.composer@2.1-service.rc",
                "/system/bin/logcat",
                "/system/lib/hw/gralloc.default.so",
        };
        for (const char* probe : kProbe) {
            struct stat probe_stat;
            int probe_rc = stat((overlay_root + probe).c_str(), &probe_stat);
            LOG(INFO) << "hws10101u: payload " << probe << " stat=" << probe_rc
                      << " size=" << (probe_rc == 0 ? static_cast<long long>(probe_stat.st_size) : -1);
        }
        int entries = 0;
        DIR* init_dir = opendir((overlay_root + "/system/etc/init").c_str());
        if (init_dir != nullptr) {
            while (struct dirent* entry = readdir(init_dir)) {
                if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
                ++entries;
            }
            closedir(init_dir);
        }
        LOG(INFO) << "hws10101u: upper /system/etc/init entries=" << entries;
    }
    if (extra.empty()) return;
    const std::string prop_path = overlay_root + "/system/build.prop";
    std::string props;
    if (!ReadFileToString(prop_path, &props)) {
        LOG(ERROR) << "hws10101u: cannot read " << prop_path;
        return;
    }
    if (!props.empty() && props.back() != '\n') props += '\n';
    props += extra;
    unique_fd out(open(prop_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
    if (out < 0 || !android::base::WriteStringToFd(props, out)) {
        LOG(ERROR) << "hws10101u: cannot extend " << prop_path;
    } else {
        LOG(INFO) << "hws10101u: build.prop extended by " << extra.size() << " bytes";
    }
}

// hws10101u: userspace /dev/kmsg writes are throttled by default
// (kernel.printk_devkmsg == "ratelimit"), so every burst of init logging —
// exactly where the rc parse errors live ("could not import file", service
// option errors) — is replaced by "printk: init: N output lines suppressed".
// Turn the throttling off before anything else logs.
static void DisablePrintkRatelimit() {
    static const struct {
        const char* path;
        const char* value;
    } kKnobs[] = {
            // devkmsg_write() insists on length == strlen(value) + 1, i.e. a
            // single trailing character; plain "on" is rejected with EINVAL.
            {"/proc/sys/kernel/printk_devkmsg", "on\n"},
            {"/proc/sys/kernel/printk_ratelimit", "0"},
            {"/proc/sys/kernel/printk_ratelimit_burst", "0"},
    };
    for (const auto& knob : kKnobs) {
        unique_fd fd(open(knob.path, O_WRONLY | O_CLOEXEC));
        if (fd < 0) {
            PLOG(ERROR) << "hws10101u: open " << knob.path;
            continue;
        }
        ssize_t written = TEMP_FAILURE_RETRY(write(fd, knob.value, strlen(knob.value)));
        if (written != static_cast<ssize_t>(strlen(knob.value))) {
            PLOG(ERROR) << "hws10101u: write " << knob.path;
        }
    }
    // Read back so the log proves whether the throttle is really off.
    for (const auto& knob : kKnobs) {
        std::string value;
        if (ReadFileToString(knob.path, &value)) {
            while (!value.empty() && (value.back() == '\n' || value.back() == '\0')) {
                value.pop_back();
            }
            LOG(INFO) << "hws10101u: " << knob.path << " = '" << value << "'";
        } else {
            PLOG(ERROR) << "hws10101u: read back " << knob.path;
        }
    }
}

// hws10101u: create /dev/block/<name> from sysfs. BlockDevInitializer waits
// for a uevent, and the mmc partition uevents are long gone by the time first
// stage runs (that wait cost 10s and then failed for p22), so read the
// major:minor out of sysfs and mknod it, exactly like the p15 payload mount.
bool EnsureBlockNode(const char* name, std::string* path) {
    std::string number;
    if (!ReadFileToString(std::string("/sys/class/block/") + name + "/dev", &number)) {
        return false;
    }
    unsigned int major_number, minor_number;
    char extra;
    if (sscanf(number.c_str(), "%u:%u %c", &major_number, &minor_number, &extra) != 2 ||
        major_number == 0) {
        return false;
    }
    if ((mkdir("/dev/block", 0755) != 0 && errno != EEXIST) || !IsDirectory("/dev/block")) {
        return false;
    }
    const std::string p = std::string("/dev/block/") + name;
    if (mknod(p.c_str(), S_IFBLK | 0600, makedev(major_number, minor_number)) != 0 &&
        errno != EEXIST) {
        return false;
    }
    *path = p;
    return true;
}

// hws10101u: mount the real /data from p22 (ext4, volume label "hwsdata"),
// formatting it once. Rationale and fallback behaviour: see the call site.
bool MountRealData() {
    std::string p22;
    if (!EnsureBlockNode("mmcblk0p22", &p22)) {
        LOG(ERROR) << "hws10101u: p22 device node unavailable";
        return false;
    }
    std::array<unsigned char, 1024> superblock{};
    bool formatted = false;
    {
        unique_fd partition(open(p22.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
        if (partition < 0) {
            PLOG(ERROR) << "hws10101u: open " << p22;
            return false;
        }
        if (pread(partition, superblock.data(), superblock.size(), 1024) ==
            static_cast<ssize_t>(superblock.size())) {
            const uint16_t magic =
                    static_cast<uint16_t>(superblock[0x38] | (superblock[0x39] << 8));
            char label[17] = {};
            memcpy(label, superblock.data() + 0x78, 16);
            formatted = magic == 0xEF53 && !strncmp(label, "hwsdata", 7);
            LOG(INFO) << "hws10101u: p22 superblock magic=0x" << std::hex << magic << std::dec
                      << " label='" << label << "'";
        } else {
            PLOG(ERROR) << "hws10101u: read p22 superblock";
        }
    }
    if (!formatted) {
        LOG(INFO) << "hws10101u: formatting p22 as ext4 label=hwsdata";
        pid_t pid = fork();
        if (pid == 0) {
            // hws10101u: log why the exec failed instead of dying with a bare
            // 127; try the mkfs.ext4 alias before giving up.
            execl("/system/bin/mke2fs", "mke2fs", "-t", "ext4", "-L", "hwsdata", "-F",
                  p22.c_str(), nullptr);
            PLOG(ERROR) << "hws10101u: exec /system/bin/mke2fs";
            execl("/system/bin/mkfs.ext4", "mkfs.ext4", "-L", "hwsdata", "-F", p22.c_str(),
                  nullptr);
            PLOG(ERROR) << "hws10101u: exec /system/bin/mkfs.ext4";
            _exit(127);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
            WEXITSTATUS(status) != 0) {
            LOG(ERROR) << "hws10101u: mke2fs failed status=" << status;
            return false;
        }
        LOG(INFO) << "hws10101u: p22 formatted";
    }
    /*
     * hws10101u: /data used the default ext4 "ordered" mode, which writes data
     * blocks synchronously around every metadata commit.  Measured with the
     * load probe the setup wizard spends ~64% of its CPU time in iowait on
     * this eMMC (MMC-HS 50 MHz, no HS200), so trade the durability window for
     * throughput: writeback ordering, no inode preallocation and fewer journal
     * commits.  Power loss can lose the last seconds of writes, which is
     * acceptable during bring-up.
     */
    if (mount(p22.c_str(), "/data", "ext4", MS_NOSUID | MS_NODEV | MS_NOATIME,
              "data=writeback,nodelalloc,commit=60") != 0) {
        PLOG(ERROR) << "hws10101u: mount p22 on /data";
        return false;
    }
    LOG(INFO) << "hws10101u: real /data mounted from p22";
    return true;
}

void RunHws10101uP16ReadOnlyDiagnostic() {
    DisablePrintkRatelimit();
    LOG(INFO) << "hws10101u-p16-ro: Android first-stage diagnostic";
    dev_t device;
    if (!FindSystem(&device)) Fail("system p16 discovery or geometry");

    unique_fd partition(open(kP16, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct stat info;
    if (partition < 0 || fstat(partition, &info) != 0 || !S_ISBLK(info.st_mode) ||
        info.st_rdev != device) {
        Fail("p16 block node identity");
    }
    if (!IsStage5(partition)) Fail("stage5 ext4 UUID");

    int one = 1;
    if (ioctl(partition, BLKROSET, &one) != 0 || !IsBlockReadOnly(partition)) {
        PLOG(ERROR) << "hws10101u-p16-ro: cannot enforce block read-only";
        Fail("BLKROSET/BLKROGET");
    }
    LOG(INFO) << "hws10101u-p16-ro: block read-only verified";

    // hws10101u: dump the GPT (read-only) so the graphics payload can be placed
    // without guessing the partition layout.
    {
        unique_fd disk(open("/dev/block/mmcblk0", O_RDONLY | O_CLOEXEC));
        struct __attribute__((packed)) {
            char signature[8];
            uint32_t revision;
            uint32_t header_size;
            uint32_t crc;
            uint32_t reserved;
            uint64_t my_lba;
            uint64_t alternate_lba;
            uint64_t first_usable;
            uint64_t last_usable;
            uint8_t disk_guid[16];
            uint64_t entries_lba;
            uint32_t num_entries;
            uint32_t entry_size;
            uint32_t entries_crc;
        } header;
        if (disk >= 0 && pread(disk, &header, sizeof(header), 512) ==
                                 static_cast<ssize_t>(sizeof(header)) &&
            memcmp(header.signature, "EFI PART", 8) == 0 &&
            header.num_entries > 0 && header.num_entries <= 256 &&
            header.entry_size >= 128 && header.entry_size <= 512) {
            LOG(INFO) << "hws10101u: gpt usable " << header.first_usable << ".."
                      << header.last_usable << " entries=" << header.num_entries;
            std::vector<uint8_t> table(header.num_entries * header.entry_size);
            if (pread(disk, table.data(), table.size(), header.entries_lba * 512) ==
                static_cast<ssize_t>(table.size())) {
                for (uint32_t i = 0; i < header.num_entries; ++i) {
                    const uint8_t* entry = table.data() + i * header.entry_size;
                    static const uint8_t kZeroGuid[16] = {};
                    if (memcmp(entry, kZeroGuid, 16) == 0) continue;
                    uint32_t first, last;
                    memcpy(&first, entry + 32, 4);
                    memcpy(&last, entry + 36, 4);
                    char name[37] = {};
                    for (int c = 0; c < 36; ++c) {
                        uint16_t ch;
                        memcpy(&ch, entry + 56 + c * 2, 2);
                        name[c] = ch < 0x80 ? static_cast<char>(ch) : '?';
                    }
                    LOG(INFO) << "hws10101u: gpt p" << (i + 1) << " " << name
                              << " lba " << first << ".." << last << " sectors "
                              << (last - first + 1);
                }
            }
        }
    }

    if ((mkdir(kSystem, 0755) != 0 && errno != EEXIST) || !IsDirectory(kSystem)) {
        Fail("initramfs system mountpoint");
    }
    // hws10101u: 不得带 MS_NOEXEC——切根后要 execv /system/bin/init，v31 实测
    // noexec 挂载下 exec 返回 EACCES（stat 完好 mode=755）。
    // 也不得带 MS_NOSUID——v32 实测二阶段 execv 的 kernel→init domain
    // transition 被 nosuid_transition avc 拒绝，回退 execute_no_trans 同域
    // exec 也无权限。只读性由块层 BLKROSET 保证，挂载 flags 只留 RDONLY/NODEV。
    if (mount(kP16, kSystem, "ext4", MS_RDONLY | MS_NODEV, "noload") != 0) {
        PLOG(ERROR) << "hws10101u-p16-ro: p16 mount failed";
        Fail("ext4 ro,noload");
    }
    if (!CheckMounts(device, false) || !CheckSystemFiles(kSystem)) Fail("mounted system checks");
    LOG(INFO) << "hws10101u-p16-ro: p16 mounted ext4 ro,noload; stage5 init readable";

    // hws10101u: overlay 根（lower=p16 只读，upper=tmpfs）。这样后续图形栈的
    // HAL/EGL/属性都能从 ramdisk payload 注入 /system，不需要重刷 system 分区。
    constexpr char kOvlBacking[] = "/ovlbacking";
    constexpr char kOvlRoot[] = "/ovlroot";
    bool overlay_root = false;
    if ((mkdir(kOvlBacking, 0755) == 0 || errno == EEXIST) && IsDirectory(kOvlBacking) &&
        mount("tmpfs", kOvlBacking, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") == 0) {
        const std::string upper = std::string(kOvlBacking) + "/upper";
        const std::string work = std::string(kOvlBacking) + "/work";
        if (((mkdir(upper.c_str(), 0755) == 0 || errno == EEXIST)) &&
            ((mkdir(work.c_str(), 0755) == 0 || errno == EEXIST)) &&
            ((mkdir(kOvlRoot, 0755) == 0 || errno == EEXIST))) {
            const std::string options = "lowerdir=" + std::string(kSystem) +
                                        ",upperdir=" + upper + ",workdir=" + work;
            if (mount("overlay", kOvlRoot, "overlay", 0, options.c_str()) == 0) {
                InjectOverlayPayload(kOvlRoot);
                HwsSwitchRootOverlay(kOvlRoot);
                overlay_root = IsMountedOverlayRoot();
                LOG(INFO) << "hws10101u: overlay root active=" << overlay_root;
                if (!overlay_root) Fail("overlay root not detected");
            } else {
                PLOG(ERROR) << "hws10101u: overlay mount failed, falling back";
            }
        }
    } else {
        PLOG(ERROR) << "hws10101u: overlay backing setup failed, falling back";
    }
    if (!overlay_root) {
        SwitchRoot(kSystem);
    }
    if (stat("/", &info) != 0 || (!overlay_root && info.st_dev != device) ||
        (!overlay_root && !CheckMounts(device, true)) || !CheckSystemFiles("") ||
        !IsBlockReadOnly(partition)) {
        Fail("switched root checks");
    }
    if (overlay_root) {
        // /mnt 在 overlay 根里来自只读 lower；Android 需要可写 /mnt。
        if (mount("tmpfs", "/mnt", "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "mode=0755") != 0) {
            PLOG(ERROR) << "hws10101u: /mnt tmpfs mount failed";
        }
    }
    // hws10101u: do NOT pre-create /dev/graphics/fb0. ueventd.rc maps the
    // graphics subsystem to /dev/graphics, so ueventd makes the real node from
    // the kernel's fb0 uevent. An early symlink here made that mknod fail with
    // EEXIST and left both paths dangling ("failed to open framebuffer device:
    // No such file or directory" from the composer HAL).
    if (mkdir("/dev/graphics", 0755) != 0 && errno != EEXIST) {
        PLOG(ERROR) << "hws10101u: /dev/graphics mkdir failed";
    }

    // hws10101u: SMP is deliberately brought up from userspace. A four-core
    // boot hangs before the USB gadget registers (smp_init runs before
    // do_initcalls), so nothing at all reaches the serial port and the hang
    // point is invisible. With maxcpus=1 the relay is alive; onlining the
    // secondaries here leaves the last step in the log.
    for (int cpu = 1; cpu <= 3; ++cpu) {
        const std::string online_path =
                "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/online";
        LOG(INFO) << "hws10101u-smp: onlining cpu" << cpu;
        unique_fd online(open(online_path.c_str(), O_WRONLY | O_CLOEXEC));
        if (online < 0) {
            PLOG(ERROR) << "hws10101u-smp: open " << online_path;
            continue;
        }
        if (write(online, "1", 1) != 1) {
            PLOG(ERROR) << "hws10101u-smp: write " << online_path;
        }
        std::string value;
        if (ReadFileToString(online_path, &value)) {
            while (!value.empty() && (value.back() == '\n' || value.back() == '\0')) {
                value.pop_back();
            }
            LOG(INFO) << "hws10101u-smp: cpu" << cpu << " online='" << value << "'";
        }
        sleep(1);
    }
    LOG(INFO) << "hws10101u-p16-ro: switched root to read-only p16; continuing to selinux_setup";

    // hws10101u: real /data on p22. It still holds the stock Android 4.1
    // userdata, which Android 11 cannot use, so the first boot with this code
    // reformats the partition to ext4 with the volume label "hwsdata"; every
    // later boot reads that label and skips the format. If anything here fails
    // we fall back to the volatile tmpfs below, so a broken p22 still lets the
    // framework come up (that is what the whole bring-up ran on so far).
    // Persisting /data is what stops the 100-package dex2oat pass from being
    // repeated on every single boot.
    bool real_data = MountRealData();

    // hws10101u: 二阶段的 fs_mgr 读不到 fstab（dt 节点已经写进板级 DTB，但
    // ReadDefaultFstab 仍返回空），post-fs-data/zygote/credstore 全部撞 EROFS。
    // 这里在切根后直接给易失目录挂 tmpfs。 /data 在真分区挂载失败时才用它。
    static const struct {
        const char* path;
        const char* opts;
    } kVolatileMounts[] = {
        {"/data", "mode=0771"},
        {"/cache", "mode=0771"},
        {"/metadata", "mode=0700"},
    };
    for (const auto& m : kVolatileMounts) {
        if (real_data && !strcmp(m.path, "/data")) continue;
        if (!IsDirectory(m.path)) {
            LOG(INFO) << "hws10101u: skip tmpfs " << m.path << " (no mountpoint)";
            continue;
        }
        if (mount("tmpfs", m.path, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOATIME, m.opts) != 0) {
            PLOG(ERROR) << "hws10101u: tmpfs mount failed: " << m.path;
        } else {
            LOG(INFO) << "hws10101u: tmpfs mounted on " << m.path;
        }
    }
    // 从这里返回后 FirstStageMain 走原有路径：FreeRamdisk → exec /system/bin/init
    // selinux_setup（stage5 的 stock init）。/system 保持只读，二阶段无 fstab，
    // 不会挂载 p15/p22。任何后续崩溃走 InitFatalReboot → IsHws10101uBootDiagnostic()
    // → 停驻而不是重启循环。
}

}  // namespace init
}  // namespace android
