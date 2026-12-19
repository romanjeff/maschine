// install.sh and uninstall.sh (ruling 28), run with /bin/sh into a temporary DESTROOT with a stub systemctl and a
// stub mount that record their calls. Never touches /ni, /etc/systemd or /run/systemd, and never remounts anything.
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <vector>

#ifndef BRIDGE_SOURCE_DIR
#error "BRIDGE_SOURCE_DIR must name the bridge/ folder"
#endif

namespace {

const std::string kDaemon = std::string(BRIDGE_SOURCE_DIR) + "/daemon";

std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

int count(const std::string& hay, const std::string& needle) {
    int n = 0;
    for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
    return n;
}

bool exists(const std::string& path) { struct stat st; return lstat(path.c_str(), &st) == 0; }

// Every path under root with its type, mode and content (symlinks: their target).
void snapshot(const std::string& root, const std::string& rel, std::map<std::string, std::string>& out) {
    DIR* d = opendir((root + rel).c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        const std::string name = e->d_name;
        if (name == "." || name == "..") continue;
        const std::string r = rel + "/" + name, p = root + r;
        struct stat st{};
        lstat(p.c_str(), &st);
        char mode[16];
        snprintf(mode, sizeof mode, "%o ", unsigned(st.st_mode));
        if (S_ISDIR(st.st_mode)) {
            out[r] = std::string(mode) + "dir";
            snapshot(root, r, out);
        } else if (S_ISLNK(st.st_mode)) {
            char buf[512] = {};
            const ssize_t n = readlink(p.c_str(), buf, sizeof buf - 1);
            out[r] = std::string(mode) + "-> " + std::string(buf, n > 0 ? size_t(n) : 0);
        } else {
            out[r] = std::string(mode) + readFile(p);
        }
    }
    closedir(d);
}

struct Env {
    TempDir dir;
    std::string root, calls, stub, mountCalls, mountStub, rwMarker, binary, out;
    Env() {
        root = dir.file("root");
        calls = dir.file("systemctl-calls");
        stub = dir.file("systemctl");
        mountCalls = dir.file("mount-calls");
        mountStub = dir.file("mount");
        rwMarker = dir.file("root-is-rw");   // there while the stub mount has "/" read-write
        binary = dir.file("bridged");
        out = dir.file("out");
        mkdir(root.c_str(), 0755);
        // systemctl: records; "enable" and "disable" note whether "/" was writable then; fails a verb named in
        // <dir>/systemctl-fails.
        std::ofstream(stub) << "#!/bin/sh\necho \"$*\" >> " << calls << "\n"
                            << "case \"$1\" in enable|disable) [ -e " << rwMarker << " ] || echo \"$1 while read-only\" >> "
                            << calls << " ;; esac\n"
                            << "[ -e " << dir.file("systemctl-fails") << " ] && [ \"$(cat " << dir.file("systemctl-fails")
                            << ")\" = \"$1\" ] && exit 1\nexit 0\n";
        chmod(stub.c_str(), 0755);
        // mount: records; "remount,rw" makes the marker, "remount,ro" removes it; <dir>/rw-fails or <dir>/ro-fails
        // make that one fail.
        std::ofstream(mountStub) << "#!/bin/sh\necho \"$*\" >> " << mountCalls << "\n"
                                 << "case \"$*\" in\n"
                                 << "  *remount,rw*) [ -e " << dir.file("rw-fails") << " ] && exit 32; : > " << rwMarker << " ;;\n"
                                 << "  *remount,ro*) [ -e " << dir.file("ro-fails") << " ] && exit 32; rm -f " << rwMarker << " ;;\n"
                                 << "esac\nexit 0\n";
        chmod(mountStub.c_str(), 0755);
        std::ofstream(binary) << "#!/bin/sh\necho bridged 0.0.0-test\n";
        chmod(binary.c_str(), 0755);
    }
    void fail(const std::string& what, const std::string& content = "") { std::ofstream(dir.file(what)) << content; }
    void heal() { for (const char* f : {"systemctl-fails", "rw-fails", "ro-fails"}) remove(dir.file(f).c_str()); }
    int run(const std::string& script, const std::string& args = "") {
        const std::string cmd = "DESTROOT=" + root + " SYSTEMCTL=" + stub + " MOUNT=" + mountStub + " BRIDGED=" +
                                binary + " /bin/sh " + kDaemon + "/" + script + " " + args + " > " + out + " 2>&1";
        const int rc = system(cmd.c_str());
        printf("%s %s: exit %d\n%s", script.c_str(), args.c_str(), WIFEXITED(rc) ? WEXITSTATUS(rc) : -1,
               readFile(out).c_str());
        return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
    }
    std::string output() { return readFile(out); }
    std::string systemctlCalls() { return readFile(calls); }
    std::string mounts() { return readFile(mountCalls); }
    bool rootWritable() { return exists(rwMarker); }
    std::map<std::string, std::string> tree() {
        std::map<std::string, std::string> t;
        snapshot(root, "", t);
        return t;
    }
    std::string runUnit() { return root + "/run/systemd/system/bridged.service"; }
    std::string etcUnit() { return root + "/etc/systemd/system/bridged.service"; }
};

void printChanges(const char* test, const std::map<std::string, std::string>& before,
                  const std::map<std::string, std::string>& after) {
    for (const auto& [k, v] : after)
        if (!before.count(k) || before.at(k) != v) printf("%s: changed %s\n", test, k.c_str());
    for (const auto& [k, v] : before)
        if (!after.count(k)) printf("%s: removed %s\n", test, k.c_str());
}

void checkUnit(const std::string& text) {
    CHECK(count(text, "Restart=always") == 1 && count(text, "After=sound.target") == 1);
    CHECK(count(text, "StartLimitIntervalSec=0") == 1 && text.find("StartLimitIntervalSec=0") < text.find("[Service]"));
    CHECK(count(text, "WantedBy=multi-user.target") == 1 && count(text, "ExecStart=/ni/bridge/bin/bridged") == 1);
}

} // namespace

// Both scripts parse as POSIX sh (and as busybox ash where busybox exists), and use none of bash's extensions nor
// GNU-only options busybox lacks.
static void scriptsArePosix() {
    for (const char* s : {"install.sh", "uninstall.sh"}) {
        const std::string path = kDaemon + "/" + s;
        CHECK(system(("/bin/sh -n " + path).c_str()) == 0);
        if (system("command -v busybox > /dev/null 2>&1") == 0) CHECK(system(("busybox sh -n " + path).c_str()) == 0);
        const std::string text = readFile(path);
        CHECK(text.rfind("#!/bin/sh\n", 0) == 0);
        for (const char* bashism : {"[[", "<<<", "function ", "${!", "$'", "source ", "pushd", "declare ", "<(",
                                    "timeout ", "curl ", "nice ", "==", "&>", "--one-file-system", "head -c",
                                    "readlink -f", "realpath ", "pipefail"})
            if (count(text, bashism)) { printf("scriptsArePosix: %s uses \"%s\"\n", s, bashism); CHECK(false); }
    }
}

// The default, a test install (the release image's / is read-only): the unit in /run/systemd/system (RAM: gone at the
// next boot), not enabled, nothing remounted. Run twice: the same tree, the unit written once, config.json kept as
// the user left it.
static void installIsIdempotent() {
    Env e;
    CHECK(e.run("install.sh") == 0);
    checkUnit(readFile(e.runUnit()));
    CHECK(!exists(e.etcUnit()) && !exists(e.root + "/etc"));
    CHECK(readFile(e.root + "/ni/bridge/bin/bridged") == readFile(e.binary));
    struct stat st{};
    CHECK(stat((e.root + "/ni/bridge/bin/bridged").c_str(), &st) == 0 && (st.st_mode & 0111) != 0);
    CHECK(exists(e.root + "/ni/bridge/logs"));
    CHECK(count(readFile(e.root + "/ni/bridge/config.json"), "\"devices\"") == 1);
    CHECK(count(e.output(), "--persistent") >= 1);   // says how to make it stay

    // The user edits the config; a second install (after an NI update) changes nothing.
    std::ofstream(e.root + "/ni/bridge/config.json") << "{ \"devices\": [ { \"match\": \"Syntakt\" } ] }\n";
    const auto before = e.tree();
    CHECK(e.run("install.sh") == 0);
    const auto after = e.tree();
    CHECK(before == after);
    if (before != after) printChanges("installIsIdempotent", before, after);
    int units = 0;
    for (const auto& [k, v] : after) if (k.find("bridged.service") != std::string::npos) ++units;
    CHECK(units == 1);
    const std::string calls = e.systemctlCalls();
    printf("installIsIdempotent: systemctl calls:\n%s", calls.c_str());
    CHECK(count(calls, "daemon-reload") == 2 && count(calls, "enable") == 0);
    CHECK(count(calls, "restart bridged.service") == 2 && count(calls, "is-active") == 2);
    CHECK(e.mounts().empty());
}

// --persistent: / remounted read-write, the unit in /etc/systemd/system, enabled, and / read-only again. A test
// install's unit in /run (it would hide the one in /etc until the next boot) is removed. Run twice: the same tree.
static void persistentInstallRemountsAndGoesBackReadOnly() {
    Env e;
    CHECK(e.run("install.sh") == 0);   // a test install first
    CHECK(exists(e.runUnit()));
    CHECK(e.run("install.sh", "--persistent") == 0);
    checkUnit(readFile(e.etcUnit()));
    CHECK(!exists(e.runUnit()));
    CHECK(!e.rootWritable());
    std::string mounts = e.mounts();
    printf("persistentInstallRemountsAndGoesBackReadOnly: mount calls:\n%s", mounts.c_str());
    CHECK(mounts == "-o remount,rw /\n-o remount,ro /\n");
    std::string calls = e.systemctlCalls();
    CHECK(count(calls, "enable bridged.service") == 1 && count(calls, "while read-only") == 0);
    CHECK(count(calls, "restart bridged.service") == 2 && count(calls, "is-active") == 2);

    const auto before = e.tree();
    CHECK(e.run("install.sh", "--persistent") == 0);
    const auto after = e.tree();
    CHECK(before == after);
    if (before != after) printChanges("persistentInstallRemountsAndGoesBackReadOnly", before, after);
    CHECK(!e.rootWritable() && count(e.mounts(), "remount,ro") == 2);
    CHECK(e.run("install.sh", "--bogus") == 2);
}

// The remount to read-write fails: nothing is written anywhere, systemctl is not called.
static void persistentRefusesWhenRemountFails() {
    Env e;
    e.fail("rw-fails");
    CHECK(e.run("install.sh", "--persistent") != 0);
    CHECK(e.tree().empty());
    CHECK(!exists(e.calls));
    CHECK(e.mounts() == "-o remount,rw /\n");
    CHECK(count(e.output(), "read-write") >= 1);
}

// Whatever fails after the remount, / goes back to read-only; a failed remount to read-only fails the install.
static void persistentAlwaysRemountsReadOnly() {
    Env e;
    e.fail("systemctl-fails", "enable");
    CHECK(e.run("install.sh", "--persistent") != 0);
    CHECK(!e.rootWritable());
    std::string mounts = e.mounts();
    CHECK(mounts.size() >= 16 && mounts.compare(mounts.size() - 16, 16, "-o remount,ro /\n") == 0);
    e.heal();
    e.fail("ro-fails");
    CHECK(e.run("install.sh", "--persistent") != 0);
    CHECK(count(e.output(), "read-only") >= 1);
    e.heal();
    CHECK(e.run("install.sh", "--persistent") == 0);
    CHECK(!e.rootWritable());
}

// A missing binary is an error before anything is touched.
static void installWithoutBinaryChangesNothing() {
    for (const char* args : {"", "--persistent"}) {
        Env e;
        remove(e.binary.c_str());
        CHECK(e.run("install.sh", args) != 0);
        CHECK(e.tree().empty());
        CHECK(!exists(e.calls) && e.mounts().empty());
    }
}

// uninstall.sh: stops the service, removes the units (the one in /etc with / read-write meanwhile, then read-only
// again; the one in /run without a remount) and the program; keeps config.json and the logs unless --purge.
static void uninstallKeepsConfigUnlessPurge() {
    {
        Env e;   // a test install: nothing remounted
        CHECK(e.run("install.sh") == 0);
        CHECK(e.run("uninstall.sh") == 0);
        CHECK(!exists(e.runUnit()) && !exists(e.root + "/ni/bridge/bin/bridged"));
        CHECK(e.mounts().empty() && count(e.systemctlCalls(), "stop bridged.service") == 1);
    }
    Env e;
    CHECK(e.run("install.sh", "--persistent") == 0);
    std::ofstream(e.root + "/ni/bridge/logs/bridged-20261217.log") << "a line\n";
    CHECK(e.run("uninstall.sh") == 0);
    CHECK(!exists(e.etcUnit()) && !exists(e.runUnit()));
    CHECK(!exists(e.root + "/ni/bridge/bin/bridged"));
    CHECK(exists(e.root + "/ni/bridge/config.json") && exists(e.root + "/ni/bridge/logs/bridged-20261217.log"));
    const std::string calls = e.systemctlCalls();
    CHECK(count(calls, "disable --now bridged.service") == 1 && count(calls, "while read-only") == 0);
    CHECK(!e.rootWritable() && count(e.mounts(), "remount,rw") == 2 && count(e.mounts(), "remount,ro") == 2);
    CHECK(e.run("uninstall.sh") == 0);   // again: nothing left to do, still fine, nothing remounted
    CHECK(count(e.mounts(), "remount,rw") == 2);
    CHECK(e.run("uninstall.sh", "--purge") == 0);
    CHECK(!exists(e.root + "/ni/bridge"));
    CHECK(e.run("uninstall.sh", "--bogus") != 0);

    // The remount fails: the unit in /etc stays, uninstall says so and fails.
    Env f;
    CHECK(f.run("install.sh", "--persistent") == 0);
    f.fail("rw-fails");
    CHECK(f.run("uninstall.sh") != 0);
    CHECK(exists(f.etcUnit()) && !f.rootWritable());
}

int main() {
    scriptsArePosix();
    installIsIdempotent();
    persistentInstallRemountsAndGoesBackReadOnly();
    persistentRefusesWhenRemountFails();
    persistentAlwaysRemountsReadOnly();
    installWithoutBinaryChangesNothing();
    uninstallKeepsConfigUnlessPurge();
    printf("install_test: %d failed\n", checkFailures);
    return checkExit();
}
