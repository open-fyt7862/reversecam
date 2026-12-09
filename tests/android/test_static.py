"""Static checks of the Android-only reverse-camera files (no AOSP tree, no device).

Covers android//: the frozen AIDL V1 surface, its .hash and the ToT current dump, aidl/Android.bp, the
adapter-variant contract in reversecam-adapters.mk, the binary
Android.bp path boundaries, the .rc files (service ordering, users, no `critical`), the VINTF manifest and FCM
fragments, the component SELinux fragments (canonical names, partition placement, gpio-cdev and camera ioctl
bounds), and the Android-only C++ sources (no guessed ioctls or GPIO numbers, no display-power calls, fail-closed
adapters wired in main.cpp, gate macros that stop the build).

Run: PYTHONDONTWRITEBYTECODE=1 python3 tests/android/test_static.py   (stdlib only)
"""

import sys

sys.dont_write_bytecode = True

import hashlib  # noqa: E402
import os  # noqa: E402
import re  # noqa: E402
import shutil  # noqa: E402
import subprocess  # noqa: E402
import tempfile  # noqa: E402
import unittest  # noqa: E402
import xml.etree.ElementTree as ET  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
WRAP = os.path.join(ROOT, "android")
# Specs live in the parent project (kernel-5.15/specs) and fytmcud in its own repo. Both are found through
# REVERSECAM_SPECS_DIR / FYTMCUD_DIR, or at their places when this repo is the parent's external/reversecam
# submodule. Checks that need them are skipped when they are absent.
SPECS = os.environ.get("REVERSECAM_SPECS_DIR") or os.path.join(ROOT, "..", "..", "kernel-5.15", "specs")
FYTMCUD = os.environ.get("FYTMCUD_DIR") or os.path.join(ROOT, "..", "fytmcud")
AIDL = os.path.join(WRAP, "aidl")
SRC = os.path.join(AIDL, "vendor", "librehu", "reversecam")
AIDL_NAME = "vendor.librehu.reversecam"
API_DIR = os.path.join(AIDL, "aidl_api", AIDL_NAME)
DUMP = os.path.join(API_DIR, "1")
CURRENT = os.path.join(API_DIR, "current")
ADAPTERS_MK = os.path.join(WRAP, "reversecam-adapters.mk")
SEP = os.path.join(WRAP, "sepolicy")
SPEC_SE = os.path.join(SPECS, "init-selinux.md")
SPEC_RS = os.path.join(SPECS, "reverse-service.md")


# Every policy statement and context line of the component, exactly (review: "static tests for every policy rule").
# Any added, removed or edited rule fails here and has to be re-checked against init-selinux §4 / reverse-service §9.
POLICY = {
    'vendor': [
        ('device.te', 'type reverse_gpio_device, dev_type'),
        ('device.te', 'type sprd_camera_device, dev_type'),
        ('file.te', 'type sysfs_tp2850, sysfs_type, fs_type'),
        ('file.te', 'type sysfs_reverse_dt, sysfs_type, fs_type'),
        ('file.te', 'type vendor_reversecam_data_file, file_type, data_file_type'),
        ('hal_reversecam_default.te', 'type hal_reversecam_default, domain'),
        ('hal_reversecam_default.te', 'hal_server_domain(hal_reversecam_default, hal_reversecam)'),
        ('hal_reversecam_default.te', 'type hal_reversecam_default_exec, exec_type, vendor_file_type, file_type'),
        ('hal_reversecam_default.te', 'init_daemon_domain(hal_reversecam_default)'),
        ('hal_reversecam_default.te', 'hal_attribute_service(hal_reversecam, hal_reversecam_service)'),
        ('hal_reversecam_default.te', 'binder_use(hal_reversecam_default)'),
        ('hal_reversecam_default.te', 'allow hal_reversecam_default reverse_gpio_device:chr_file { getattr open read ioctl }'),
        ('hal_reversecam_default.te', 'allowxperm hal_reversecam_default reverse_gpio_device:chr_file ioctl { 0xb401 0xb405 0xb407 }'),
        ('hal_reversecam_default.te', 'r_dir_file(hal_reversecam_default, sysfs_tp2850)'),
        ('hal_reversecam_default.te', 'r_dir_file(hal_reversecam_default, sysfs_reverse_dt)'),
        ('hal_reversecam_default.te', 'r_dir_file(hal_reversecam_default, vendor_configs_file)'),
        ('hal_reversecam_default.te', 'allow hal_reversecam_default vendor_reversecam_data_file:dir create_dir_perms'),
        ('hal_reversecam_default.te', 'allow hal_reversecam_default vendor_reversecam_data_file:file create_file_perms'),
        ('hal_reversecam_default.te', 'hal_client_domain(hal_reversecam_default, hal_fytmcu)'),
        ('hal_reversecam_default.te', 'get_prop(hal_reversecam_default, vendor_fytmcu_prop)'),
        ('hal_reversecam_default.te', 'hal_client_domain(hal_reversecam_default, hal_graphics_allocator)'),
        ('hal_reversecam_default.te', 'set_prop(hal_reversecam_default, vendor_reversecam_state_prop)'),
        ('hal_reversecam_default.te', 'set_prop(hal_reversecam_default, vendor_reversecam_prop)'),
        ('hal_reversecam_default.te', 'wakelock_use(hal_reversecam_default)'),
        ('hal_reversecam_default.te', 'allow hal_reversecam_default self:global_capability_class_set sys_nice'),
        ('property.te', 'vendor_restricted_prop(vendor_reversecam_state_prop)'),
        ('property.te', 'vendor_internal_prop(vendor_reversecam_prop)'),
        ('property.te', 'set_prop(vendor_init, vendor_reversecam_prop)'),
        ('property.te', 'get_prop(shell, vendor_reversecam_state_prop)'),
        ('reversecam_neverallow.te', 'neverallow { domain -hal_reversecam_default -ueventd } { sprd_camera_device reverse_gpio_device }:chr_file { open read write ioctl }'),
        ('reversecam_neverallow.te', 'neverallow { domain -hal_reversecam_default -init -vendor_init -ueventd -apexd -vold -hal_bluetooth -hal_wifi -hal_wifi_supplicant -hal_telephony_server -tee -wpa_supplicant_macsec } sysfs_reverse_dt:file { open read }'),
        ('reversecam_neverallow.te', 'neverallowxperm * reverse_gpio_device:chr_file ioctl ~{ 0xb401 0xb405 0xb407 }'),
        ('reversecam_neverallow.te', 'neverallowxperm * sprd_camera_device:chr_file ioctl ~{ 0x5208 0x5212 0x521a 0x5218 0x52ff 0x5a00-0x5a05 0x5a07 0x5a09-0x5a0a 0x5a0e-0x5a13 0x5a18 0x5a1f-0x5a20 0x5a2e-0x5a2f 0x5a36 }'),
        ('reversecam_neverallow.te', "neverallow { domain -reverseview -librehu_app -hal_reversecam_default -fyt_mcu -servicemanager userdebug_or_eng(`-shell') } hal_reversecam_default:binder call"),
        ('reversecam_neverallow.te', 'neverallow { domain -hal_reversecam_default -fyt_deadline -vendor_init -init } { vendor_reversecam_prop vendor_reversecam_state_prop }:property_service set'),
        ('shell.te', 'userdebug_or_eng: allow shell hal_reversecam_service:service_manager find'),
        ('shell.te', 'userdebug_or_eng: binder_call(shell, hal_reversecam_default)'),
    ],
    'system_ext/public': [
        ('hal_reversecam.te', 'hal_attribute(reversecam)'),
        ('hal_reversecam.te', 'type hal_reversecam_service, hal_service_type, service_manager_type'),
        ('hal_reversecam.te', 'binder_call(hal_reversecam_client, hal_reversecam_server)'),
        ('hal_reversecam.te', 'binder_call(hal_reversecam_server, hal_reversecam_client)'),
        ('reverseview.te', 'type reverseview, domain'),
    ],
    'system_ext/private': [
        ('librehu_app_reversecam.te', 'hal_client_domain(librehu_app, hal_reversecam)'),
        ('reverseview.te', 'typeattribute reverseview coredomain'),
        ('reverseview.te', 'type reverseview_exec, system_file_type, exec_type, file_type'),
        ('reverseview.te', 'init_daemon_domain(reverseview)'),
        ('reverseview.te', 'binder_use(reverseview)'),
        ('reverseview.te', 'hal_client_domain(reverseview, hal_reversecam)'),
        ('reverseview.te', 'allow reverseview surfaceflinger_service:service_manager find'),
        ('reverseview.te', 'binder_call(reverseview, surfaceflinger)'),
        ('reverseview.te', 'allow reverseview power_service:service_manager find'),
        ('reverseview.te', 'binder_call(reverseview, system_server)'),
        ('reverseview.te', 'allow reverseview hal_graphics_allocator:fd use'),
        ('reverseview.te', 'allow reverseview self:global_capability_class_set sys_nice'),
    ],
}
CONTEXTS = {
    'vendor/file_contexts': ['/vendor/bin/hw/vendor\\.librehu\\.reversecam-service u:object_r:hal_reversecam_default_exec:s0', '/dev/gpiochip[0-9]+ u:object_r:reverse_gpio_device:s0', '/dev/sprd_sensor u:object_r:sprd_camera_device:s0', '/dev/sprd_image u:object_r:sprd_camera_device:s0', '/data/vendor/reversecam(/.*)? u:object_r:vendor_reversecam_data_file:s0'],
    'vendor/genfs_contexts': ['genfscon sysfs /firmware/devicetree/base/reverse-input u:object_r:sysfs_reverse_dt:s0'],
    'vendor/property_contexts': ['vendor.reversecam.state u:object_r:vendor_reversecam_state_prop:s0 exact enum INIT OFF STARTING LIVE NO_SIGNAL FAULT', 'vendor.reversecam. u:object_r:vendor_reversecam_prop:s0 prefix string'],
    'vendor/service_contexts': ['vendor.librehu.reversecam.IReverseCamera/default u:object_r:hal_reversecam_service:s0'],
    'system_ext/private/file_contexts': ['/(system_ext|system/system_ext)/bin/reverseview u:object_r:reverseview_exec:s0'],
}


AIDL_TYPES = ["Frame", "IReverseCamera", "IReverseFrameCallback", "IReverseStateCallback", "ReverseState",
              "Settings", "StateReason", "Stats"]


def read_spec(case, path):
    if not os.path.isfile(path):
        case.skipTest("parent project spec %s not available (set REVERSECAM_SPECS_DIR)" % os.path.basename(path))
    return read(path)


def read(*p):
    with open(os.path.join(*p), encoding="utf-8") as f:
        return f.read()


def strip_comments(s, hash_comments=False):
    s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    s = re.sub(r"//[^\n]*", "", s)
    if hash_comments:
        s = re.sub(r"#[^\n]*", "", s)
    return s


def aidl_norm(text, qualify):
    """Comparable form of an AIDL file: no comments, imports or package line, names qualified, `in` explicit."""
    s = strip_comments(text)
    s = re.sub(r"^\s*(package|import)[^;]*;", "", s, flags=re.M)
    for t in AIDL_TYPES:
        s = re.sub(r"(?<![\w.])" + t + r"\b", "vendor.librehu.reversecam." + t, s) if qualify else s
    s = re.sub(r"(?<![\w.])HardwareBuffer\b", "android.hardware.graphics.common.HardwareBuffer", s)
    s = re.sub(r"android\.hardware\.graphics\.common\.android\.hardware\.graphics\.common\.", "android.hardware.graphics.common.", s)
    # Declarations of the type itself are not qualified in the dump.
    s = re.sub(r"\b(enum|parcelable|interface) vendor\.librehu\.reversecam\.", r"\1 ", s)

    def add_in(m):
        params = []
        for p in m.group(2).split(","):
            p = p.strip()
            if p and not re.match(r"(in|out|inout)\s", p):
                p = "in " + p
            params.append(p)
        return m.group(1) + "(" + ", ".join(params) + ")"

    s = re.sub(r"(\w+\s*)\(([^)]*)\)", add_in, s)
    s = s.replace("@VintfStability", "").replace('@Backing(type="int")', "")
    return re.sub(r"\s+", "", s)


def te_statements(text):
    """Policy statements of one .te file, macros kept whole: `name(args)` ends at its closing parenthesis, plain
    statements at `;`. The body of userdebug_or_eng(`...') is parsed recursively and returned with a
    "userdebug_or_eng:" prefix."""
    body = strip_comments(text, hash_comments=True)
    out, cur, depth, i = [], "", 0, 0
    while i < len(body):
        ch = body[i]
        cur += ch
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0 and re.match(r"\s*\w+\s*\(", cur):
                out.append(" ".join(cur.split()))
                cur = ""
        elif ch == ";" and depth == 0:
            out.append(" ".join(cur[:-1].split()))
            cur = ""
        i += 1
    if cur.strip():
        out.append(" ".join(cur.split()))
    res = []
    for st in out:
        m = re.match(r"userdebug_or_eng\(`(.*)'\)$", st, flags=re.S)
        if m:
            res += ["userdebug_or_eng: " + x for x in te_statements(m.group(1))]
        elif st:
            res.append(st)
    return res


def te_rules(directory):
    """(file, statement) for every policy statement in a directory's .te files."""
    out = []
    for name in sorted(os.listdir(directory)):
        if name.endswith(".te"):
            out += [(name, st) for st in te_statements(read(directory, name))]
    return out


def bp_modules(text):
    """{module name: body} of an Android.bp (comments removed)."""
    s = strip_comments(text)
    mods = {}
    for m in re.finditer(r"(\w+)\s*\{", s):
        if m.start() and s[m.start() - 1] not in "\n":
            continue
        depth, i = 0, m.end() - 1
        while True:
            if s[i] == "{":
                depth += 1
            elif s[i] == "}":
                depth -= 1
                if depth == 0:
                    break
            i += 1
        body = s[m.end():i]
        nm = re.search(r'^\s*name:\s*"([^"]+)"', body, flags=re.M)
        if nm:
            mods[nm.group(1)] = (m.group(1), body)
    return mods


def bp_list(body, key):
    m = re.search(key + r":\s*\[(.*?)\]", body, flags=re.S)
    return re.findall(r'"([^"]+)"', m.group(1)) if m else []


def ranges(text):
    """0x.... tokens and 0x..-0x.. ranges → set of ints."""
    out = set()
    for a, b in re.findall(r"(0x[0-9a-fA-F]+)(?:-(0x[0-9a-fA-F]+))?", text):
        lo = int(a, 16)
        hi = int(b, 16) if b else lo
        out.update(range(lo, hi + 1))
    return out


class AidlTest(unittest.TestCase):
    def test_sources_and_dump_have_the_same_types(self):
        self.assertEqual(sorted(f[:-5] for f in os.listdir(SRC)), sorted(AIDL_TYPES))
        dumped = os.path.join(DUMP, "vendor", "librehu", "reversecam")
        self.assertEqual(sorted(f[:-5] for f in os.listdir(dumped)), sorted(AIDL_TYPES))

    def test_dump_equals_sources(self):
        dumped = os.path.join(DUMP, "vendor", "librehu", "reversecam")
        for t in AIDL_TYPES:
            src = aidl_norm(read(SRC, t + ".aidl"), qualify=True)
            dmp = aidl_norm(read(dumped, t + ".aidl"), qualify=False)
            self.assertEqual(src, dmp, t)

    def test_every_type_vintf_stable(self):
        for t in AIDL_TYPES:
            self.assertIn("@VintfStability", read(SRC, t + ".aidl"), t)
            self.assertIn("@VintfStability", read(DUMP, "vendor", "librehu", "reversecam", t + ".aidl"), t)

    def test_hash_matches_aidl_verify_hash_rule(self):
        # system/tools/aidl build/aidl_api.go aidlVerifyHashRule: sha1sum of every *.aidl under the version dir
        # (find ./ -name "*.aidl" | LC_ALL=C sort -z, "<sha1>  ./path" lines), then the version-1 marker
        # "latest-version", sha1 of the whole listing.
        files = []
        for root, _, names in os.walk(DUMP):
            for n in names:
                if n.endswith(".aidl"):
                    files.append("./" + os.path.relpath(os.path.join(root, n), DUMP))
        files.sort(key=lambda p: p.encode())
        listing = ""
        for p in files:
            with open(os.path.join(DUMP, p[2:]), "rb") as f:
                listing += hashlib.sha1(f.read()).hexdigest() + "  " + p + "\n"
        listing += "latest-version\n"
        want = hashlib.sha1(listing.encode()).hexdigest()
        self.assertEqual(read(DUMP, ".hash").strip().splitlines()[-1], want)

    def test_enum_values_frozen(self):
        rs = dict(re.findall(r"(\w+) = (\d+)", read(SRC, "ReverseState.aidl")))
        self.assertEqual(rs, {"INIT": "0", "OFF": "1", "STARTING": "2", "LIVE": "3", "NO_SIGNAL": "4", "FAULT": "5"})
        sr = dict(re.findall(r"(\w+) = (\d+)", read(SRC, "StateReason.aidl")))
        self.assertEqual(sr, {"NONE": "0", "EDGE": "1", "SIGNAL": "2", "STALE": "3", "CAPTURE_STUCK": "4",
                              "ACC_OFF": "5", "CONFIG_FAULT": "6", "RECOVERING": "7", "KEEPALIVE": "8"})
        core = read(ROOT, "hal", "Types.h")
        for name, val in list(rs.items()) + list(sr.items()):
            self.assertRegex(core, r"\b%s = %s\b" % (name, val))

    def test_interface_surface_exact(self):
        body = strip_comments(read(SRC, "IReverseCamera.aidl"))
        methods = re.findall(r"\b(\w+)\s*\(", body.split("interface", 1)[1])
        self.assertEqual(methods, ["getState", "registerStateCallback", "registerFrameClient", "doneWithFrame",
                                   "reportPresented", "getSettings", "setSettings", "getStats"])
        self.assertIn("oneway void onState", read(SRC, "IReverseStateCallback.aidl"))
        self.assertIn("oneway void onFrame", read(SRC, "IReverseFrameCallback.aidl"))

    def test_no_trigger_or_unregister_surface(self):
        # K3/K4: removed from V1 (reverse-service §7).
        allsrc = " ".join(strip_comments(read(SRC, t + ".aidl")) for t in AIDL_TYPES)
        for bad in ["unregister", "ExternalReverse", "ReverseSource", "source", "gpio", "polarity",
                    "standardOverride", "ActiveLow", "invert"]:
            self.assertNotRegex(allsrc, r"(?i)\b\w*" + bad + r"\w*\b", bad)
        fields = re.findall(r"\b(?:boolean|int|String)\s+(\w+);", strip_comments(read(SRC, "Settings.aidl")))
        self.assertEqual(fields, ["mirror", "rotation", "deinterlace", "fit"])

    def test_aidl_bp_frozen_vintf(self):
        mods = bp_modules(read(AIDL, "Android.bp"))
        kind, body = mods["vendor.librehu.reversecam"]
        self.assertEqual(kind, "aidl_interface")
        self.assertRegex(body, r'stability:\s*"vintf"')
        self.assertRegex(body, r"frozen:\s*true")
        self.assertRegex(body, r'version:\s*"1"')
        self.assertNotRegex(body, r'version:\s*"2"')
        self.assertEqual(bp_list(body, "srcs"), ["vendor/librehu/reversecam/*.aidl"])


class BlueprintTest(unittest.TestCase):
    def setUp(self):
        self.mods = bp_modules(read(WRAP, "Android.bp"))

    def test_modules_and_partitions(self):
        self.assertEqual(self.mods["vendor.librehu.reversecam-service"][0], "cc_binary")
        self.assertEqual(self.mods["reverseview"][0], "cc_binary")
        hal = self.mods["vendor.librehu.reversecam-service"][1]
        view = self.mods["reverseview"][1]
        self.assertRegex(hal, r"vendor:\s*true")
        self.assertRegex(hal, r'relative_install_path:\s*"hw"')
        self.assertRegex(view, r"system_ext_specific:\s*true")
        self.assertNotRegex(view, r"\bvendor:\s*true")

    def test_paths_inside_component_and_existing(self):
        for name, (_, body) in self.mods.items():
            for key in ("srcs", "local_include_dirs", "export_include_dirs", "init_rc", "vintf_fragments"):
                for p in bp_list(body, key):
                    self.assertFalse(p.startswith("/") or ".." in p.split("/"), (name, p))
                    if "*" not in p:
                        self.assertTrue(os.path.exists(os.path.join(WRAP, p)), (name, p))

    def test_process_boundary(self):
        hal = bp_list(self.mods["vendor.librehu.reversecam-service"][1], "srcs")
        view = bp_list(self.mods["reverseview"][1], "srcs")
        self.assertTrue(all(p.startswith("hal/") for p in hal))
        self.assertTrue(all(p.startswith("view/") for p in view))
        # A system process must not link Unisoc camera code; vendor must not link libgui (reverse-service §1).
        self.assertNotIn("libgui", self.mods["vendor.librehu.reversecam-service"][1])
        self.assertNotRegex(self.mods["reverseview"][1], r"CaptureWorker|GpioCdev|Sysfs")

    def test_every_portable_source_is_built_and_tested(self):
        built = set()
        for _, body in self.mods.values():
            built.update(bp_list(body, "srcs"))
        runner = read(HERE, "run_tests.sh")
        for d in ("common", "hal", "view"):
            for n in os.listdir(os.path.join(WRAP, d)):
                if n.endswith(".cpp"):
                    rel = d + "/" + n
                    self.assertIn(rel, built, rel)
                    if n != "EpollLoop.cpp":  # Linux-only
                        self.assertIn(rel, runner, rel)

    def test_no_gate_macro_defined_in_build(self):
        bp = read(WRAP, "Android.bp")
        for m in ("REVERSECAM_GATES_RV_IOC1_C2_PASSED", "REVERSEVIEW_GATE_RV_PM1_PASSED",
                  "REVERSEVIEW_GATE_RV_SF1_PASSED", "REVERSECAM_BRINGUP_ALLOW_VIDEO_SIGNAL"):
            self.assertNotRegex(strip_comments(bp), m)


def rc_services(text):
    out, cur = {}, None
    for line in text.splitlines():
        if re.match(r"^\s*#", line) or not line.strip():
            continue
        if line.startswith("service "):
            parts = line.split()
            cur = parts[1]
            out[cur] = {"path": parts[2], "opts": []}
        elif line.startswith("on "):
            cur = None
        elif cur and line.startswith((" ", "\t")):
            out[cur]["opts"].append(line.strip())
    return out


def rc_triggers(text):
    out, cur = {}, None
    for line in text.splitlines():
        if line.startswith("on "):
            cur = line[3:].strip()
            out[cur] = []
        elif line.startswith("service "):
            cur = None
        elif cur and line.strip() and not line.strip().startswith("#"):
            out[cur].append(line.strip())
    return out


class RcTest(unittest.TestCase):
    def check_common(self, opts):
        self.assertIn("class core", opts)
        self.assertIn("capabilities SYS_NICE", opts)
        self.assertIn("task_profiles ProcessCapacityHigh HighPerformance", opts)
        self.assertIn("restart_period 1", opts)
        self.assertIn("ioprio rt 4", opts)
        for bad in ("critical", "writepid", "oneshot", "disabled"):
            self.assertFalse(any(o.split()[0] == bad for o in opts), bad)

    def test_hal_rc(self):
        text = read(WRAP, "hal", "vendor.librehu.reversecam-service.rc")
        svc = rc_services(text)
        self.assertEqual(list(svc), ["vendor.reversecam"])
        s = svc["vendor.reversecam"]
        self.assertEqual(s["path"], "/vendor/bin/hw/vendor.librehu.reversecam-service")
        self.check_common(s["opts"])
        self.assertIn("user cameraserver", s["opts"])
        self.assertIn("group camera graphics system wakelock", s["opts"])
        self.assertIn("interface aidl vendor.librehu.reversecam.IReverseCamera/default", s["opts"])
        tr = rc_triggers(text)
        self.assertEqual(tr["post-fs"], ["start vendor.reversecam"])
        self.assertEqual(tr["post-fs-data"],
                         ["mkdir /data/vendor/reversecam 0770 cameraserver camera",
                          "setprop vendor.reversecam.data_ready 1"])
        self.assertNotIn("boot", tr)  # never waits for boot_completed (§3 row 5)

    def test_view_rc(self):
        text = read(WRAP, "view", "reverseview.rc")
        svc = rc_services(text)
        self.assertEqual(list(svc), ["reverseview"])
        s = svc["reverseview"]
        self.assertEqual(s["path"], "/system_ext/bin/reverseview")
        self.check_common(s["opts"])
        self.assertIn("user system", s["opts"])
        self.assertIn("group graphics system", s["opts"])
        self.assertFalse(any(o.startswith("interface") for o in s["opts"]))  # no VINTF entry for reverseview
        self.assertEqual(rc_triggers(text)["post-fs"], ["start reverseview"])


class VintfTest(unittest.TestCase):
    def test_manifest_fragment(self):
        root = ET.parse(os.path.join(WRAP, "hal", "vendor.librehu.reversecam.xml")).getroot()
        self.assertEqual(root.tag, "manifest")
        self.assertEqual(root.get("type"), "device")
        hals = root.findall("hal")
        self.assertEqual(len(hals), 1)
        h = hals[0]
        self.assertEqual(h.get("format"), "aidl")
        self.assertEqual(h.findtext("name"), "vendor.librehu.reversecam")
        self.assertEqual(h.findtext("version"), "1")
        self.assertEqual(h.findtext("fqname"), "IReverseCamera/default")

    def test_fcm_fragment(self):
        root = ET.parse(os.path.join(WRAP, "hal", "vendor.librehu.reversecam.fcm.xml")).getroot()
        self.assertEqual(root.tag, "compatibility-matrix")
        self.assertEqual(root.get("type"), "framework")
        h = root.find("hal")
        self.assertEqual(h.get("optional"), "true")
        self.assertEqual(h.findtext("name"), "vendor.librehu.reversecam")
        self.assertEqual(h.findtext("version"), "1")
        self.assertEqual(h.findtext("interface/name"), "IReverseCamera")
        self.assertEqual(h.findtext("interface/instance"), "default")

    def test_fcm_android16_variant(self):
        a15 = os.path.join(WRAP, "hal", "vendor.librehu.reversecam.fcm.xml")
        a16 = os.path.join(WRAP, "hal", "vendor.librehu.reversecam.fcm.a16.xml")
        r15, r16 = ET.parse(a15).getroot(), ET.parse(a16).getroot()
        self.assertEqual(r16.get("type"), "framework")
        h15, h16 = r15.find("hal"), r16.find("hal")
        self.assertIsNone(h16.get("optional"))  # not supported from Android 16 (VINTF match rules)
        self.assertNotIn("optional=", re.sub(r"<!--.*?-->", "", read(a16), flags=re.S))
        for path in ("name", "version", "interface/name", "interface/instance"):
            self.assertEqual(h15.findtext(path), h16.findtext(path), path)
        self.assertEqual(h16.get("format"), "aidl")
        doc = read(a15)
        self.assertIn("FCM-A16", doc)
        self.assertIn("Android 16", doc)
        self.assertIn("vendor.librehu.reversecam.fcm.a16.xml", doc)
        self.assertIn("FCM-A16", read(WRAP, "README.md"))

    def test_bp_installs_manifest_fragment(self):
        _, body = bp_modules(read(WRAP, "Android.bp"))["vendor.librehu.reversecam-service"]
        self.assertEqual(bp_list(body, "vintf_fragments"), ["hal/vendor.librehu.reversecam.xml"])


class SepolicyTest(unittest.TestCase):
    def setUp(self):
        self.vendor = te_rules(os.path.join(SEP, "vendor"))
        self.pub = te_rules(os.path.join(SEP, "system_ext", "public"))
        self.priv = te_rules(os.path.join(SEP, "system_ext", "private"))

    def stmts(self, rules):
        return [s for _, s in rules]

    def test_partition_placement(self):
        # init-selinux §4.1: the attribute and service type are platform-visible; coredomain-source rules are
        # system_ext private; vendor holds no rule whose source is reverseview or librehu_app.
        self.assertIn("hal_attribute(reversecam", " ".join(self.stmts(self.pub)))
        self.assertIn("type hal_reversecam_service, hal_service_type, service_manager_type",
                      self.stmts(self.pub))
        for s in self.stmts(self.vendor):
            self.assertNotRegex(s, r"^(allow|hal_client_domain\(|binder_call\(|binder_use\(|get_prop\(|set_prop\()"
                                   r"\s*(reverseview|librehu_app)\b", s)
            self.assertNotRegex(s, r"hal_attribute\(|type hal_reversecam_service|type reverseview\b", s)
        for s in self.stmts(self.priv):
            self.assertNotRegex(s, r"^(allow|allowxperm)\s+(?!reverseview\b|librehu_app\b)", s)
            self.assertNotRegex(s, r"hal_reversecam_default", s)

    def test_canonical_names(self):
        v = " ".join(self.stmts(self.vendor))
        for t in ("type hal_reversecam_default, domain", "hal_server_domain(hal_reversecam_default, hal_reversecam",
                  "type reverse_gpio_device", "type sprd_camera_device", "type sysfs_tp2850", "type sysfs_reverse_dt",
                  "type vendor_reversecam_data_file", "vendor_restricted_prop(vendor_reversecam_state_prop",
                  "vendor_internal_prop(vendor_reversecam_prop", "hal_client_domain(hal_reversecam_default, hal_fytmcu",
                  "wakelock_use(hal_reversecam_default"):
            self.assertIn(t, v)
        self.assertIn("type reverseview, domain", self.stmts(self.pub))
        p = " ".join(self.stmts(self.priv))
        for t in ("typeattribute reverseview coredomain", "hal_client_domain(reverseview, hal_reversecam",
                  "hal_client_domain(librehu_app, hal_reversecam", "power_service:service_manager find",
                  "binder_call(reverseview, system_server", "surfaceflinger_service:service_manager find"):
            self.assertIn(t, p)
        self.assertEqual(read(SEP, "vendor", "service_contexts").split(),
                         ["vendor.librehu.reversecam.IReverseCamera/default", "u:object_r:hal_reversecam_service:s0"])

    def test_contexts_match_spec(self):
        spec = read_spec(self, SPEC_SE)
        for line in read(SEP, "vendor", "property_contexts").strip().splitlines():
            self.assertIn(" ".join(line.split()), " ".join(spec.split()))
        fc = read(SEP, "vendor", "file_contexts")
        self.assertRegex(fc, r"/dev/gpiochip\[0-9\]\+\s+u:object_r:reverse_gpio_device:s0")
        self.assertRegex(fc, r"/dev/sprd_sensor\s+u:object_r:sprd_camera_device:s0")
        self.assertRegex(fc, r"/dev/sprd_image\s+u:object_r:sprd_camera_device:s0")
        self.assertNotRegex(strip_comments(fc, True), r"sprd_camera_heap")  # only if C-2-heap finds it
        genfs = strip_comments(read(SEP, "vendor", "genfs_contexts"), True)
        self.assertNotIn("sysfs_tp2850", genfs)  # the /sys/devices path is recorded on the unit, not guessed
        self.assertIn("/firmware/devicetree/base/reverse-input u:object_r:sysfs_reverse_dt:s0", genfs)

    def test_gpio_ioctls_exact(self):
        xp = [s for s in self.stmts(self.vendor) if s.startswith("allowxperm")]
        gpio = [s for s in xp if "reverse_gpio_device" in s]
        self.assertEqual(len(gpio), 1)
        self.assertEqual(ranges(gpio[0]), {0xb401, 0xb405, 0xb407})
        self.assertTrue(gpio[0].startswith("allowxperm hal_reversecam_default "))

    def test_no_camera_access_before_rv_ioc1(self):
        for s in self.stmts(self.vendor) + self.stmts(self.priv) + self.stmts(self.pub):
            if s.startswith(("allow ", "allowxperm ")):
                self.assertNotIn("sprd_camera_device", s, s)
                self.assertNotIn("dmabuf_system_heap_device", s, s)

    def test_neverallows_equal_spec(self):
        spec = strip_comments(read_spec(self, SPEC_SE))
        block = spec[spec.index("# Reverse camera"):spec.index("# Properties")]
        spec_rules = {" ".join(r.split()) for r in block.split(";") if r.strip() and "neverallow" in r}
        spec_rules = {re.sub(r"^# Reverse camera\s*", "", r) for r in spec_rules}
        ours = {s for f, s in self.vendor if f == "reversecam_neverallow.te" and s.startswith("neverallow")}
        strong_reverse_dt = "neverallow { domain -hal_reversecam_default } sysfs_reverse_dt:file { open read }"
        base_grant_form = ("neverallow { domain -hal_reversecam_default -init -vendor_init -ueventd -apexd "
                           "-vold -hal_bluetooth -hal_wifi -hal_wifi_supplicant -hal_telephony_server -tee "
                           "-wpa_supplicant_macsec } sysfs_reverse_dt:file { open read }")
        for r in spec_rules:
            self.assertIn(base_grant_form if r == strong_reverse_dt else r, ours, r)
        self.assertEqual(len(spec_rules), 5)
        prop = [s for s in ours if "property_service set" in s]
        self.assertEqual(len(prop), 1)
        self.assertIn(prop[0], " ".join(spec.split()))

    def test_ioctl_header_outer_bound_equals_policy(self):
        hdr = read(WRAP, "hal", "IoctlAllowlist.h")
        outer = hdr[hdr.index("kOuterBound{{"):hdr.index("}};", hdr.index("kOuterBound{{"))]
        hdr_set = set()
        for lo, hi in re.findall(r"\{(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\}", outer):
            hdr_set.update(range(int(lo, 16), int(hi, 16) + 1))
        na = [s for f, s in self.vendor if s.startswith("neverallowxperm * sprd_camera_device")]
        self.assertEqual(len(na), 1)
        self.assertEqual(hdr_set, ranges(na[0].split("~", 1)[1]))
        self.assertIn("constexpr bool kRvIoc1Recorded = false;", hdr)
        self.assertRegex(hdr, r"std::array<uint16_t, 0> kSensorAllowed\{\}")
        self.assertRegex(hdr, r"std::array<uint16_t, 0> kImageAllowed\{\}")


AOSP_NAMES = {
    # AOSP platform/public attributes, types, classes and macros the fragments use (system/sepolicy).
    "domain", "coredomain", "dev_type", "sysfs_type", "fs_type", "file_type", "data_file_type", "exec_type",
    "vendor_file_type", "system_file_type", "hal_service_type", "service_manager_type", "vendor_configs_file",
    "vendor_init", "init", "ueventd", "apexd", "vold", "tee", "wpa_supplicant_macsec", "shell",
    "servicemanager", "surfaceflinger", "surfaceflinger_service", "hal_bluetooth", "hal_wifi",
    "hal_wifi_supplicant", "hal_telephony_server",
    "system_server", "power_service", "hal_graphics_allocator", "self", "global_capability_class_set", "sys_nice",
    "chr_file", "file", "dir", "fd", "use", "binder", "call", "service_manager", "find", "property_service", "set",
    "ioctl", "open", "read", "write", "getattr", "create_dir_perms", "create_file_perms",
    "type", "typeattribute", "allow", "allowxperm", "neverallow", "neverallowxperm", "hal_attribute",
    "hal_server_domain", "hal_client_domain", "hal_attribute_service", "init_daemon_domain", "binder_use",
    "binder_call", "r_dir_file", "get_prop", "set_prop", "wakelock_use", "vendor_restricted_prop",
    "vendor_internal_prop", "userdebug_or_eng",
}
# Declared by another component in this tree (checked below against its files).
OTHER_COMPONENTS = {"fyt_mcu": "fytmcud", "hal_fytmcu": "fytmcud", "vendor_fytmcu_prop": "fytmcud"}
# Named by init-selinux but not declared anywhere in the tree yet: AV-5 cannot compile until their owners add them.
PENDING_EXTERNAL = {"librehu_app", "fyt_deadline"}


def declared(rules):
    out = set()
    for _, st in rules:
        st = st.replace("userdebug_or_eng: ", "")
        m = re.match(r"type (\w+)", st)
        if m:
            out.add(m.group(1))
        m = re.match(r"(?:vendor_restricted_prop|vendor_internal_prop)\((\w+)\)", st)
        if m:
            out.add(m.group(1))
        m = re.match(r"hal_attribute\((\w+)\)", st)
        if m:
            out.update({"hal_" + m.group(1), "hal_" + m.group(1) + "_client", "hal_" + m.group(1) + "_server"})
    return out


class PolicySnapshotTest(unittest.TestCase):
    def test_every_statement_exact(self):
        for part, want in POLICY.items():
            self.assertEqual(te_rules(os.path.join(SEP, part)), want, part)

    def test_every_context_line_exact(self):
        for f, want in CONTEXTS.items():
            got = [" ".join(line.split()) for line in read(SEP, f).splitlines()
                   if line.strip() and not line.strip().startswith("#")]
            self.assertEqual(got, want, f)

    def test_no_unexpected_policy_files(self):
        files = set()
        for root, _, names in os.walk(SEP):
            for n in names:
                files.add(os.path.relpath(os.path.join(root, n), SEP))
        want = set(CONTEXTS)
        for part, rules in POLICY.items():
            want |= {os.path.join(part, f) for f, _ in rules}
        self.assertEqual(files, want)

    def test_every_name_is_declared(self):
        ours = set()
        for part in POLICY:
            ours |= declared(te_rules(os.path.join(SEP, part)))
        for part in POLICY:
            for _, st in te_rules(os.path.join(SEP, part)):
                text = re.sub(r"0x[0-9a-fA-F]+", " ", st.replace("userdebug_or_eng:", ""))
                text = re.sub(r"^hal_attribute\((\w+)\)", r"hal_attribute(hal_\1)", text)
                for name in re.findall(r"[A-Za-z_][A-Za-z0-9_]*", text):
                    self.assertTrue(name in ours or name in AOSP_NAMES or name in OTHER_COMPONENTS
                                    or name in PENDING_EXTERNAL, (part, name, st))
        fyt = os.path.join(FYTMCUD, "android", "sepolicy")
        if not os.path.isdir(fyt):
            self.skipTest("fytmcud not available (set FYTMCUD_DIR)")
        theirs = set()
        for sub in ("vendor", os.path.join("system_ext", "public")):
            d = os.path.join(fyt, sub)
            if os.path.isdir(d):
                theirs |= declared(te_rules(d))
        for name in OTHER_COMPONENTS:
            self.assertIn(name, theirs, name)
        for name in PENDING_EXTERNAL:
            self.assertNotIn(name, theirs | ours, "now declared: move it out of PENDING_EXTERNAL")

    def test_vendor_names_are_vendor_or_public(self):
        # Vendor policy is compiled against public policy only: a type it names must be vendor-declared, public
        # (system_ext/public or AOSP public) or another component's vendor/public type (review finding 3).
        priv_only = declared(te_rules(os.path.join(SEP, "system_ext", "private")))
        vend = " ".join(s for _, s in te_rules(os.path.join(SEP, "vendor")))
        for name in priv_only:
            self.assertNotRegex(vend, r"\b%s\b" % name, name)
        self.assertNotIn("reverseview", priv_only)
        self.assertIn("reverseview", declared(te_rules(os.path.join(SEP, "system_ext", "public"))))

    def test_coredomain_attribute_only_private(self):
        for part in ("vendor", "system_ext/public"):
            for _, st in te_rules(os.path.join(SEP, part)):
                self.assertNotIn("coredomain", st)


AIDL_FIELDS = {
    "Frame": ["int id", "int streamGen", "long captureNs", "long frameCounter", "HardwareBuffer buffer", "int width",
              "int height", "int transform", "boolean fill"],
    "Settings": ["boolean mirror", "int rotation", "String deinterlace", "String fit"],
    "Stats": ["long lastEdgeNs", "long lastStreamOnNs", "long lastFirstFrameNs", "long lastPresentNs",
              "int framesDropped", "int framesStale", "int streamRestarts"],
}
AIDL_METHODS = {
    "IReverseCamera": ["ReverseState getState()", "void registerStateCallback(IReverseStateCallback cb)",
                       "void registerFrameClient(IReverseFrameCallback cb)", "void doneWithFrame(int id)",
                       "void reportPresented(int id, long presentNs)", "Settings getSettings()",
                       "void setSettings(in Settings s)", "Stats getStats()"],
    "IReverseStateCallback": ["oneway void onState(ReverseState state, StateReason reason, long timeNs)"],
    "IReverseFrameCallback": ["oneway void onFrame(in Frame frame)"],
}


class AidlRuleTest(unittest.TestCase):
    def body(self, t):
        b = strip_comments(read(SRC, t + ".aidl"))
        return b[b.index("{") + 1:b.rindex("}")]

    def test_parcelable_fields_exact(self):
        for t, want in AIDL_FIELDS.items():
            got = [" ".join(f.split()) for f in self.body(t).split(";") if f.strip()]
            self.assertEqual(got, want, t)

    def test_interface_methods_exact(self):
        for t, want in AIDL_METHODS.items():
            got = [" ".join(f.split()) for f in self.body(t).split(";") if f.strip()]
            self.assertEqual(got, want, t)

    def test_imports_exact(self):
        imports = {t: re.findall(r"^import ([\w.]+);", read(SRC, t + ".aidl"), flags=re.M) for t in AIDL_TYPES}
        self.assertEqual(imports["Frame"], ["android.hardware.graphics.common.HardwareBuffer"])
        for t in ("ReverseState", "StateReason", "Settings", "Stats"):
            self.assertEqual(imports[t], [], t)
        for t in AIDL_TYPES:
            self.assertRegex(read(SRC, t + ".aidl"), r"^// [^\n]*\n\npackage vendor\.librehu\.reversecam;", t)
            for i in imports[t]:
                self.assertTrue(i.startswith(("vendor.librehu.reversecam.", "android.hardware.graphics.common.")))

    def test_dump_banner_and_layout(self):
        for t in AIDL_TYPES:
            d = read(DUMP, "vendor", "librehu", "reversecam", t + ".aidl")
            self.assertIn("THIS FILE IS IMMUTABLE. DO NOT EDIT IN ANY CASE.", d)
            self.assertNotIn("import ", d)
        # One frozen version plus the ToT dump the build checks every generated backend against.
        self.assertEqual(sorted(os.listdir(API_DIR)), ["1", "current"])
        self.assertEqual(len(read(DUMP, ".hash").strip().splitlines()), 1)

    def test_only_oneway_callbacks(self):
        for t in ("IReverseStateCallback", "IReverseFrameCallback"):
            for m in self.body(t).split(";"):
                if m.strip():
                    self.assertTrue(m.strip().startswith("oneway "), (t, m))


def tree_files(directory):
    """{relative path: bytes} of every file under a directory."""
    out = {}
    for root, _, names in os.walk(directory):
        for n in names:
            p = os.path.join(root, n)
            with open(p, "rb") as f:
                out[os.path.relpath(p, directory)] = f.read()
    return out


class AidlCurrentTest(unittest.TestCase):
    """aidl_api/<name>/current: the ToT dump that aidl_interface API-checks every generated backend against. With
    `frozen: true` the build fails unless it exists and equals the latest frozen version."""

    def test_current_is_frozen_v1_byte_for_byte_without_hash(self):
        v1 = tree_files(DUMP)
        self.assertIn(".hash", v1)
        del v1[".hash"]
        cur = tree_files(CURRENT)
        self.assertNotIn(".hash", cur)
        self.assertEqual(sorted(cur), sorted(v1))  # same files, nothing extra
        for rel in v1:
            self.assertEqual(cur[rel], v1[rel], rel)

    def test_current_matches_sources(self):
        dumped = os.path.join(CURRENT, "vendor", "librehu", "reversecam")
        self.assertEqual(sorted(f[:-5] for f in os.listdir(dumped)), sorted(AIDL_TYPES))
        for t in AIDL_TYPES:
            self.assertEqual(aidl_norm(read(SRC, t + ".aidl"), qualify=True),
                             aidl_norm(read(dumped, t + ".aidl"), qualify=False), t)

    def test_generated_ndk_and_java_modules_have_current(self):
        kind, body = bp_modules(read(AIDL, "Android.bp"))[AIDL_NAME]
        self.assertEqual(kind, "aidl_interface")
        # aidl_interface reads aidl_api/<module name>/{<version>,current}: the directory must carry the name.
        self.assertEqual(os.path.basename(API_DIR), AIDL_NAME)
        self.assertRegex(body, r"frozen:\s*true")
        backend = body[body.index("backend:"):]
        enabled = {}
        for b in ("cpp", "java", "ndk", "rust"):
            blk = re.search(r"\b" + b + r":\s*\{([^{}]*)\}", backend)
            self.assertIsNotNone(blk, b)
            enabled[b] = re.search(r"enabled:\s*(true|false)", blk.group(1)).group(1) == "true"
        self.assertEqual(enabled, {"cpp": False, "java": True, "ndk": True, "rust": False})
        versions = re.findall(r'version:\s*"(\d+)"', body)
        self.assertEqual(versions, ["1"])
        latest = versions[-1]
        # The ToT imports equal V1's, so current (= V1) is valid for the ToT build as well.
        tot_imports = bp_list(body[:body.index("versions_with_info")], "imports")
        v1_imports = bp_list(body[body.index("versions_with_info"):], "imports")
        self.assertEqual(tot_imports, v1_imports)
        generated = {"%s-V%s-%s" % (AIDL_NAME, latest, b) for b, on in enabled.items() if on}
        self.assertEqual(generated, {AIDL_NAME + "-V1-ndk", AIDL_NAME + "-V1-java"})
        # Both generated modules build from the frozen version and are API-checked against current.
        self.assertTrue(os.path.isfile(os.path.join(API_DIR, latest, ".hash")))
        self.assertTrue(os.path.isdir(os.path.join(CURRENT, "vendor", "librehu", "reversecam")))
        # Every consumer in this repo links one of those generated modules: no V2, no unversioned alias, no
        # disabled backend.
        used = set()
        for root, _, names in os.walk(ROOT):
            if "Android.bp" in names:
                used.update(re.findall(r'"(%s(?:-V\d+)?-(?:ndk|java|cpp|rust))"' % re.escape(AIDL_NAME),
                                       strip_comments(read(root, "Android.bp"))))
        self.assertEqual(used, {AIDL_NAME + "-V1-ndk"})
        self.assertTrue(used <= generated)


def mk_assign(text, var):
    m = re.search(r"^" + var + r"[ \t]*:=[ \t]*([^\n#]*)", text, flags=re.M)
    return m.group(1).split() if m else None


class AdapterContractTest(unittest.TestCase):
    """android/reversecam-adapters.mk: fixed future variant names, and every gate fails the product build until
    its variant module exists."""

    FIXED = {"CAPTURE": "vendor.librehu.reversecam-service_dcam", "DISPLAY": "reverseview_sf"}
    DEFAULTS = {"CAPTURE": "vendor.librehu.reversecam-service", "DISPLAY": "reverseview"}

    def test_fixed_names(self):
        mk = read(ADAPTERS_MK)
        self.assertEqual(mk_assign(mk, "REVERSECAM_CAPTURE_ADAPTER_MODULE"), [self.FIXED["CAPTURE"]])
        self.assertEqual(mk_assign(mk, "REVERSECAM_DISPLAY_ADAPTER_MODULE"), [self.FIXED["DISPLAY"]])
        mods = bp_modules(read(WRAP, "Android.bp"))
        for gate, default in self.DEFAULTS.items():
            self.assertEqual(mods[default][0], "cc_binary", gate)  # the fail-closed default the variant overrides

    def test_defined_list_matches_blueprints(self):
        defined = mk_assign(read(ADAPTERS_MK), "REVERSECAM_ADAPTER_MODULES_DEFINED")
        self.assertIsNotNone(defined)
        mods = {}
        for root, _, names in os.walk(ROOT):
            if "Android.bp" in names:
                mods.update(bp_modules(read(root, "Android.bp")))
        self.assertEqual(sorted(defined), sorted(n for n in self.FIXED.values() if n in mods))
        for gate, name in self.FIXED.items():
            if name in mods:
                self.assertIn(self.DEFAULTS[gate], bp_list(mods[name][1], "overrides"), name)
        # No adapter is written (CaptureBackend.h, FailClosed.h are the only implementations), so none may be
        # declared or defined, and both gate macros still stop the compile.
        self.assertEqual(defined, [])
        self.assertIn("#error", read(WRAP, "hal", "CaptureWorker.cpp"))
        self.assertIn("#error", read(WRAP, "view", "android", "main.cpp"))

    def make(self, gates, extra=()):
        tool = shutil.which("make")
        if not tool:
            self.skipTest("make not installed")
        with tempfile.TemporaryDirectory() as d:
            lines = ["%s := %s" % ("REVERSECAM_GATE_" + k, v) for k, v in gates.items()]
            lines += ["include " + ADAPTERS_MK, "$(info PACKAGES=[$(REVERSECAM_ADAPTER_PACKAGES)])", "all: ; @:"]
            with open(os.path.join(d, "Makefile"), "w") as f:
                f.write("\n".join(lines) + "\n")
            env = {k: v for k, v in os.environ.items() if not k.startswith(("MAKE", "MFLAGS", "REVERSECAM_"))}
            p = subprocess.run([tool, "-s", "-f", "Makefile"] + list(extra), cwd=d, env=env,
                               capture_output=True, text=True)
        m = re.search(r"PACKAGES=\[(.*)\]", p.stdout)
        return p.returncode, (m.group(1).split() if m else None), p.stderr

    def test_all_gates_off_adds_nothing(self):
        for gates in ({}, {"CAPTURE": "", "DISPLAY": "", "EARLY_KMS": ""},
                      {"CAPTURE": "false", "DISPLAY": "false", "EARLY_KMS": "false"}):
            rc, pkgs, err = self.make(gates)
            self.assertEqual((rc, pkgs), (0, []), (gates, err))

    def test_each_gate_fails_closed_without_its_module(self):
        cases = {"CAPTURE": self.FIXED["CAPTURE"] + " does not exist yet",
                 "DISPLAY": self.FIXED["DISPLAY"] + " does not exist yet",
                 "EARLY_KMS": "no module contract yet"}
        for gate, msg in cases.items():
            rc, pkgs, err = self.make({gate: "true"})
            self.assertNotEqual(rc, 0, gate)
            self.assertIsNone(pkgs, gate)
            self.assertIn(msg, err, gate)

    def test_gate_adds_only_its_fixed_module_once_defined(self):
        # The error is tied to the defined list, not unconditional: a defined variant is the one package added.
        for gate, name in self.FIXED.items():
            rc, pkgs, err = self.make({gate: "true"}, ["REVERSECAM_ADAPTER_MODULES_DEFINED=" + name])
            self.assertEqual((rc, pkgs), (0, [name]), err)
        rc, pkgs, err = self.make({"CAPTURE": "true", "DISPLAY": "true"},
                                  ["REVERSECAM_ADAPTER_MODULES_DEFINED=" + self.FIXED["DISPLAY"]])
        self.assertNotEqual(rc, 0)
        self.assertIn(self.FIXED["CAPTURE"] + " does not exist yet", err)

    def test_bad_gate_values_rejected(self):
        for gate in ("CAPTURE", "DISPLAY", "EARLY_KMS"):
            for bad in ("yes", "1", "TRUE", "true false"):
                rc, _, err = self.make({gate: bad})
                self.assertNotEqual(rc, 0, (gate, bad))
                self.assertIn("must be true or false", err, (gate, bad))


ANDROID_ONLY = [os.path.join("hal", "android", n) for n in os.listdir(os.path.join(WRAP, "hal", "android"))] + \
               [os.path.join("view", "android", n) for n in os.listdir(os.path.join(WRAP, "view", "android"))]
ALL_CXX = []
for root, _, names in os.walk(WRAP):
    for n in names:
        if n.endswith((".cpp", ".h")):
            ALL_CXX.append(os.path.relpath(os.path.join(root, n), WRAP))


class SourceTest(unittest.TestCase):
    def test_only_gpio_uapi_ioctls(self):
        for rel in ALL_CXX:
            code = strip_comments(read(WRAP, rel))
            calls = re.findall(r"::ioctl\(\s*\w+\s*,\s*(\w+)", code)
            if rel.endswith("GpioCdevLinuxOps.cpp"):
                self.assertEqual(sorted(set(calls)), ["GPIO_GET_CHIPINFO_IOCTL", "GPIO_V2_GET_LINEINFO_IOCTL",
                                                      "GPIO_V2_GET_LINE_IOCTL", "GPIO_V2_LINE_GET_VALUES_IOCTL"])
            else:
                self.assertEqual(calls, [], rel)
            self.assertNotRegex(code, r"SPRD_(IMG|ISP|SENSOR)_IO|SENSOR_IO_|sprd_img\.h|sprd_sensor\.h", rel)
            self.assertNotIn('"/dev/sprd', code, rel)

    def test_line_fd_ioctl_not_on_chip_fd(self):
        code = strip_comments(read(WRAP, "hal", "android", "GpioCdevLinuxOps.cpp"))
        self.assertRegex(code, r"::ioctl\(lineFd, GPIO_V2_LINE_GET_VALUES_IOCTL")
        for c in ("GPIO_GET_CHIPINFO_IOCTL", "GPIO_V2_GET_LINEINFO_IOCTL", "GPIO_V2_GET_LINE_IOCTL"):
            self.assertRegex(code, r"::ioctl\(chipFd, " + c)
        for n in ("0xb401", "0xb405", "0xb407"):
            self.assertIn(n, code)  # static_asserts tie the UAPI to the policy

    def test_no_raw_gpio_numbers_or_sysfs_gpio(self):
        for rel in ALL_CXX:
            code = strip_comments(read(WRAP, rel))
            self.assertNotIn("/sys/class/gpio", code, rel)
            self.assertNotRegex(code, r"\bgpio\w*\s*=\s*\d{2,}\b", rel)
            self.assertNotRegex(code, r"(?i)offsets\[0\]\s*=\s*\d", rel)
        # The only lookups are by chip label and DT line name.
        line = strip_comments(read(WRAP, "hal", "GpioCdev.cpp"))
        self.assertIn("planGpioRequest(chips, chipLabel_, lineName_, debounceUs_)", line)
        self.assertIn("checkLineRequest(*plan.request, debounceUs_)", line)

    def test_no_runtime_polarity_or_trigger_source(self):
        for rel in ALL_CXX:
            code = strip_comments(read(WRAP, rel))
            self.assertNotRegex(code, r'GetProperty\("(?!ro\.build\.type|vendor\.reversecam\.data_ready)', rel)
            self.assertNotRegex(code, r"(?i)setExternalReverse|invertPolarity|gpioActiveLow", rel)
        main = strip_comments(read(WRAP, "hal", "android", "main.cpp"))
        self.assertIn("p.allowVideoSignal = false;", main)
        self.assertIn("#error", read(WRAP, "hal", "android", "main.cpp"))

    def test_no_display_power_calls(self):
        for rel in ALL_CXX:
            code = strip_comments(read(WRAP, rel))
            self.assertNotRegex(code, r"goToSleep\s*\(|setPowerMode\s*\(|setDisplayPowerMode", rel)

    def test_fail_closed_adapters_wired(self):
        hal = strip_comments(read(WRAP, "hal", "android", "main.cpp"))
        self.assertIn("FailClosedCapture capture;", hal)
        self.assertIn("FailClosedCopier copier;", hal)
        self.assertRegex(hal, r"std::optional<HardwareBuffer> dup\(int32_t\) override \{ return std::nullopt; \}")
        view = strip_comments(read(WRAP, "view", "android", "main.cpp"))
        self.assertIn("FailClosedCompositor compositor;", view)
        self.assertIn("FailClosedPowerManager pm;", view)
        self.assertNotRegex(view, r"SurfaceComposerClient|IPowerManager")
        cw = read(WRAP, "hal", "CaptureWorker.cpp")
        self.assertRegex(cw, r"#if defined\(REVERSECAM_GATES_RV_IOC1_C2_PASSED\)\s*\n(//[^\n]*\n)*#error")
        vm = read(WRAP, "view", "android", "main.cpp")
        self.assertRegex(vm, r"REVERSEVIEW_GATE_RV_PM1_PASSED\) \|\| defined\(REVERSEVIEW_GATE_RV_SF1_PASSED\)\n#error")

    def test_requesting_sid_before_add_service(self):
        code = strip_comments(read(WRAP, "hal", "android", "ReverseCameraAidl.cpp"))
        i = code.index("AIBinder_setRequestingSid(binder.get(), true)")
        j = code.index("AServiceManager_addService(")
        self.assertLess(i, j)
        # Every method hands the calling SID to ServiceCore.
        for m in ("getState", "registerStateCallback", "registerFrameClient", "doneWithFrame", "reportPresented",
                  "getSettings", "setSettings", "getStats"):
            body = code[code.index("ReverseCameraAidl::" + m + "("):]
            body = body[:body.index("\n}\n")]
            self.assertIn("AIBinder_getCallingSid()", body, m)

    def test_death_links(self):
        code = strip_comments(read(WRAP, "hal", "android", "ReverseCameraAidl.cpp"))
        self.assertIn("onFrameClientDied(c->token)", code)
        self.assertIn("onStateCallbackDied(c->token)", code)
        self.assertEqual(code.count("link(") - code.count("bool ReverseCameraAidl::link("), 2)
        view = strip_comments(read(WRAP, "view", "android", "HalClientAidl.cpp"))
        self.assertIn("AIBinder_linkToDeath", view)
        self.assertIn("vc.onHalDied(inst)", view)

    def test_caller_table_in_one_place(self):
        auth = strip_comments(read(WRAP, "common", "CallerAuth.cpp"))
        self.assertIn('"u:r:reverseview:s0"', read(WRAP, "common", "CallerAuth.h"))
        for rel in ALL_CXX:
            if rel.startswith(os.path.join("common", "CallerAuth")):
                continue
            self.assertNotRegex(strip_comments(read(WRAP, rel)), r'"u:r:\w+:s0"', rel)
        self.assertIn("case Method::GET_SETTINGS:\n        case Method::SET_SETTINGS: return c == CallerDomain::LIBREHU_APP;", auth)

    def test_view_outgoing_hal_calls_via_outbox(self):
        vc = strip_comments(read(WRAP, "view", "ViewController.cpp"))
        self.assertNotRegex(vc, r"session_->")  # never a direct (blocking) call on the present thread
        self.assertIn("outbox_.tryPost(", vc)
        for m in ("doneWithFrame", "reportPresented", "registerStateCallback", "registerFrameClient"):
            self.assertRegex(vc, r"s->" + m + r"\(", m)
        main = strip_comments(read(WRAP, "view", "android", "main.cpp"))
        self.assertIn("CallQueue outbox;", main)
        self.assertLess(main.index("outbox.start();"), main.index("ViewController controller("))
        self.assertIn("ViewController controller(clock, compositor, pm, &log, buffers, outbox, present);", main)
        hc = strip_comments(read(WRAP, "view", "android", "HalClientAidl.cpp"))
        self.assertNotIn("->doneWithFrame(", hc.split("class Session")[0])

    def test_frame_returns_never_dropped(self):
        vc = strip_comments(read(WRAP, "view", "ViewController.cpp"))
        done = vc[vc.index("void ViewController::doneWithFrame("):]
        done = done[:done.index("\n}\n")]
        self.assertIn("returns_->ids.insert(id);", done)
        self.assertNotIn("erase", done.split("buffers_.erase(id);", 1)[1])  # the id is never removed unsent
        drain = vc[vc.index("void ViewController::queueDrain("):]
        drain = drain[:drain.index("\nvoid ViewController::doneWithFrame(")]
        self.assertLess(drain.index("s->doneWithFrame(id)"), drain.index("s->reportPresented(pid, pns)"))
        self.assertRegex(drain, r"if \(!queued\) \{[^}]*box->drainQueued = false;")
        self.assertIn("queueDrain();", vc[vc.index("void ViewController::tick("):])

    def test_tp_watch_closes_on_error(self):
        main = strip_comments(read(WRAP, "hal", "android", "main.cpp"))
        h = main[main.index("FdWatch tpReg("):main.index("int64_t nextTpPoll")]
        self.assertIn("tpWatch.onEvent((events & (EPOLLERR | EPOLLHUP)) != 0)", h)
        self.assertIn("tpReg.sync(tpWatch.fd(), tpWatch.generation());", h)
        src = strip_comments(read(WRAP, "hal", "SysfsInputs.cpp"))
        ev = src[src.index("bool Tp2850SignalWatch::onEvent("):]
        self.assertIn("if (!rearm() && errorBit)", ev[:ev.index("\n}\n")])

    def test_fcm_a16_gate_in_spec(self):
        spec = read_spec(self, SPEC_RS)
        sec = spec[spec.index("## 11. Tests and gates"):spec.index("## 12.")]
        row = [l for l in sec.splitlines() if l.startswith("| FCM-A16 |")]
        self.assertEqual(len(row), 1)
        self.assertIn("blocking", row[0])
        self.assertIn("vendor.librehu.reversecam.fcm.a16.xml", row[0])

    def test_callback_callers_checked(self):
        hc = strip_comments(read(WRAP, "view", "android", "HalClientAidl.cpp"))
        for m in ("onState(", "onFrame("):
            body = hc[hc.index("ndk::ScopedAStatus " + m):]
            first = body[body.index("{") + 1:].strip().splitlines()[0]
            self.assertIn("isReverseHalSid(AIBinder_getCallingSid())", first, m)
        i = hc.index("AIBinder_setRequestingSid(stateCb->asBinder().get(), true)")
        j = hc.index("AIBinder_setRequestingSid(frameCb->asBinder().get(), true)")
        self.assertLess(max(i, j), hc.index("std::make_shared<Session>("))
        fy = strip_comments(read(WRAP, "hal", "android", "FytMcuAccClient.cpp"))
        body = fy[fy.index("ndk::ScopedAStatus onPowerStatus("):]
        first = body[body.index("{") + 1:].strip().splitlines()[0]
        self.assertIn("isFytMcuSid(AIBinder_getCallingSid())", first)
        self.assertLess(fy.index("AIBinder_setRequestingSid(cb->asBinder().get(), true)"),
                        fy.index("registerCallback(cb)"))

    def test_frame_calls_bound_and_single_death_link(self):
        code = strip_comments(read(WRAP, "hal", "android", "ReverseCameraAidl.cpp"))
        for m in ("registerFrameClient", "doneWithFrame", "reportPresented"):
            body = code[code.index("ReverseCameraAidl::" + m + "("):]
            body = body[:body.index("\n}\n")]
            self.assertIn("AIBinder_getCallingPid()", body, m)
        self.assertIn("if (e == Ex::NONE && added) link(b.get(), token, false);", code)

    def test_gpio_and_tp_watches(self):
        main = strip_comments(read(WRAP, "hal", "android", "main.cpp"))
        self.assertIn("gpioReg.sync(gpioLine->pollFd(), gpioLine->generation());", main)
        self.assertIn("tpReg.sync(tpWatch.fd(), tpWatch.generation());", main)
        self.assertNotRegex(main, r"fd\s*==\s*watched")
        poll = main[main.index("if (clock.boottimeNs() >= nextTpPoll)"):]
        poll = poll[:poll.index("}")]
        self.assertIn("tpWatch.ensureOpen();", poll)
        loop = strip_comments(read(WRAP, "common", "EpollLoop.cpp"))
        self.assertIn("errno != EEXIST", loop)
        self.assertIn("++generation_;", strip_comments(read(WRAP, "hal", "GpioCdev.cpp")))

    def test_android_only_sources_listed(self):
        self.assertGreaterEqual(len([p for p in ANDROID_ONLY if p.endswith(".cpp")]), 6)


if __name__ == "__main__":
    unittest.main(verbosity=1)
