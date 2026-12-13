#include "../../emu/common/src/memfs_case.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

static void add(const std::string &path) {
    FILE *out = std::fopen(path.c_str(), "wb");
    assert(out);
    assert(std::fclose(out) == 0);
}

static void check(std::string name, int result, const std::string &expected = "") {
    const auto original = name;
    assert(lookup_memfs_ascii("/data/", name.data(), name.size()) == result);
    assert(name == (result == 1 ? expected : original));
}

int main() {
    assert(::mkdir("/data", 0777) == 0);
    check("", -1);
    check(".", 1, ".");
    check("..", 1, "..");
    add("/data/AllCaps.ROM");
    add("/data/allcaps.ROM");
    add("/data/another.pic");
    check("allcaps.rom", 1, "AllCaps.ROM");
    check("allcaps", 0);
    check("pic", 0);
    check("Allcaps.Rom/Another.pic", -1);
    check("anOTHER.PIc", 1, "another.pic");
    check("missing.app", 0);
    check("app", 0);
    assert(::remove("/data/AllCaps.ROM") == 0);
    check("AllCaps.ROM", 1, "allcaps.ROM");
    add("/data/missing.APP");
    check("missing.app", 1, "missing.APP");
    assert(::rename("/data/missing.APP", "/data/MissING.app") == 0);
    check("Missing.App", 1, "MissING.app");
    add("/data/! #[]+-' ~.a");
    check("! #[]+-' ~.A", 1, "! #[]+-' ~.a");
    const std::string a(255, 'A');
    add("/data/" + a);
    check(std::string(255, 'a'), 1, a);
    check(std::string(256, 'b'), -1);
    check(std::string("hidden\0text", 11), -1);
    check("München", -1);
    add("/data/München");
    add("/data/Upper.end");
    check("another.pic", 1, "another.pic");
    check("upper.end", -1);
    check("unseen", -1);
    assert(::remove("/data/München") == 0);
    check("upper.end", 1, "Upper.end");
    assert(::mkdir("/data/München", 0777) == 0);
    add("/data/München/Document");
    std::string folded("document");
    assert(lookup_memfs_ascii("/data/München", folded.data(), folded.size()) == 1);
    assert(folded == "Document");
    assert(::remove("/data/München/Document") == 0);
    assert(::rmdir("/data/München") == 0);
    assert(::mkdir("/data/Ini", 0777) == 0);
    check("ini", 1, "Ini");
    add("/data/line\nend");
    check("absent", -1);
    std::string key("missing");
    assert(lookup_memfs_ascii("/unknown", key.data(), key.size()) == -1);
    assert(lookup_memfs_ascii("/data\\Ini", key.data(), key.size()) == -1);
    assert(lookup_memfs_ascii("/data/another.pic", key.data(), key.size()) == -1);
    std::puts("MEMFS name lookup passed");
}
