// RC-H5 (DtConfig, GPIO request rules), vendor config, TP2850 ABI, the flat JSON parser and the event log.
#include <thread>

#include "FlatJson.h"
#include "Fakes.h"
#include "GpioRequest.h"
#include "TestMain.h"

using namespace reversecam;

namespace {
std::string z(const char* s) { return std::string(s) + '\0'; }
}  // namespace

// ---- DtConfig ----------------------------------------------------------------------------------------------

TEST(dt_valid_node_parses) {
    fake::Dt dt;
    const DtResult r = readDtConfig(dt, false);
    CHECK(r.config.has_value());
    CHECK_EQ(r.config->lineName, std::string("car-reverse"));
    CHECK(r.config->polarity == Polarity::ACTIVE_LOW);
    CHECK(r.config->source == ReverseSource::GPIO);
    dt.props["polarity"] = z("active-high");
    CHECK(readDtConfig(dt, false).config->polarity == Polarity::ACTIVE_HIGH);
}

TEST(dt_missing_node_or_property_is_config_fault) {
    fake::Dt dt;
    dt.exists = false;
    CHECK(!readDtConfig(dt, false).config);
    for (const char* p : {"line-name", "polarity", "source"}) {
        fake::Dt d2;
        d2.props.erase(p);
        const DtResult r = readDtConfig(d2, true);
        CHECK(!r.config);
        CHECK(r.error.find(p) != std::string::npos);
    }
}

TEST(dt_unknown_values_are_config_fault) {
    struct Case {
        const char* prop;
        std::string value;
    };
    const Case cases[] = {
        {"polarity", z("low")},          {"polarity", z("Active-Low")},  {"polarity", z("")},
        {"source", z("can")},            {"source", z("GPIO")},          {"line-name", z("55")},
        {"line-name", z("car reverse")}, {"line-name", "car-reverse"},  // no NUL
        {"line-name", std::string("car-reverse\0x\0", 14)},              // string list
        {"line-name", z("a-very-long-line-name-over-31-bytes")},
    };
    for (const Case& c : cases) {
        fake::Dt dt;
        dt.props[c.prop] = c.value;
        CHECK(!readDtConfig(dt, true).config);
    }
}

TEST(dt_video_signal_only_in_bring_up_images) {
    fake::Dt dt;
    dt.props["source"] = z("video_signal");
    CHECK(!readDtConfig(dt, false).config);
    CHECK(readDtConfig(dt, true).config->source == ReverseSource::VIDEO_SIGNAL);
}

// ---- GPIO request ------------------------------------------------------------------------------------------

namespace {
std::vector<GpioChipInfo> chips() {
    GpioChipInfo pmic{"other-chip", {"car-reverse", "x"}};  // same line name on another chip must not matter
    GpioChipInfo ap{"test-chip", {}};
    for (int i = 0; i < 64; ++i) ap.lineNames.push_back(i == 55 ? "car-reverse" : "");
    return {pmic, ap};
}
}  // namespace

TEST(gpio_plan_finds_chip_by_label_and_line_by_name) {
    const GpioPlan p = planGpioRequest(chips(), "test-chip", "car-reverse", 30000);
    CHECK(p.request.has_value());
    CHECK_EQ(p.request->chipIndex, size_t(1));
    CHECK_EQ(p.request->offsets.size(), size_t(1));
    CHECK_EQ(p.request->offsets[0], uint32_t(55));
    CHECK_EQ(p.request->flags, gpioflag::INPUT | gpioflag::EDGE_RISING | gpioflag::EDGE_FALLING);
    CHECK_EQ(p.request->debounceUs, uint32_t(30000));
    CHECK(checkLineRequest(*p.request, 30000));
}

TEST(gpio_refuses_numeric_line_wrong_label_and_ambiguity) {
    CHECK(!planGpioRequest(chips(), "test-chip", "55", 30000).request);
    CHECK(!planGpioRequest(chips(), "test-chip", "0", 30000).request);
    CHECK(!planGpioRequest(chips(), "wrong-chip", "car-reverse", 30000).request);
    CHECK(!planGpioRequest(chips(), "test-chip", "not-there", 30000).request);
    std::vector<GpioChipInfo> dupChip = chips();
    dupChip.push_back(dupChip[1]);
    CHECK(!planGpioRequest(dupChip, "test-chip", "car-reverse", 30000).request);
    std::vector<GpioChipInfo> dupLine = chips();
    dupLine[1].lineNames[3] = "car-reverse";
    CHECK(!planGpioRequest(dupLine, "test-chip", "car-reverse", 30000).request);
}

TEST(gpio_refuses_any_flag_beyond_input_and_both_edges) {
    GpioLineRequest base = *planGpioRequest(chips(), "test-chip", "car-reverse", 30000).request;
    for (const uint64_t extra :
         {gpioflag::USED, gpioflag::ACTIVE_LOW, gpioflag::OUTPUT, gpioflag::OPEN_DRAIN, gpioflag::OPEN_SOURCE,
          gpioflag::BIAS_PULL_UP, gpioflag::BIAS_PULL_DOWN, gpioflag::BIAS_DISABLED, gpioflag::EVENT_CLOCK_REALTIME,
          uint64_t(1) << 40}) {
        GpioLineRequest r = base;
        r.flags |= extra;
        CHECK(!checkLineRequest(r, 30000));
    }
    GpioLineRequest noFalling = base;
    noFalling.flags &= ~gpioflag::EDGE_FALLING;
    CHECK(!checkLineRequest(noFalling, 30000));
    GpioLineRequest output = base;
    output.flags = gpioflag::OUTPUT;
    CHECK(!checkLineRequest(output, 30000));
    GpioLineRequest twoLines = base;
    twoLines.offsets.push_back(54);
    CHECK(!checkLineRequest(twoLines, 30000));
    GpioLineRequest noLine = base;
    noLine.offsets.clear();
    CHECK(!checkLineRequest(noLine, 30000));
    GpioLineRequest wrongDebounce = base;
    wrongDebounce.debounceUs = 0;
    CHECK(!checkLineRequest(wrongDebounce, 30000));
    CHECK(!checkLineRequest(base, 20000));
}

// ---- vendor config -----------------------------------------------------------------------------------------

TEST(vendor_config_defaults_and_values) {
    VendorConfigResult r = parseVendorConfig(R"({"gpio_chip_label": "test-chip"})");
    CHECK(r.config.has_value());
    CHECK_EQ(r.config->debounceUs, uint32_t(30000));
    CHECK_EQ(r.config->frameTimeoutMs, int64_t(500));
    CHECK_EQ(r.config->maxFrameAgeMs, int64_t(200));
    CHECK_EQ(r.config->accOffReleaseMs, int64_t(10000));
    CHECK_EQ(r.config->defaults.deinterlace, std::string("bob"));
    r = parseVendorConfig(
        R"({"gpio_chip_label":"x","acc_off_release_ms":8000,"default_mirror":true,"default_rotation":180,)"
        R"("default_deinterlace":"weave","default_fit":"fill"})");
    CHECK(r.config.has_value());
    CHECK_EQ(r.config->accOffReleaseMs, int64_t(8000));
    CHECK(r.config->defaults.mirror);
    CHECK_EQ(r.config->defaults.rotation, 180);
}

TEST(vendor_config_has_no_default_chip_label) {
    CHECK(!parseVendorConfig("{}").config);
    CHECK(!parseVendorConfig(R"({"gpio_chip_label": ""})").config);
}

TEST(vendor_config_rejects_trigger_and_unknown_keys) {
    for (const char* key : {"line_name", "polarity", "source", "gpio_active_low", "standard_override", "invert"}) {
        const std::string text = std::string(R"({"gpio_chip_label":"x",")") + key + R"(":"y"})";
        const VendorConfigResult r = parseVendorConfig(text);
        CHECK(!r.config);
        CHECK(r.error.find("trigger key") != std::string::npos);
    }
    CHECK(!parseVendorConfig(R"({"gpio_chip_label":"x","typo_ms":1})").config);
}

TEST(vendor_config_rejects_out_of_range_values) {
    for (const char* kv : {R"("frame_timeout_ms":501)", R"("frame_timeout_ms":0)", R"("max_frame_age_ms":201)",
                           R"("debounce_us":0)", R"("debounce_us":50001)", R"("acc_off_release_ms":-1)",
                           R"("acc_off_release_ms":60001)", R"("default_rotation":45)", R"("default_fit":"zoom")",
                           R"("default_mirror":1)", R"("frame_timeout_ms":"500")"}) {
        const std::string text = std::string(R"({"gpio_chip_label":"x",)") + kv + "}";
        CHECK(!parseVendorConfig(text).config);
    }
}

// ---- TP2850 ------------------------------------------------------------------------------------------------

TEST(tp2850_abi_parses_and_rejects) {
    const auto s = parseTp2850Status("1\n", "pal\n", "720x576\n");
    CHECK(s.has_value());
    CHECK(s->signal);
    CHECK(s->standard == VideoStandard::PAL);
    CHECK_EQ(s->width, uint32_t(720));
    CHECK(parseTp2850Status("0", "unknown", "0x0").has_value());
    CHECK(parseTp2850Status("1", "tvi720p30", "1280x720")->standard == VideoStandard::TVI720P30);
    CHECK(!parseTp2850Status("2", "pal", "720x576"));
    CHECK(!parseTp2850Status("1", "PAL", "720x576"));
    CHECK(!parseTp2850Status("1", "secam", "720x576"));
    CHECK(!parseTp2850Status("1", "pal", "720*576"));
    CHECK(!parseTp2850Status("1", "pal", "720x"));
    CHECK(!parseTp2850Status("1", "pal", "99999x576"));
    CHECK(!parseTp2850Status("1", "pal", "0720x576"));
    CHECK(parseCsiLink("2\n", "216\n").has_value());
    CHECK(!parseCsiLink("0", "216"));
    CHECK(!parseCsiLink("2", "-1"));
    CHECK(!parseCsiLink("two", "216"));
}

// ---- flat JSON ---------------------------------------------------------------------------------------------

TEST(json_strict_flat_parser) {
    CHECK(parseFlatJson(R"( {"a": 1, "b": "x\"y", "c": true} )").has_value());
    CHECK_EQ(parseFlatJson(R"({"b":"x\"y"})")->at("b").str, std::string("x\"y"));
    CHECK_EQ(parseFlatJson(R"({"n":-42})")->at("n").i, int64_t(-42));
    CHECK(!parseFlatJson(R"({"a":1,"a":2})"));     // duplicate
    CHECK(!parseFlatJson(R"({"a":{"b":1}})"));     // nested
    CHECK(!parseFlatJson(R"({"a":[1]})"));
    CHECK(!parseFlatJson(R"({"a":null})"));
    CHECK(!parseFlatJson(R"({"a":1.5})"));
    CHECK(!parseFlatJson(R"({"a":01})"));
    CHECK(!parseFlatJson(R"({"a":99999999999999999999})"));
    CHECK(!parseFlatJson(R"({"a":1,})"));
    CHECK(!parseFlatJson(R"({"a":1} x)"));
    CHECK(!parseFlatJson(R"({"a":"\u0041"})"));
    CHECK(!parseFlatJson(std::string("{\"a\":\"x\ny\"}")));  // raw control character
    CHECK(!parseFlatJson(""));
    std::string big = "{\"a\":\"" + std::string(5000, 'x') + "\"}";
    CHECK(!parseFlatJson(big));
}

// ---- event log ---------------------------------------------------------------------------------------------

TEST(eventlog_lines_carry_boottime_and_kind) {
    EventLog log;
    log.append(123456789, EventKind::EDGE, "level=0 asserted=1");
    log.append(123456790, EventKind::STATE, "LIVE reason=SIGNAL");
    const auto lines = log.lines();
    CHECK_EQ(lines.size(), size_t(2));
    CHECK_EQ(lines[0], std::string("123456789 edge level=0 asserted=1"));
    CHECK_EQ(lines[1].rfind("123456790 state ", 0), size_t(0));
}

TEST(eventlog_sanitises_and_bounds_lines) {
    EventLog log;
    log.append(1, EventKind::ERROR, std::string("a\nb\rc\x01") + std::string(1000, 'x'));
    const auto lines = log.lines();
    CHECK_EQ(lines.size(), size_t(1));
    CHECK(lines[0].find('\n') == std::string::npos);
    CHECK(lines[0].find("a?b?c?") != std::string::npos);
    CHECK(lines[0].size() < EventLog::kMaxLineBytes);
}

TEST(eventlog_ring_keeps_two_halves) {
    EventLog log(1024);
    for (int i = 0; i < 1000; ++i) log.append(i, EventKind::STATE, "x");
    CHECK(log.bytes() <= 2 * 1024);
    const auto lines = log.lines();
    CHECK_EQ(lines.back().rfind("999 ", 0), size_t(0));  // newest kept
    CHECK(lines.front().rfind("0 ", 0) != 0);           // oldest dropped
    // contiguous, oldest first
    for (size_t i = 1; i < lines.size(); ++i)
        CHECK(std::stoll(lines[i]) == std::stoll(lines[i - 1]) + 1);
}

TEST(thread_eventlog_concurrent_appends) {
    EventLog log(4096);
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t)
        ts.emplace_back([&log, t] {
            for (int i = 0; i < 2000; ++i) log.append(t * 10000 + i, EventKind::STATE, "concurrent");
        });
    for (auto& th : ts) th.join();
    for (const auto& l : log.lines()) CHECK(l.find("concurrent") != std::string::npos);
    CHECK(log.bytes() <= 2 * 4096);
}
