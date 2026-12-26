#pragma once
// YamaNX güvenli kurulum.
// Dosyalar önce çalışma klasörüne yazılır. Hepsi sağlamsa yalnızca ad değiştirilerek yerine taşınır.
// Yer değiştirme sırasında hata olursa ya da konsol kapanırsa eski dosyalar geri konur.
// Switch'e özgü hiçbir şey içermez; bilgisayarda da derlenip denenebilir.

#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

class SafeInstall {
public:
    // root: silme işleminin asla çıkmayacağı üst klasörler ("sdmc:/atmosphere/contents" gibi)
    SafeInstall(const std::string& workDir, const std::vector<std::string>& protectedDirs)
        : work(workDir), keep(protectedDirs) {}

    // Yarım kalmış bir yer değiştirme varsa geri alır, geçici dosyaları temizler.
    // false: geri alma tamamlanamadı (dosyalar silinmeden bırakılır)
    bool recover() {
        std::vector<Item> list;
        if (readJournal(list) && !rollback(list)) return false;
        remove(journalPath().c_str());
        removeTree(work);
        return true;
    }

    // Çalışma klasörünü hazırlar
    bool begin() {
        if (!recover()) return false;
        items.clear();
        index.clear();
        makeDirs(work);
        return true;
    }

    // finalPath'e kurulacak dosyanın geçici yolunu verir. Aynı dosya ikinci kez gelirse aynı yolu verir
    std::string stage(const std::string& finalPath) {
        std::string key = lower(finalPath);
        auto it = index.find(key);
        if (it != index.end()) return items[it->second].stage;
        size_t n = items.size();
        char a[32], b[32];
        snprintf(a, sizeof(a), "/%04u", (unsigned)(n / 256));
        snprintf(b, sizeof(b), "/%03u", (unsigned)(n % 256));
        Item i;
        i.final = finalPath;
        i.stage = work + "/yeni" + a + b;
        i.backup = work + "/eski" + a + b;
        if (n % 256 == 0) makeDirs(work + "/yeni" + a);
        index[key] = n;
        items.push_back(i);
        return i.stage;
    }

    size_t count() const { return items.size(); }

    std::vector<std::string> finalPaths() const {
        std::vector<std::string> v;
        for (const auto& i : items) v.push_back(i.final);
        return v;
    }

    // Geçici dosyaları yerine taşır. false: hiçbir şey değişmedi (eski dosyalar geri kondu)
    bool commit() {
        for (auto& i : items) i.existed = isFile(i.final);
        if (!writeJournal(items)) { discard(); return false; }

        std::set<std::string> made;
        bool ok = true;
        for (size_t n = 0; n < items.size() && ok; n++) {
            Item& i = items[n];
            std::string dir = parent(i.final);
            if (made.insert(dir).second) makeDirs(dir);
            if (i.existed) {
                std::string bdir = parent(i.backup);
                if (made.insert(bdir).second) makeDirs(bdir);
                ok = rename(i.final.c_str(), i.backup.c_str()) == 0;
            }
            if (ok) ok = rename(i.stage.c_str(), i.final.c_str()) == 0;
        }
        if (!ok) {
            if (rollback(items)) { remove(journalPath().c_str()); removeTree(work); }
            return false;
        }
        remove(journalPath().c_str());   // Buradan sonrası kesinleşti
        removeTree(work);
        return true;
    }

    // Kurulumdan vazgeç: oyun klasörlerine hiç dokunulmamıştır
    void discard() { recover(); items.clear(); index.clear(); }

    static void makeDirs(const std::string& path) {
        for (size_t p = path.find('/'); p != std::string::npos; p = path.find('/', p + 1))
            if (p > 0) makeOne(path.substr(0, p));
        makeOne(path);
    }

    static void removeTree(const std::string& path) {
        std::vector<std::pair<std::string, bool>> list;
        DIR* d = opendir(path.c_str());
        if (!d) return;
        while (struct dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n == "." || n == "..") continue;
            struct stat st;
            std::string f = path + "/" + n;
            list.push_back({ f, stat(f.c_str(), &st) == 0 && S_ISDIR(st.st_mode) });
        }
        closedir(d);
        for (const auto& i : list) {
            if (i.second) removeTree(i.first);
            else remove(i.first.c_str());
        }
        rmdir(path.c_str());
    }

private:
    struct Item { std::string stage, backup, final; bool existed = false; };

    std::string work;
    std::vector<std::string> keep;
    std::vector<Item> items;
    std::map<std::string, size_t> index;

    std::string journalPath() const { return work + "/islem.txt"; }

    static std::string lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)(c < 128 ? tolower(c) : c); });
        return s;
    }
    static std::string parent(const std::string& p) { size_t s = p.find_last_of('/'); return s == std::string::npos ? "" : p.substr(0, s); }
    static bool isFile(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 && !S_ISDIR(st.st_mode); }

    static void makeOne(const std::string& p) {
        if (p.empty() || p.back() == ':') return;
#ifdef _WIN32
        ::mkdir(p.c_str());
#else
        ::mkdir(p.c_str(), 0777);
#endif
    }

    bool writeJournal(const std::vector<Item>& list) {
        makeDirs(work);
        std::string tmp = journalPath() + ".tmp";
        FILE* f = fopen(tmp.c_str(), "wb");
        if (!f) return false;
        bool ok = fprintf(f, "YNXKUR1\n") > 0;
        for (const auto& i : list)
            ok = ok && fprintf(f, "%d\t%s\t%s\t%s\n", i.existed ? 1 : 0, i.stage.c_str(), i.backup.c_str(), i.final.c_str()) > 0;
        ok = ok && fprintf(f, "SON\n") > 0;
        ok = (fclose(f) == 0) && ok;
        return ok && rename(tmp.c_str(), journalPath().c_str()) == 0;
    }

    bool readJournal(std::vector<Item>& list) const {
        FILE* f = fopen(journalPath().c_str(), "rb");
        if (!f) return false;
        std::string all;
        char b[4096];
        size_t r;
        while ((r = fread(b, 1, sizeof(b), f)) > 0) all.append(b, r);
        fclose(f);
        if (all.compare(0, 8, "YNXKUR1\n") != 0) return false;
        bool complete = false;
        for (size_t p = 8; p < all.size();) {
            size_t e = all.find('\n', p);
            if (e == std::string::npos) break;
            std::string l = all.substr(p, e - p);
            p = e + 1;
            if (l == "SON") { complete = true; break; }
            size_t a = l.find('\t'), c = l.find('\t', a + 1), g = l.find('\t', c + 1);
            if (a == std::string::npos || c == std::string::npos || g == std::string::npos) continue;
            Item i;
            i.existed = l[0] == '1';
            i.stage = l.substr(a + 1, c - a - 1);
            i.backup = l.substr(c + 1, g - c - 1);
            i.final = l.substr(g + 1);
            list.push_back(i);
        }
        return complete;
    }

    // Kaçıncı adımda kalındığı diskten anlaşılır; tekrar çalıştırılması zararsızdır
    bool rollback(const std::vector<Item>& list) {
        bool ok = true;
        for (size_t n = list.size(); n-- > 0;) {
            const Item& i = list[n];
            bool placed = !isFile(i.stage) && isFile(i.final);   // Yeni dosya yerine taşınmış
            if (isFile(i.backup)) {
                if (placed) remove(i.final.c_str());
                if (rename(i.backup.c_str(), i.final.c_str()) != 0) ok = false;
            } else if (!i.existed && placed) {
                if (remove(i.final.c_str()) != 0) ok = false;
            }
        }
        std::vector<std::string> added;
        for (const auto& i : list) if (!i.existed) added.push_back(i.final);
        pruneEmptyDirs(added);
        return ok;
    }

    // Yalnızca boş kalan klasörleri siler; dolu klasörde rmdir zaten başarısız olur
    void pruneEmptyDirs(const std::vector<std::string>& files) {
        std::set<std::string> dirs;
        for (const auto& f : files) {
            for (std::string d = parent(f); !d.empty(); d = parent(d)) {
                bool stop = true;
                for (const auto& k : keep)
                    if (d.size() > k.size() + 1 && d.compare(0, k.size(), k) == 0 && d[k.size()] == '/') { stop = false; break; }
                if (stop) break;
                dirs.insert(d);
            }
        }
        std::vector<std::string> v(dirs.begin(), dirs.end());
        std::sort(v.begin(), v.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        for (const auto& d : v) rmdir(d.c_str());
    }
};
