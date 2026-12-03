#include "../source/patch_management.hpp"
#include <cassert>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;
using namespace PatchManagement;
const std::string a = "0100000000001000", b = "0100000000002000";
void write(const std::string& path, const std::string& contents = "data") {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path) << contents;
}
int main() {
    const auto temp = fs::temp_directory_path() / ("yamanx-patch-test-" + std::to_string(getpid()));
    fs::create_directories(temp);
    const auto root = temp.string() + "/atmosphere";
    const auto local = root + "/contents/" + a;
    const auto f1 = local + "/romfs/a.txt";
    const auto f2 = local + "/romfs/b.txt";
    const auto unrelated = local + "/cheats/other.txt";
    const auto exefs = root + "/exefs_patches/shared/a.ips";
    const auto manifest = manifestPath(root,a);
    assert(validTitleId(a) && !validTitleId("../bad"));
    assert(validPath(root,a,f1) && validPath(root,a,exefs));
    assert(!validPath(root,a,manifest));
    assert(!validPath(root,a,local + "/yamanx_MANIFEST.txt"));
    assert(!validPath(root,a,f1 + std::string("\0suffix",7)));
    assert(!validPath(root,a,local + "/../" + b + "/x"));
    assert(!validPath(root,a,root + "/contents/" + b + "/x"));
    assert(!validPath(root,a,local + "/romfs//x"));
    assert(!validPath(root,a,local + "/romfs/./x"));
    assert(!validPath(root,a,local + "/romfs\\x"));
    assert(!validPath(root,a,root + "/exefs_patches/../x"));
    assert(inspect(root,a) == Files::Untracked);
    write(manifest, f1 + "\r\n" + f2 + "\n" + exefs + "\n");
    assert(inspect(root,a) == Files::Missing);
    write(f1);
    assert(inspect(root,a) == Files::Partial);
    write(f2);
    write(exefs);
    write(unrelated);
    assert(inspect(root,a) == Files::Complete);
    // Shared ExeFS entry stays until its last registered owner is removed.
    write(manifestPath(root,b), exefs + "\n");
    assert(uninstall(root,a));
    assert(!fs::exists(f1) && !fs::exists(f2) && !fs::exists(manifest));
    assert(fs::exists(exefs) && fs::exists(unrelated));
    assert(uninstall(root,b) && !fs::exists(exefs));
    assert(fs::exists(root + "/contents") && fs::exists(root + "/exefs_patches"));
    // Missing paths and empty manifests remain removable.
    write(manifest, f1 + "\n");
    assert(inspect(root,a) == Files::Missing && uninstall(root,a));
    write(manifest,"");
    assert(inspect(root,a) == Files::Missing && uninstall(root,a));
    // Reject malformed manifest before deleting even its first valid file.
    write(f1);
    write(manifest,f1 + "\n" + local + "/../" + b + "/x\n");
    assert(inspect(root,a) == Files::Unknown && !uninstall(root,a));
    assert(fs::exists(f1) && fs::exists(manifest));
    // Directories are not accepted as files.
    fs::create_directories(f2);
    write(manifest,f1 + "\n" + f2 + "\n");
    assert(inspect(root,a) == Files::Unknown && !uninstall(root,a));
    assert(fs::exists(f1));
    // Persistence survives a fresh load; missing and invalid entries are safe.
    const auto hiddenDir = temp.string() + "/hidden";
    fs::create_directories(hiddenDir);
    assert(loadHidden(hiddenDir).empty());
    assert(!setHidden(hiddenDir, "../escape", true));
    assert(setHidden(hiddenDir,a,true) && setHidden(hiddenDir,b,true));
    assert(loadHidden(hiddenDir) == (std::set<std::string>{a,b}));
    assert(setHidden(hiddenDir,a,false) && setHidden(hiddenDir,a,false));
    assert(loadHidden(hiddenDir) == (std::set<std::string>{b}));
    // Delisting affects only unpatched games and is reversible.
    for (bool hidden : {false,true}) {
        for (bool show : {false,true}) {
            assert(visible(true,false,hidden,show));
            assert(visible(true,true,hidden,show));
            assert(!visible(false,false,hidden,show));
            assert(visible(false,true,hidden,show) == (!hidden || show));
        }
    }
    assert(priority(true,Files::Missing,Storage::SD) < priority(true,Files::Complete,Storage::SD));
    assert(priority(true,Files::Complete,Storage::Absent) < priority(true,Files::Complete,Storage::SD));
    assert(std::string(label(Files::Complete,Storage::SD)) == "Yüklü");
    assert(std::string(label(Files::Complete,Storage::NAND)) == "Oyun NAND'da");
    assert(std::string(label(Files::Complete,Storage::GameCard)) == "Oyun Kartuşta");
    assert(std::string(label(Files::Complete,Storage::Absent)) == "Oyun Yok");
    assert(std::string(label(Files::Complete,Storage::Unknown)) == "Konum Belirsiz");
    assert(std::string(label(Files::Missing,Storage::SD)) == "Yama SD'de Yok");
    assert(std::string(label(Files::Partial,Storage::SD)) == "Yama Eksik");
    assert(std::string(label(Files::Unknown,Storage::SD)) == "Yama Belirsiz");
    fs::remove_all(temp);
    std::cout << "PASS: manifest validation, file states, cleanup, shared files, delisting, storage labels\n";
}
