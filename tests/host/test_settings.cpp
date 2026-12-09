// RC-H2: settings validation, the crash-safe store and the service (§7 setSettings, §8 settings.json).
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>

#include "Fakes.h"
#include "TestMain.h"

using namespace reversecam;

namespace {

struct TmpDir {
    std::string path;
    TmpDir() {
        char tmpl[] = "/tmp/reversecam-settings-XXXXXX";
        path = mkdtemp(tmpl);
    }
    ~TmpDir() {
        std::remove((path + "/settings.json").c_str());
        std::remove((path + "/settings.json.tmp").c_str());
        std::remove((path + "/target").c_str());
        rmdir(path.c_str());
    }
    void write(const std::string& name, const std::string& text) const {
        std::ofstream(path + "/" + name, std::ios::binary) << text;
    }
    std::string read(const std::string& name) const {
        std::ifstream in(path + "/" + name, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }
    bool exists(const std::string& name) const {
        struct stat st;
        return ::lstat((path + "/" + name).c_str(), &st) == 0;
    }
};

const Settings kDefaults{false, 0, "bob", "fit"};

}  // namespace

TEST(settings_validation) {
    CHECK(isValid(kDefaults));
    CHECK(isValid(Settings{true, 270, "weave", "fill"}));
    CHECK(!isValid(Settings{false, 45, "bob", "fit"}));
    CHECK(!isValid(Settings{false, -90, "bob", "fit"}));
    CHECK(!isValid(Settings{false, 360, "bob", "fit"}));
    CHECK(!isValid(Settings{false, 0, "BOB", "fit"}));
    CHECK(!isValid(Settings{false, 0, "", "fit"}));
    CHECK(!isValid(Settings{false, 0, "bob", "stretch"}));
}

TEST(settings_transform_table) {
    CHECK_EQ(transformFor(Settings{false, 0, "bob", "fit"}), 0);
    CHECK_EQ(transformFor(Settings{true, 0, "bob", "fit"}), transform::FLIP_H);
    CHECK_EQ(transformFor(Settings{false, 90, "bob", "fit"}), transform::ROT_90);
    CHECK_EQ(transformFor(Settings{true, 90, "bob", "fit"}), transform::FLIP_H | transform::ROT_90);
    CHECK_EQ(transformFor(Settings{false, 180, "bob", "fit"}), transform::ROT_180);
    CHECK_EQ(transformFor(Settings{true, 180, "bob", "fit"}), transform::FLIP_V);  // mirror + 180 = vertical flip
    CHECK_EQ(transformFor(Settings{false, 270, "bob", "fit"}), transform::ROT_270);
    CHECK_EQ(transformFor(Settings{true, 270, "bob", "fit"}), transform::FLIP_V | transform::ROT_90);
}

TEST(settings_json_round_trip_and_strictness) {
    const Settings s{true, 90, "weave", "fill"};
    CHECK(parseSettingsJson(toJson(s)) == std::optional<Settings>(s));
    CHECK(!parseSettingsJson(R"({"mirror":true,"rotation":90,"deinterlace":"weave"})"));
    CHECK(!parseSettingsJson(R"({"mirror":true,"rotation":90,"deinterlace":"weave","fit":"fill","x":1})"));
    CHECK(!parseSettingsJson(R"({"mirror":"yes","rotation":90,"deinterlace":"weave","fit":"fill"})"));
    CHECK(!parseSettingsJson(R"({"mirror":true,"rotation":91,"deinterlace":"weave","fit":"fill"})"));
    CHECK(!parseSettingsJson(R"({"mirror":true,"rotation":4294967386,"deinterlace":"weave","fit":"fill"})"));
}

TEST(settings_store_save_and_load) {
    TmpDir d;
    SettingsStore store(d.path, kDefaults);
    LoadResult r = store.load();
    CHECK(!r.fromFile);
    CHECK(r.problem.empty());  // no file is not a problem
    CHECK(r.settings == kDefaults);
    const Settings s{true, 180, "none", "fill"};
    CHECK(store.save(s).ok);
    r = store.load();
    CHECK(r.fromFile);
    CHECK(r.settings == s);
    CHECK(!d.exists("settings.json.tmp"));
}

TEST(settings_store_survives_kill_between_write_and_rename) {
    TmpDir d;
    SettingsStore store(d.path, kDefaults);
    const Settings a{true, 90, "bob", "fit"};
    const Settings b{false, 270, "weave", "fill"};
    CHECK(store.save(a).ok);
    for (const SaveStep killAt : {SaveStep::TMP_WRITTEN, SaveStep::TMP_SYNCED}) {
        const SaveResult r = store.save(b, [&](SaveStep s) { return s != killAt; });
        CHECK(!r.ok);
        CHECK(d.exists("settings.json.tmp"));  // what a kill leaves behind
        CHECK(store.load().settings == a);     // the old file is intact
    }
    // A torn temp file from an earlier crash is not a problem for the next save.
    d.write("settings.json.tmp", "{\"mirror\": tr");
    CHECK(store.save(b).ok);
    CHECK(store.load().settings == b);
    CHECK(!d.exists("settings.json.tmp"));
    // Killed after the rename: the new value is already in place.
    CHECK(!store.save(a, [](SaveStep s) { return s != SaveStep::RENAMED; }).ok);
    CHECK(store.load().settings == a);
}

TEST(settings_store_corrupt_file_loads_vendor_defaults) {
    TmpDir d;
    SettingsStore store(d.path, kDefaults);
    for (const char* bad : {"", "{", "not json", R"({"mirror":true})",
                            R"({"mirror":true,"rotation":45,"deinterlace":"bob","fit":"fit"})"}) {
        d.write("settings.json", bad);
        const LoadResult r = store.load();
        CHECK(!r.fromFile);
        CHECK(r.settings == kDefaults);
        CHECK(!r.problem.empty());
    }
}

TEST(settings_store_refuses_symlink) {
    TmpDir d;
    d.write("target", toJson(Settings{true, 90, "bob", "fit"}));
    CHECK_EQ(::symlink((d.path + "/target").c_str(), (d.path + "/settings.json").c_str()), 0);
    SettingsStore store(d.path, kDefaults);
    const LoadResult r = store.load();
    CHECK(!r.fromFile);
    CHECK(r.settings == kDefaults);
}

TEST(settings_service_rejects_invalid_and_changes_nothing) {
    TmpDir d;
    fake::Clock clock;
    EventLog log;
    SettingsService svc(SettingsStore(d.path, kDefaults), kDefaults, &log, &clock);
    CHECK(svc.set(Settings{true, 90, "bob", "fit"}) == SetResult::IO_ERROR);  // before data_ready
    CHECK(svc.current() == kDefaults);
    svc.onDataReady();
    const Settings good{true, 90, "bob", "fit"};
    CHECK(svc.set(good) == SetResult::OK);
    const std::string onDisk = d.read("settings.json");
    CHECK(svc.set(Settings{true, 45, "bob", "fit"}) == SetResult::ILLEGAL_ARGUMENT);
    CHECK(svc.set(Settings{true, 90, "x", "fit"}) == SetResult::ILLEGAL_ARGUMENT);
    CHECK(svc.set(Settings{true, 90, "bob", ""}) == SetResult::ILLEGAL_ARGUMENT);
    CHECK(svc.current() == good);
    CHECK_EQ(d.read("settings.json"), onDisk);
}

TEST(settings_service_corrupt_file_at_data_ready_uses_defaults_and_logs) {
    TmpDir d;
    d.write("settings.json", "garbage");
    fake::Clock clock;
    EventLog log;
    SettingsService svc(SettingsStore(d.path, kDefaults), kDefaults, &log, &clock);
    svc.onDataReady();
    CHECK(svc.current() == kDefaults);
    bool logged = false;
    for (const auto& l : log.lines()) logged |= l.find("settings_defaults") != std::string::npos;
    CHECK(logged);
}

TEST(thread_settings_readers_never_see_a_torn_value) {
    TmpDir d;
    fake::Clock clock;
    SettingsService svc(SettingsStore(d.path, kDefaults), kDefaults, nullptr, &clock);
    svc.onDataReady();
    std::atomic<bool> stop{false};
    std::atomic<int> bad{0};
    std::thread reader([&] {
        while (!stop.load())
            if (!isValid(svc.current())) ++bad;
    });
    for (int i = 0; i < 50; ++i) svc.set(Settings{i % 2 == 0, (i % 4) * 90, i % 3 == 0 ? "weave" : "bob", "fit"});
    stop = true;
    reader.join();
    CHECK_EQ(bad.load(), 0);
}
