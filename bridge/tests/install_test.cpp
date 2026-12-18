// install.sh and uninstall.sh (ruling 28), run with /bin/sh into a temporary DESTROOT with a stub systemctl that
// records its calls. Never touches /ni or /etc/systemd.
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
    std::string root, calls, stub, binary, out;
    Env() {
        root = dir.file("root");
        calls = dir.file("systemctl-calls");
        stub = dir.file("systemctl");
        binary = dir.file("bridged");
        out = dir.file("out");
        mkdir(root.c_str(), 0755);
        std::ofstream(stub) << "#!/bin/sh\necho \"$*\" >> " << calls << "\nexit 0\n";
        chmod(stub.c_str(), 0755);
        std::ofstream(binary) << "#!/bin/sh\necho bridged 0.0.0-test\n";
        chmod(binary.c_str(), 0755);
    }
    int run(const std::string& script, const std::string& args = "") {
        const std::string cmd = "DESTROOT=" + root + " SYSTEMCTL=" + stub + " BRIDGED=" + binary + " /bin/sh " +
                                kDaemon + "/" + script + " " + args + " > " + out + " 2>&1";
        const int rc = system(cmd.c_str());
        printf("%s %s: exit %d\n%s", script.c_str(), args.c_str(), WIFEXITED(rc) ? WEXITSTATUS(rc) : -1,
               readFile(out).c_str());
        return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
    }
    std::map<std::string, std::string> tree() {
        std::map<std::string, std::string> t;
        snapshot(root, "", t);
        return t;
    }
};

} // namespace

// Both scripts parse as POSIX sh (and as busybox ash where busybox exists), and use none of bash's extensions.
static void scriptsArePosix() {
    for (const char* s : {"install.sh", "uninstall.sh"}) {
        const std::string path = kDaemon + "/" + s;
        CHECK(system(("/bin/sh -n " + path).c_str()) == 0);
        if (system("command -v busybox > /dev/null 2>&1") == 0) CHECK(system(("busybox sh -n " + path).c_str()) == 0);
        const std::string text = readFile(path);
        CHECK(text.rfind("#!/bin/sh\n", 0) == 0);
        for (const char* bashism : {"[[", "<<<", "function ", "${!", "$'", "source ", "pushd", "declare ", "<(",
                                    "timeout ", "curl ", "nice ", "==", "&>"})
            if (count(text, bashism)) { printf("scriptsArePosix: %s uses \"%s\"\n", s, bashism); CHECK(false); }
    }
}

// Run twice: the same tree, the unit written once, config.json kept as the user left it.
static void installIsIdempotent() {
    Env e;
    CHECK(e.run("install.sh") == 0);
    const std::string unit = e.root + "/etc/systemd/system/bridged.service";
    const std::string text = readFile(unit);
    CHECK(count(text, "Restart=always") == 1 && count(text, "After=sound.target") == 1);
    CHECK(count(text, "StartLimitIntervalSec=0") == 1 && text.find("StartLimitIntervalSec=0") < text.find("[Service]"));
    CHECK(count(text, "WantedBy=multi-user.target") == 1 && count(text, "ExecStart=/ni/bridge/bin/bridged") == 1);
    CHECK(readFile(e.root + "/ni/bridge/bin/bridged") == readFile(e.binary));
    struct stat st{};
    CHECK(stat((e.root + "/ni/bridge/bin/bridged").c_str(), &st) == 0 && (st.st_mode & 0111) != 0);
    CHECK(exists(e.root + "/ni/bridge/logs"));
    CHECK(count(readFile(e.root + "/ni/bridge/config.json"), "\"devices\"") == 1);

    // The user edits the config; a second install (after an NI update) changes nothing.
    std::ofstream(e.root + "/ni/bridge/config.json") << "{ \"devices\": [ { \"match\": \"Syntakt\" } ] }\n";
    const auto before = e.tree();
    CHECK(e.run("install.sh") == 0);
    const auto after = e.tree();
    CHECK(before == after);
    if (before != after)
        for (const auto& [k, v] : after)
            if (!before.count(k) || before.at(k) != v) printf("installIsIdempotent: changed %s\n", k.c_str());
    int units = 0;
    for (const auto& [k, v] : after) if (k.find("bridged.service") != std::string::npos) ++units;
    CHECK(units == 1);
    const std::string calls = readFile(e.calls);
    printf("installIsIdempotent: systemctl calls:\n%s", calls.c_str());
    CHECK(count(calls, "daemon-reload") == 2 && count(calls, "enable bridged.service") == 2);
    CHECK(count(calls, "restart bridged.service") == 2 && count(calls, "is-active") == 2);
}

// A missing binary is an error before anything is touched.
static void installWithoutBinaryChangesNothing() {
    Env e;
    remove(e.binary.c_str());
    CHECK(e.run("install.sh") != 0);
    CHECK(e.tree().empty());
    CHECK(!exists(e.calls));
}

// uninstall.sh: stops, disables, removes the unit and the program; keeps config.json and the logs unless --purge.
static void uninstallKeepsConfigUnlessPurge() {
    Env e;
    CHECK(e.run("install.sh") == 0);
    std::ofstream(e.root + "/ni/bridge/logs/bridged-20261217.log") << "a line\n";
    CHECK(e.run("uninstall.sh") == 0);
    CHECK(!exists(e.root + "/etc/systemd/system/bridged.service"));
    CHECK(!exists(e.root + "/ni/bridge/bin/bridged"));
    CHECK(exists(e.root + "/ni/bridge/config.json") && exists(e.root + "/ni/bridge/logs/bridged-20261217.log"));
    const std::string calls = readFile(e.calls);
    CHECK(count(calls, "disable --now bridged.service") == 1);
    CHECK(e.run("uninstall.sh") == 0);   // again: nothing left to do, still fine
    CHECK(e.run("uninstall.sh", "--purge") == 0);
    CHECK(!exists(e.root + "/ni/bridge"));
    CHECK(e.run("uninstall.sh", "--bogus") != 0);
}

int main() {
    scriptsArePosix();
    installIsIdempotent();
    installWithoutBinaryChangesNothing();
    uninstallKeepsConfigUnlessPurge();
    printf("install_test: %d failed\n", checkFailures);
    return checkExit();
}
