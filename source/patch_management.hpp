#pragma once
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
#include <set>
#include <algorithm>
#include <cctype>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

namespace PatchManagement {
enum class Files { Untracked, Complete, Partial, Missing, Unknown };
enum class Storage { Unknown, SD, NAND, GameCard, Absent };

inline bool validTitleId(const std::string& id) {
    return id.size() == 16 && id.find_first_not_of("0123456789ABCDEFabcdef") == std::string::npos;
}
inline std::string folded(std::string path) {
    std::transform(path.begin(), path.end(), path.begin(), [](unsigned char c){return std::tolower(c);});
    return path;
}
inline std::string upperId(std::string id) {
    std::transform(id.begin(), id.end(), id.begin(), [](unsigned char c){return std::toupper(c);});
    return id;
}
// One empty marker per title avoids rewriting a whole list when hiding one game.
inline std::set<std::string> loadHidden(const std::string& dirPath) {
    std::set<std::string> hidden;
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return hidden;
    while (auto* entry = readdir(dir)) {
        std::string id = entry->d_name;
        struct stat st;
        if (validTitleId(id) && stat((dirPath + "/" + id).c_str(), &st) == 0 && S_ISREG(st.st_mode))
            hidden.insert(upperId(id));
    }
    closedir(dir);
    return hidden;
}
inline bool setHidden(const std::string& dirPath, const std::string& id, bool hide) {
    if (!validTitleId(id)) return false;
    const auto path = dirPath + "/" + upperId(id);
    if (!hide) return std::remove(path.c_str()) == 0 || errno == ENOENT;
    FILE* file = fopen(path.c_str(), "w");
    return file && fclose(file) == 0;
}
inline bool safeRelative(const std::string& rel) {
    if (rel.empty() || rel.find('\0') != std::string::npos || rel.find_first_of("\\:\r\n") != std::string::npos) return false;
    for (size_t start = 0; ; ) {
        size_t end = rel.find('/', start);
        auto part = rel.substr(start, end == std::string::npos ? end : end-start);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == std::string::npos) return true;
        start = end+1;
    }
}
inline std::string manifestPath(const std::string& root, const std::string& id) {
    return root + "/contents/" + id + "/YamaNX_manifest.txt";
}
inline bool validPath(const std::string& root, const std::string& id, const std::string& path) {
    if (!validTitleId(id)) return false;
    const auto local = root + "/contents/" + id + "/";
    const auto shared = root + "/exefs_patches/";
    const auto lowerPath = folded(path);
    if (lowerPath.compare(0, local.size(), folded(local)) == 0)
        return lowerPath != folded(manifestPath(root,id)) && safeRelative(path.substr(local.size()));
    if (lowerPath.compare(0, shared.size(), folded(shared)) == 0) {
        const auto rel = path.substr(shared.size());
        return safeRelative(rel) && rel.find('/') != std::string::npos;
    }
    return false;
}
inline bool loadManifest(const std::string& root, const std::string& id, std::vector<std::string>& paths) {
    std::ifstream in(manifestPath(root,id));
    if (!in) return false;
    std::string line;
    while (std::getline(in,line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (!validPath(root,id,line)) return false;
        paths.push_back(line);
    }
    return in.eof() && !in.bad();
}
inline Files inspect(const std::string& root, const std::string& id) {
    if (!validTitleId(id)) return Files::Untracked;
    struct stat st;
    if (stat(manifestPath(root,id).c_str(), &st) != 0)
        return errno == ENOENT || errno == ENOTDIR ? Files::Untracked : Files::Unknown;
    if (!S_ISREG(st.st_mode)) return Files::Unknown;
    std::vector<std::string> paths;
    if (!loadManifest(root,id,paths)) return Files::Unknown;
    size_t present = 0;
    for (const auto& path : paths) {
        if (stat(path.c_str(), &st) == 0) {
            if (!S_ISREG(st.st_mode)) return Files::Unknown;
            ++present;
        } else if (errno != ENOENT && errno != ENOTDIR) return Files::Unknown;
    }
    if (!present) return Files::Missing;
    return present == paths.size() ? Files::Complete : Files::Partial;
}
// A shared ExeFS file may be listed in another YamaNX manifest. Do not delete it.
inline bool otherReferences(const std::string& root, const std::string& id,
                            std::set<std::string>& refs) {
    auto dirPath = root + "/contents";
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return false;
    bool ok = true;
    while (auto* entry = readdir(dir)) {
        std::string other = entry->d_name;
        if (folded(other) == folded(id) || !validTitleId(other)) continue;
        struct stat st;
        if (stat(manifestPath(root,other).c_str(), &st) != 0) {
            if (errno == ENOENT || errno == ENOTDIR) continue;
            ok = false; break;
        }
        std::vector<std::string> paths;
        if (!loadManifest(root,other,paths)) { ok = false; break; }
        for (const auto& path : paths)
            if (folded(path).compare(0, (root+"/exefs_patches/").size(), folded(root+"/exefs_patches/")) == 0) refs.insert(folded(path));
    }
    closedir(dir);
    return ok;
}
inline bool uninstall(const std::string& root, const std::string& id) {
    if (!validTitleId(id)) return false;
    std::vector<std::string> paths;
    if (!loadManifest(root,id,paths)) return false;
    const auto local = root + "/contents/" + id;
    const auto shared = root + "/exefs_patches";
    std::set<std::string> refs;
    bool hasShared = false;
    for (const auto& path : paths) {
        struct stat st;
        if (stat(path.c_str(), &st) == 0) {
            if (!S_ISREG(st.st_mode)) return false;
        } else if (errno != ENOENT && errno != ENOTDIR) return false;
        if (folded(path).compare(0,shared.size()+1,folded(shared+"/")) == 0) hasShared = true;
    }
    if (hasShared && !otherReferences(root,id,refs)) return false;
    std::set<std::string> dirs;
    for (const auto& path : paths) {
        if (refs.count(folded(path))) continue;
        if (std::remove(path.c_str()) != 0 && errno != ENOENT && errno != ENOTDIR)
            return false;
        for (auto pos = path.rfind('/'); pos != std::string::npos; pos = path.rfind('/',pos-1)) {
            auto parent = path.substr(0,pos);
            if (folded(parent) == folded(local) || folded(parent) == folded(shared) || pos == 0) break;
            dirs.insert(parent);
        }
    }
    if (std::remove(manifestPath(root,id).c_str()) != 0) return false;
    std::vector<std::string> sorted(dirs.begin(),dirs.end());
    std::sort(sorted.begin(),sorted.end(),[](const std::string& a,const std::string& b){return a.size()>b.size();});
    for (const auto& dir : sorted) rmdir(dir.c_str()); // only empty directories
    rmdir(local.c_str());
    return true;
}
inline bool visible(bool tracked, bool game, bool hidden, bool showHidden) {
    return tracked || (game && (!hidden || showHidden));
}
inline int priority(bool tracked, Files files, Storage storage) {
    if (!tracked) return 1;
    if (files != Files::Complete || storage == Storage::Absent) return 0;
    if (storage != Storage::SD) return 0;
    return 2;
}
inline const char* label(Files files, Storage storage) {
    if (files == Files::Missing) return "Yama SD'de Yok";
    if (files == Files::Partial) return "Yama Eksik";
    if (files == Files::Unknown) return "Yama Belirsiz";
    switch (storage) {
        case Storage::Absent: return "Oyun Yok";
        case Storage::NAND: return "Oyun NAND'da";
        case Storage::GameCard: return "Oyun Kartuşta";
        case Storage::Unknown: return "Konum Belirsiz";
        default: return "Yüklü";
    }
}
} // namespace PatchManagement
