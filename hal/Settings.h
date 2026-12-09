// User display settings (§7 Settings, §8 settings.json): validation, transform, crash-safe store, and the
// service object behind getSettings/setSettings. Display preferences only; nothing here touches the trigger (K3).
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace reversecam {

class Clock;
class EventLog;

struct Settings {
    bool mirror = false;
    int32_t rotation = 0;          // 0 / 90 / 180 / 270
    std::string deinterlace;       // "none" | "bob" | "weave"
    std::string fit;               // "fit" | "fill"
    bool operator==(const Settings& o) const {
        return mirror == o.mirror && rotation == o.rotation && deinterlace == o.deinterlace && fit == o.fit;
    }
};

bool isValid(const Settings& s);

// NATIVE_WINDOW_TRANSFORM_* (system/window.h; same values as HAL_TRANSFORM_*). The flips are applied before the
// 90° rotation, so a mirror is an XOR of FLIP_H into the rotation's bits.
namespace transform {
constexpr int32_t FLIP_H = 0x01;
constexpr int32_t FLIP_V = 0x02;
constexpr int32_t ROT_90 = 0x04;
constexpr int32_t ROT_180 = 0x03;
constexpr int32_t ROT_270 = 0x07;
}  // namespace transform

// Precondition: isValid(s).
int32_t transformFor(const Settings& s);

// Strict: exactly the four keys, valid values. nullopt otherwise.
std::optional<Settings> parseSettingsJson(const std::string& text);
std::string toJson(const Settings& s);

enum class SaveStep { TMP_WRITTEN, TMP_SYNCED, RENAMED };

struct SaveResult {
    bool ok = false;
    const char* step = "";  // the failing step
    int err = 0;            // its errno
};

struct LoadResult {
    Settings settings;
    bool fromFile = false;   // false: the vendor defaults were used
    std::string problem;     // why the file was not used ("" if it was, or if it did not exist)
};

// settings.json in `dir`: stale temp removed, temp created O_EXCL | O_NOFOLLOW, write, fsync, rename, directory
// fsync. Load refuses symlinks and anything that does not validate, falling back to the vendor defaults.
class SettingsStore {
  public:
    // Test hook: called after each step; returning false stops the save right there, leaving the files as a
    // process kill at that point would (no cleanup).
    using StepHook = std::function<bool(SaveStep)>;

    SettingsStore(std::string dir, Settings vendorDefaults);
    LoadResult load() const;
    SaveResult save(const Settings& s, const StepHook& hook = nullptr) const;
    std::string path() const;
    std::string tmpPath() const;

  private:
    std::string dir_;
    Settings defaults_;
};

enum class SetResult { OK, ILLEGAL_ARGUMENT, IO_ERROR };  // ILLEGAL_ARGUMENT maps to EX_ILLEGAL_ARGUMENT

// Thread-safe holder used by the binder pool (get/set) and the capture thread (current() for every frame).
class SettingsService {
  public:
    SettingsService(SettingsStore store, Settings vendorDefaults, EventLog* log, const Clock* clock);

    // At vendor.reversecam.data_ready (§3 step 4).
    void onDataReady();
    Settings current() const;
    // Validated, persisted atomically, applied from the next frame. An invalid value or a failed write changes
    // nothing. Before data_ready the write fails (IO_ERROR).
    SetResult set(const Settings& s);

  private:
    SettingsStore store_;
    EventLog* log_;
    const Clock* clock_;
    std::mutex writeMu_;
    mutable std::mutex mu_;
    Settings current_;
    bool dataReady_ = false;
};

}  // namespace reversecam
