/*
 * Copyright (C) 2020 The LineageOS Project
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

#include <aidl/android/hardware/power/BnPower.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

namespace {

// creek (SM6225 / khaje) touch stack: lct_tp creates /proc/tp_gesture and the
// IC driver (td4376 / nt36672s / focaltech / goodix) registers the gesture
// callback against it. The node is created when lct_tp probes, which can land
// after this HAL received its first (and only) setMode(DOUBLE_TAP_TO_WAKE)
// call from PowerManagerService.systemReady -- the framework never retries it,
// so a failed early write leaves DT2W dead until the toggle is touched again.
static constexpr const char* kTpGestureNode = "/proc/tp_gesture";

// Wakeup-mode values understood by the Qualcomm touch drivers' SYN_CONFIG
// input-event fallback (fts / goodix / synaptics family).
static constexpr int kInputEventWakeupModeOff = 4;
static constexpr int kInputEventWakeupModeOn = 5;

// Touch input device names seen on creek and its SM6225 relatives. Matched as
// substrings: exact names differ per IC (e.g. "td4376", "OMNIVISION TCM",
// "NT36672s", "goodix_ts", "fts").
constexpr const char* kTouchInputNames[] = {
        "fts", "goodix", "novatek", "nt36", "omnivision", "td4376", "tcm",
        "lct_tp", "touchscreen",
};

std::mutex g_dt2w_mutex;
std::condition_variable g_dt2w_cv;
std::atomic<bool> g_dt2w_desired(false);
std::atomic<bool> g_dt2w_applied(false);
std::atomic<bool> g_worker_running(false);

bool node_writable() {
    return access(kTpGestureNode, W_OK) == 0;
}

bool write_dt2w_node(bool enabled) {
    if (!node_writable()) {
        return false;
    }
    if (!::android::base::WriteStringToFile(enabled ? "1" : "0", kTpGestureNode)) {
        LOG(WARNING) << "Failed to write " << kTpGestureNode;
        return false;
    }
    return true;
}

// Background re-assertion: keeps writing the desired state until the node
// accepts it. Covers the boot race where the single framework call arrives
// before lct_tp has created /proc/tp_gesture, and any later node re-creation
// (module reload) that would silently reset the gesture switch.
void dt2w_worker() {
    std::unique_lock<std::mutex> lock(g_dt2w_mutex);
    int backoff_ms = 50;
    while (true) {
        const bool desired = g_dt2w_desired.load();
        if (write_dt2w_node(desired)) {
            if (g_dt2w_applied.load() != desired) {
                LOG(INFO) << "DT2W node " << kTpGestureNode << " set to "
                          << (desired ? "1" : "0");
            }
            g_dt2w_applied.store(desired);
            // Sit idle until the desired state changes.
            g_dt2w_cv.wait(lock, [] {
                return g_dt2w_applied.load() != g_dt2w_desired.load();
            });
            backoff_ms = 50;
            continue;
        }
        // Node missing or unwritable yet: retry with capped backoff.
        g_dt2w_cv.wait_for(lock, std::chrono::milliseconds(backoff_ms));
        if (backoff_ms < 2000) {
            backoff_ms *= 2;
        }
    }
}

void ensure_worker() {
    bool expected = false;
    if (g_worker_running.compare_exchange_strong(expected, true)) {
        std::thread(dt2w_worker).detach();
    }
}

void request_dt2w(bool enabled) {
    ensure_worker();
    {
        std::lock_guard<std::mutex> lock(g_dt2w_mutex);
        g_dt2w_desired.store(enabled);
    }
    g_dt2w_cv.notify_all();
}

bool name_contains(const char* name, const char* needle) {
    size_t name_len = strlen(name);
    size_t needle_len = strlen(needle);
    if (needle_len == 0 || needle_len > name_len) {
        return false;
    }
    for (size_t i = 0; i + needle_len <= name_len; i++) {
        size_t j = 0;
        while (j < needle_len &&
               tolower(static_cast<unsigned char>(name[i + j])) ==
                       tolower(static_cast<unsigned char>(needle[j]))) {
            j++;
        }
        if (j == needle_len) {
            return true;
        }
    }
    return false;
}

int open_ts_input() {
    int fd = -1;
    DIR *dir = opendir("/dev/input");

    if (dir != NULL) {
        struct dirent *ent;

        while ((ent = readdir(dir)) != NULL) {
            if (ent->d_type == DT_CHR) {
                char absolute_path[PATH_MAX] = {0};
                char name[80] = {0};

                snprintf(absolute_path, sizeof(absolute_path), "/dev/input/%s", ent->d_name);

                fd = open(absolute_path, O_RDWR);
                if (fd < 0) {
                    continue;
                }
                if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), &name) > 0) {
                    if (std::any_of(std::begin(kTouchInputNames),
                                    std::end(kTouchInputNames),
                                    [&](const char* candidate) {
                                        return name_contains(name, candidate);
                                    })) {
                        return fd;
                    }
                }

                close(fd);
                fd = -1;
            }
        }

        closedir(dir);
    }

    return fd;
}
}  // anonymous namespace

namespace aidl {
namespace google {
namespace hardware {
namespace power {
namespace impl {
namespace pixel {

using ::aidl::android::hardware::power::Mode;

bool isDeviceSpecificModeSupported(Mode type, bool* _aidl_return) {
    switch (type) {
        case Mode::DOUBLE_TAP_TO_WAKE:
            *_aidl_return = true;
            return true;
        default:
            return false;
    }
}

bool setDeviceSpecificMode(Mode type, bool enabled) {
    switch (type) {
        case Mode::DOUBLE_TAP_TO_WAKE: {
            // Primary path: /proc/tp_gesture (lct_tp). Writes are retried in
            // the background, so this returns success even when the node has
            // not appeared yet -- the worker applies it as soon as it can.
            if (node_writable() || access(kTpGestureNode, F_OK) == 0) {
                request_dt2w(enabled);
                return true;
            }
            // No gesture node on this unit: fall back to the input-event
            // wakeup-mode switch of the touch driver.
            LOG(WARNING) << kTpGestureNode
                         << " not found, falling back to input event";
            int fd = open_ts_input();
            if (fd == -1) {
                LOG(WARNING)
                    << "DT2W won't work because no supported touchscreen input devices were found";
                return false;
            }
            struct input_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = EV_SYN;
            ev.code = SYN_CONFIG;
            ev.value = enabled ? kInputEventWakeupModeOn : kInputEventWakeupModeOff;
            ssize_t ret = write(fd, &ev, sizeof(ev));
            close(fd);
            if (ret != static_cast<ssize_t>(sizeof(ev))) {
                LOG(WARNING) << "DT2W input-event write failed";
                return false;
            }
            return true;
        }
        default:
            return false;
    }
}

}  // namespace pixel
}  // namespace impl
}  // namespace power
}  // namespace hardware
}  // namespace google
}  // namespace aidl
