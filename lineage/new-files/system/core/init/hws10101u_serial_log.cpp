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
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <string>

#include <android-base/properties.h>
#include <android-base/unique_fd.h>

namespace android {
namespace init {
namespace {

using android::base::unique_fd;

constexpr char kTtyName[] = "ttyGS0";
constexpr int kRetryMs = 250;

// The fast-iteration channel: 'B' over the serial line reboots into
// fastboot so a new boot image can be flashed without touching the
// power/volume keys. The bootloader picks the target from the SECRAM
// reset-reason word written by the kernel's restart hook.
// Returns errno on failure (v39 教训：失败后 _exit(0) 让 relay 自杀，
// B 通道一次性报废——现在失败只报回串口，relay 继续监听)。
int RebootBootloader() {
    syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
            LINUX_REBOOT_CMD_RESTART2, "bootloader");
    return errno;
}

static void HwsRelayLog(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Host-side diagnostic: 'L' dumps the recent logd records into kmsg, which the
// relay forwards to the host. Android's bpfloader/libbpf_android failures are
// ALOGE-only (logd), so without this the "bpfloader-failed" reboot shows no
// reason on the serial console.
//
// The relay keeps its pre-SwitchRoot root, so absolute paths like
// /system/bin/logcat do not resolve here; go through the pinned /proc fd and
// PID 1's root instead (/proc/1/root/system/bin/logcat). /dev/kmsg likewise
// comes from the pinned /dev fd.
void DumpLogcatToKmsg(int dev_dir, int proc_dir) {
    pid_t pid = fork();
    if (pid != 0) return;
    int klog = openat(dev_dir, "kmsg", O_WRONLY | O_CLOEXEC);
    if (klog >= 0) {
        dup2(klog, STDOUT_FILENO);
        dup2(klog, STDERR_FILENO);
    }
    // Follow PID 1's view of the filesystem. exec alone is not enough: the
    // kernel resolves the ELF interpreter (/system/bin/linker) in *our* root,
    // which is still the pre-SwitchRoot ramdisk, so execve would fail ENOENT
    // even though /proc/1/root/system/bin/logcat exists.
    int rootfd = openat(proc_dir, "1/root", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (rootfd < 0) {
        HwsRelayLog("logcat: open /proc/1/root failed errno=%d", errno);
        _exit(126);
    }
    if (fchdir(rootfd) < 0) {
        HwsRelayLog("logcat: fchdir failed errno=%d", errno);
        _exit(126);
    }
    if (chroot(".") < 0) {
        HwsRelayLog("logcat: chroot failed errno=%d", errno);
        _exit(126);
    }
    chdir("/");
    struct stat st;
    int st1 = stat("/system/bin/logcat", &st);
    HwsRelayLog("logcat: stat logcat=%d errno=%d", st1, st1 ? errno : 0);
    int st2 = stat("/system/bin/linker", &st);
    HwsRelayLog("logcat: stat linker=%d errno=%d", st2, st2 ? errno : 0);
    // hws10101u: exec the real binary rather than the payload's
    // /system/bin/logcat shadow. Tag filtering never produced a single
    // composer line even though the service exits every few seconds, so dump
    // an unfiltered tail of the main/system buffers instead.
    struct stat st3;
    const char* logcat_path = (stat("/system/bin/logcat.real", &st3) == 0)
                                      ? "/system/bin/logcat.real"
                                      : "/system/bin/logcat";
    HwsRelayLog("logcat: exec %s", logcat_path);
    char* const argv[] = {const_cast<char*>("logcat"), const_cast<char*>("-d"),
                          const_cast<char*>("-b"), const_cast<char*>("main"),
                          const_cast<char*>("-b"), const_cast<char*>("system"),
                          const_cast<char*>("-t"), const_cast<char*>("250"),
                          const_cast<char*>("-v"), const_cast<char*>("brief"),
                          static_cast<char*>(nullptr)};
    execve(logcat_path, argv, environ);
    int saved = errno;
    HwsRelayLog("logcat exec failed errno=%d", saved);
    _exit(127);
}

// hws10101u: payload rc files land in the overlay upper (first stage proves it
// with stat) yet init only ever starts the composer service. Dump PID1's own
// view of /system/etc/init from inside its chroot: the directory entry
// d_type values (init's ParseConfigDir only accepts DT_REG) and the real file
// contents at the path init opens.
void ProbeRuntimeRoot(int dev_dir, int proc_dir) {
    pid_t pid = fork();
    if (pid != 0) return;
    // /dev/kmsg has to be opened through the pinned pre-switch /dev fd; the
    // child chroots into PID1's root below and may not see the same node.
    int klog = openat(dev_dir, "kmsg", O_WRONLY | O_CLOEXEC);
    int rootfd = openat(proc_dir, "1/root", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (rootfd < 0) {
        HwsRelayLog("probe: open /proc/1/root failed errno=%d", errno);
        _exit(1);
    }
    if (fchdir(rootfd) < 0 || chroot(".") < 0) {
        HwsRelayLog("probe: chroot failed errno=%d", errno);
        _exit(1);
    }
    chdir("/");
    DIR* dir = opendir("/system/etc/init");
    if (dir == nullptr) {
        HwsRelayLog("probe: opendir /system/etc/init failed errno=%d", errno);
    } else {
        int total = 0, reg = 0, other = 0;
        while (struct dirent* entry = readdir(dir)) {
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
            ++total;
            if (entry->d_type == DT_REG) {
                ++reg;
            } else {
                ++other;
            }
            if (strstr(entry->d_name, "hws") != nullptr ||
                strstr(entry->d_name, "vnd") != nullptr ||
                strstr(entry->d_name, "graphics") != nullptr) {
                HwsRelayLog("probe: rc %s dtype=%d", entry->d_name,
                            static_cast<int>(entry->d_type));
            }
        }
        HwsRelayLog("probe: /system/etc/init total=%d reg=%d other=%d", total, reg, other);
        closedir(dir);
    }
    static const char* const kFiles[] = {
            "/system/etc/init/vndservicemanager.rc",
            "/system/etc/init/hws-diag.rc",
            "/system/etc/init/android.hardware.graphics.mapper@2.0-service.rc",
    };
    for (const char* path : kFiles) {
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            HwsRelayLog("probe: open %s failed errno=%d", path, errno);
            continue;
        }
        char buf[320];
        ssize_t got = TEMP_FAILURE_RETRY(read(fd, buf, sizeof(buf) - 1));
        close(fd);
        if (got <= 0) {
            HwsRelayLog("probe: read %s got=%zd errno=%d", path, got, errno);
            continue;
        }
        buf[got] = '\0';
        HwsRelayLog("probe: %s => %s", path, buf);
    }
    // init only creates init.svc.<name> for services its parser accepted, so
    // the property values answer "was the rc even parsed" independent of any
    // log line surviving the throttle.
    HwsRelayLog("probe: props");
    if (klog >= 0) {
        dup2(klog, STDOUT_FILENO);
        dup2(klog, STDERR_FILENO);
    }
    execl("/system/bin/sh", "sh", "-c",
          "for s in vndservicemanager hws-vndservicemanager vendor.hwcomposer-2-1 "
          "vendor.gralloc-2-0 vendor.graphics.mapper-2-0 hws-diag surfaceflinger; "
          "do echo \"probe: init.svc.$s=[$(getprop init.svc.$s)]\"; done",
          static_cast<char*>(nullptr));
    HwsRelayLog("probe: shell exec failed errno=%d", errno);
    _exit(0);
}

unique_fd OpenSerial(int dev_dir, int tty_class_dir) {
    unique_fd number(openat(tty_class_dir, "ttyGS0/dev", O_RDONLY | O_CLOEXEC));
    if (number < 0) return {};

    char buf[32];
    ssize_t size = TEMP_FAILURE_RETRY(read(number, buf, sizeof(buf) - 1));
    if (size <= 0 || size == static_cast<ssize_t>(sizeof(buf) - 1)) return {};
    buf[size] = '\0';

    unsigned int major_number, minor_number;
    char extra;
    if (sscanf(buf, "%u:%u %c", &major_number, &minor_number, &extra) != 2 || major_number == 0) {
        return {};
    }
    dev_t device = makedev(major_number, minor_number);
    if (mknodat(dev_dir, kTtyName, S_IFCHR | 0600, device) < 0 && errno != EEXIST) return {};

    struct stat st;
    if (fstatat(dev_dir, kTtyName, &st, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISCHR(st.st_mode) ||
        st.st_rdev != device) {
        return {};
    }
    unique_fd tty(openat(dev_dir, kTtyName, O_RDWR | O_NONBLOCK | O_NOCTTY | O_CLOEXEC | O_NOFOLLOW));
    struct termios settings;
    if (tty < 0 || tcgetattr(tty, &settings) < 0) return {};
    cfmakeraw(&settings);
    settings.c_cflag |= CLOCAL;
    // Keep CREAD: the relay also receives 'B' (reboot bootloader) from the host.
    if (tcsetattr(tty, TCSANOW, &settings) < 0) return {};
    return tty;
}

// Retain one complete record across short writes or a gadget hangup. A successful write only
// means queued by the gadget; the record sequence numbers make gaps and duplicates visible.
class PendingRecord {
  public:
    enum class ReadResult { Ready, Idle, Failed };
    enum class WriteResult { Progress, Retry, Disconnected };

    bool empty() const { return length_ == 0; }
    void Rewind() { offset_ = 0; }

    ReadResult Read(int fd) {
        ssize_t size = TEMP_FAILURE_RETRY(read(fd, data_, sizeof(data_)));
        if (size < 0 && errno == EPIPE) {
            constexpr char gap[] = "hws10101u-early-boot: kmsg overrun; records lost\n";
            memcpy(data_, gap, sizeof(gap) - 1);
            size = sizeof(gap) - 1;
        }
        if (size == 0 || (size < 0 && errno == EAGAIN)) return ReadResult::Idle;
        if (size < 0) return ReadResult::Failed;
        length_ = size;
        return ReadResult::Ready;
    }

    WriteResult Write(int fd) {
        ssize_t size = TEMP_FAILURE_RETRY(write(fd, data_ + offset_, length_ - offset_));
        if (size < 0) return errno == EAGAIN ? WriteResult::Retry : WriteResult::Disconnected;
        if (size == 0) return WriteResult::Retry;
        offset_ += size;
        if (offset_ == length_) {
            offset_ = 0;
            length_ = 0;
        }
        return WriteResult::Progress;
    }

  private:
    char data_[8192];
    size_t length_ = 0;
    size_t offset_ = 0;
};

// hws10101u: relay diagnostics go to /dev/kmsg (printk) so they reach the
// host through the kernel console write path — independent of whether the
// g_serial IN endpoint accepts userland writes. The v49/v50 heartbeats and
// echoes written to the tty never showed up on the host, so kmsg is the
// only trustworthy channel for relay state.
static void HwsRelayLog(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void HwsRelayLog(const char* fmt, ...) {
    static int hws_klog = -1;
    if (hws_klog < 0) {
        hws_klog = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (hws_klog < 0) return;
    }
    char buf[192];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + 3, sizeof(buf) - 3, fmt, ap);
    va_end(ap);
    if (n > 0) {
        buf[0] = '<';
        buf[1] = '6';
        buf[2] = '>';
        TEMP_FAILURE_RETRY(write(hws_klog, buf, static_cast<size_t>(n + 3)));
    }
}

// hws10101u: the userdebug build starts the console service
// (init.rc: `on init && property:ro.debuggable=1` → `start console`), which
// binds /system/bin/sh to ttyGS0 [and its blocking read takes N_TTY's
// atomic_read_lock first, so the relay's O_NONBLOCK trylock always gets
// EAGAIN and 'B' is swallowed by the shell. v61 实测 n_tty_read pid=71
// comm=sh rh=3 rt=3 直接实锤。The console service is `disabled` with no
// onrestart, so evicting its 'sh' once is enough.
static void __attribute__((unused)) EvictConsoleReaders(int proc_dir) {
    for (int pid = 2; pid < 8192; ++pid) {
        // hws10101u: use the pid1-era /proc directory fd — the relay keeps
        // the pre-switch-root root, where /proc was mount-moved away and
        // the absolute path no longer resolves (v63 实测扫描为空).
        char name[32];
        char comm[32];
        snprintf(name, sizeof(name), "%d/comm", pid);
        int fd = openat(proc_dir, name, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, comm, sizeof(comm) - 1);
        close(fd);
        if (n <= 0) continue;
        comm[n] = '\0';
        if (strncmp(comm, "sh", 2) == 0) {
            HwsRelayLog("evicting console reader pid=%d comm=%s", pid, comm);
            syscall(SYS_kill, pid, SIGKILL);
        }
    }
}

void RelayKernelLog(int dev_dir, int tty_class_dir, int proc_dir, int* hws_tty_fd) {
    // hws10101u: tty fd 由调用者持久持有（hws_tty_fd）。SELinux 转 enforcing
    // 后 kernel 域再 open /dev/kmsg、/dev/ttyGS0（以及 OpenSerial 读 sysfs 的
    // dev 属性）都会被 avc 拒——v32/v34/v36 实测，之前每一轮调用都重新 open、
    // return 时又把 fd 关掉，于是 enforcing 一到 kmsg 转发和 'B' 输入监听就
    // 全部死亡，停驻的设备从此无法靠串口召唤 fastboot。SELinux 只在 open 时
    // 检查，已打开的 fd 不受影响，所以 permissive 窗口里把 fd 攥住，
    // 之后一切照旧：kmsg 转发活着，kmsg 死了退化成纯输入监听也活着。
    int tty = *hws_tty_fd;

    unique_fd kmsg(openat(dev_dir, "kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    if (kmsg < 0) {
        // hws10101u: 每 8 轮把退化状态写回串口（写 tty fd 自身），host 侧
        // 由此确认 relay 的 fd 持久化与 'B' 监听是否真正在跑。
        // tty 节点用 dev_dir（relay 保留的旧 /dev fd）而不是绝对路径：
        // relay 没有切根，/dev/ttyGS0 在新 root 下，旧 root 里只有
        // OpenSerial 自己 mknod 的节点。v40 实测 open("/dev/ttyGS0")
        // 永远 ENOENT，退化模式从此拿不到 fd。
        static int hws_degraded_rounds = 0;
        ++hws_degraded_rounds;
        if (tty < 0) {
            // hws10101u: same unique_fd lifetime bug as the steady path —
            // int assignment destroyed the fd before we could keep it.
            unique_fd hws_opened = OpenSerial(dev_dir, tty_class_dir);
            if (hws_opened < 0) {
                if ((hws_degraded_rounds & 15) == 0) {
                    HwsRelayLog("degraded, OpenSerial failed round=%d errno=%d",
                                hws_degraded_rounds, errno);
                }
                poll(nullptr, 0, kRetryMs);
                return;
            }
            tty = hws_opened.release();
            *hws_tty_fd = tty;
            HwsRelayLog("degraded mode recovered tty fd=%d", tty);
        }
        struct pollfd fds[1] = {{tty, POLLIN, 0}};
        if (TEMP_FAILURE_RETRY(poll(fds, 1, kRetryMs)) > 0 && (fds[0].revents & POLLIN)) {
            char input[32];
            ssize_t got = TEMP_FAILURE_RETRY(read(tty, input, sizeof(input)));
            for (ssize_t n = 0; got > 0 && n < got; ++n) {
                if (input[n] == 'B' || input[n] == 'b') {
                    int hws_rc = RebootBootloader();
                    if (hws_rc != 0) {
                        char hws_msg[96];
                        int hws_n2 =
                                snprintf(hws_msg, sizeof(hws_msg),
                                         "\n<hws10101u-relay: reboot failed errno=%d>\n", hws_rc);
                        if (hws_n2 > 0) {
                            TEMP_FAILURE_RETRY(
                                    write(tty, hws_msg, static_cast<size_t>(hws_n2)));
                        }
                    }
                }
            }
        }
        if ((hws_degraded_rounds & 7) == 0) {
            char hws_diag[96];
            int hws_n = snprintf(hws_diag, sizeof(hws_diag),
                                 "\n<hws10101u-relay: degraded tty_fd=%d round=%d>\n", tty,
                                 hws_degraded_rounds);
            if (hws_n > 0) {
                TEMP_FAILURE_RETRY(write(tty, hws_diag, static_cast<size_t>(hws_n)));
            }
        }
        return;
    }

    if (tty < 0) {
        // hws10101u: MUST keep the unique_fd alive and .release() it —
        // `tty = OpenSerial(...)` with tty being a plain int binds the
        // returned unique_fd to a temporary that closes the fd on
        // destruction, so the relay always ended up with a dead fd number
        // (v53 实测 fstat EBADF / poll POLLNVAL，B 通道从未真正拿到 fd)。
        unique_fd hws_opened = OpenSerial(dev_dir, tty_class_dir);
        if (hws_opened < 0) {
            poll(nullptr, 0, kRetryMs);
            return;
        }
        tty = hws_opened.release();
        *hws_tty_fd = tty;
        // hws10101u: make the tty exclusive to this fd — init's console
        // service re-spawn will then fail its tty open with EBUSY instead
        // of stealing the input from us (v64 实测 console 服务循环重启).
        if (ioctl(tty, TIOCEXCL) < 0) {
            HwsRelayLog("TIOCEXCL failed errno=%d", errno);
        }
        {
            // hws10101u: gs_rx_push proves bytes reach the g_serial tty and
            // this fd points at the same dev — yet read() never fires while
            // the console still echoes 'B'. That smells like termios still
            // being canonical (ECHO/ICANON set), which parks single bytes in
            // the line buffer and never raises POLLIN. Print the real flags.
            struct termios hws_tio;
            int hws_ga = tcgetattr(tty, &hws_tio);
            HwsRelayLog("tty opened fd=%d tcgetattr=%d lflag=%08x iflag=%08x cflag=%08x",
                        tty, hws_ga, (unsigned)hws_tio.c_lflag,
                        (unsigned)hws_tio.c_iflag, (unsigned)hws_tio.c_cflag);
            if (hws_ga == 0 && (hws_tio.c_lflag & (ICANON | ECHO))) {
                cfmakeraw(&hws_tio);
                hws_tio.c_cflag |= CLOCAL;
                int hws_sa = tcsetattr(tty, TCSANOW, &hws_tio);
                struct termios hws_tio2;
                tcgetattr(tty, &hws_tio2);
                HwsRelayLog("tty raw retry: setattr=%d lflag now=%08x", hws_sa,
                            (unsigned)hws_tio2.c_lflag);
            }
            // hws10101u: the console shell starts later (~15s, from
            // `on init && ro.debuggable=1`); eviction runs periodically
            // from the steady-state loop below instead of one-shot here.
        }
    }

    PendingRecord pending;
    int hws_alive_rounds = 0;
    while (true) {
        // hws10101u: v91 — stop evicting the console shell. The host has no
        // working input path into this tty anyway (the shell is woken first
        // and swallows every byte), so keeping it alive costs nothing and
        // removes the 2s SIGKILL churn from the logs.
        ++hws_alive_rounds;
        // hws10101u: self-scheduled diagnostics. The 'L' key is unreachable
        // from the host, so the relay dumps on its own. The schedule must be
        // wall-clock based, not round based: at boot the loop spins ~30x/s
        // while kmsg floods, so round 160 lands at 3s (pre-switch, no logd)
        // instead of the intended 40s.
        struct timespec hws_now;
        clock_gettime(CLOCK_MONOTONIC, &hws_now);
        const long hws_secs = hws_now.tv_sec;
        // 1: runtime view of PID1's root (which rc files init actually sees).
        // 2..4: logcat dumps; logd is only up ~20s, composer fails ~32s.
        static const long kProbeAt = 45;
        static const long kDumpsAt[] = {55, 80, 115};
        static bool hws_probe_done = false;
        static size_t hws_dump_next = 0;
        if (!hws_probe_done && hws_secs >= kProbeAt) {
            hws_probe_done = true;
            HwsRelayLog("runtime probe at %lds", hws_secs);
            ProbeRuntimeRoot(dev_dir, proc_dir);
        }
        if (hws_dump_next < sizeof(kDumpsAt) / sizeof(kDumpsAt[0]) &&
            hws_secs >= kDumpsAt[hws_dump_next]) {
            ++hws_dump_next;
            HwsRelayLog("scheduled logcat dump %zu/3 at %lds", hws_dump_next, hws_secs);
            DumpLogcatToKmsg(dev_dir, proc_dir);
        }
        if ((hws_alive_rounds & 31) == 0) {
            char hws_diag[80];
            int hws_n = snprintf(hws_diag, sizeof(hws_diag),
                                 "hws10101u-relay: alive tty_fd=%d round=%d", tty,
                                 hws_alive_rounds);
            if (hws_n > 0) {
                HwsRelayLog("%s", hws_diag);
                TEMP_FAILURE_RETRY(write(tty, hws_diag, static_cast<size_t>(hws_n)));
                TEMP_FAILURE_RETRY(write(tty, "\n", 1));
            }
        }
        struct pollfd fds[2] = {{tty, POLLOUT, 0}, {tty, POLLIN, 0}};
        if (TEMP_FAILURE_RETRY(poll(fds, 2, kRetryMs)) < 0) {
            HwsRelayLog("poll failed errno=%d, closing tty_fd=%d", errno, tty);
            return;
        }
        if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            HwsRelayLog("tty HUP/ERR, closing fd=%d", tty);
            close(tty);
            *hws_tty_fd = -1;
            poll(nullptr, 0, kRetryMs);
            return;
        }
        {
            // Host-side fast-iteration command: 'B' reboots into fastboot.
            // hws10101u: v59 proved 'B' lands in the N_TTY ldisc buffer
            // (n_tty_receive dev=251:0 first=42) but this tty's poll never
            // raises POLLIN — the console filp shares the same tty read_wait.
            // Do not gate on POLLIN: read every tick (O_NONBLOCK, cheap).
            char input[32];
            ssize_t got = TEMP_FAILURE_RETRY(read(tty, input, sizeof(input)));
            if (got > 0) {
                HwsRelayLog("got %zd bytes, first=%02x", got,
                            static_cast<unsigned>(input[0]) & 0xff);
                for (ssize_t n = 0; n < got; ++n) {
                    if (input[n] == 'B' || input[n] == 'b') {
                        int hws_rc = RebootBootloader();
                        if (hws_rc != 0) {
                            HwsRelayLog("reboot failed errno=%d", hws_rc);
                        }
                    } else if (input[n] == 'L' || input[n] == 'l') {
                        HwsRelayLog("logcat dump requested");
                        DumpLogcatToKmsg(dev_dir, proc_dir);
                    }
                }
            } else if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                HwsRelayLog("tty read error errno=%d, closing fd=%d", errno, tty);
                close(tty);
                *hws_tty_fd = -1;
                poll(nullptr, 0, kRetryMs);
                return;
            }
        }
        struct pollfd output = {tty, POLLOUT, 0};
        if (TEMP_FAILURE_RETRY(poll(&output, 1, kRetryMs)) < 0) return;
        if (!(output.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            if (!(output.revents & POLLOUT)) continue;
            if (pending.empty()) {
                auto result = pending.Read(kmsg);
                if (result == PendingRecord::ReadResult::Failed) {
                    // hws10101u: the v52 steady path exited every ~1.4s; this
                    // is one of the exit points — log the kernel read error.
                    HwsRelayLog("kmsg read failed errno=%d, closing tty_fd=%d", errno, tty);
                    return;
                }
                if (result == PendingRecord::ReadResult::Idle) {
                    struct pollfd input = {kmsg, POLLIN, 0};
                    poll(&input, 1, kRetryMs);
                    continue;
                }
            }
            auto result = pending.Write(tty);
            if (result != PendingRecord::WriteResult::Disconnected) {
                if (result == PendingRecord::WriteResult::Retry) poll(nullptr, 0, kRetryMs);
                continue;
            }
        }
        close(tty);
        *hws_tty_fd = -1;
        poll(nullptr, 0, kRetryMs);
        return;
    }
}

}  // namespace

void StartHws10101uSerialLog() {
    // Pin the mounts before the fork; the child keeps the old root after SwitchRoot().
    unique_fd dev_dir(open("/dev", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    unique_fd tty_class_dir(open("/sys/class/tty", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    // hws10101u: /proc gets mount-moved to the new root at SwitchRoot, so
    // the relay (pinned to the old root) must hold a /proc directory fd to
    // still enumerate processes for console-shell eviction.
    unique_fd proc_dir(open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (dev_dir < 0 || tty_class_dir < 0) return;
    if (fork() == 0) {
        // RelayKernelLog returns on any internal failure (kmsg read error,
        // poll failure, ...). Losing this child silently cuts the only
        // userspace path from kmsg to the serial console — the kernel
        // console only carries printk — so the child never exits.
        // hws_tty_fd: the serial fd survives enforcing (see RelayKernelLog).
        int hws_tty_fd = -1;
        HwsRelayLog("relay started pid=%d tty_fd=%d", getpid(), hws_tty_fd);
        for (;;) {
            RelayKernelLog(dev_dir, tty_class_dir, proc_dir, &hws_tty_fd);
            poll(nullptr, 0, 1000);
        }
    }
}

}  // namespace init
}  // namespace android
