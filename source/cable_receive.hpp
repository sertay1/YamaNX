#pragma once
// Kabloyla gelen yamayı alır: önce kendi klasörüne yazar, tamamı sağlam gelince kurdurur.
// Oyun klasörlerine yalnızca kurulum adımı (patch_install.hpp) dokunur; kopma, iptal ya da hatada
// gelen parçalar silinir ve önceki yama olduğu gibi kalır.
// Switch'e özgü hiçbir şey içermez; bilgisayarda da derlenip denenebilir.

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "cable_protocol.hpp"
#include "safe_install.hpp"

namespace Cable {

class Receiver {
public:
    struct Hooks {
        std::function<uint64_t()> freeBytes;   // 0: bilinmiyor
        std::function<bool(const std::string& titleId, const std::vector<std::string>& parts, std::string& error)> install;
    };
    struct View {
        State state = ST_WAITING;
        Reason reason = R_NONE;
        std::string titleId, name, error;
        uint64_t received = 0, total = 0;
        double speed = 0;          // bayt/sn
        int percent = 0;           // Bulunulan adımın yüzdesi
        uint32_t completed = 0;    // Ekran açıldığından beri kurulan yama sayısı
    };

    uint64_t partLimit = 2000000000ULL;   // FAT32 tek dosyada 4 GB'ı geçemez

    Receiver(const std::string& directory, const Hooks& h) : dir(directory), hooks(h) {}
    ~Receiver() { closeFile(); }

    Sink sink() {
        Sink s;
        s.begin = [this](const std::string& meta) { return (uint32_t)begin(meta); };
        s.block = [this](const uint8_t* d, size_t n) { return (uint32_t)block(d, n); };
        s.finish = [this](uint32_t) { return (uint32_t)finish(); };
        s.cancel = [this]() { drop(ST_WAITING, R_NONE, ""); };       // Gönderen vazgeçti ya da kablo çıktı
        s.cancelInstall = [this]() { cancelFlag = true; };
        s.status = [this](uint32_t out[3]) {
            std::lock_guard<std::mutex> l(mx);
            out[0] = v.state; out[1] = (uint32_t)v.percent; out[2] = v.reason;
        };
        return s;
    }

    View view() { std::lock_guard<std::mutex> l(mx); return v; }
    bool busy() { std::lock_guard<std::mutex> l(mx); return v.state == ST_RECEIVING || v.state == ST_INSTALLING; }
    void cancel() { cancelFlag = true; }             // Switch'teki kullanıcı vazgeçti
    bool cancelled() const { return cancelFlag; }
    void setInstallPercent(int p) { std::lock_guard<std::mutex> l(mx); if (v.state == ST_INSTALLING) v.percent = p; }

    // Ekran açılırken: önceki oturumun kalıntılarını temizler
    void reset() {
        clean();
        std::lock_guard<std::mutex> l(mx);
        v = View();
        pending = false;
        cancelFlag = false;
    }
    void clean() { closeFile(); parts.clear(); SafeInstall::removeTree(dir); }

    // Kurulumu yapan iş parçacığı. Alma işinden ayrıdır ki gönderen taraf bu sırada durumu sorabilsin
    void installLoop(const std::atomic<bool>& stop) {
        while (!stop) {
            if (pending.exchange(false)) runInstall();
            else std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (pending.exchange(false)) drop(ST_WAITING, R_NONE, "");
    }

private:
    std::string dir;
    Hooks hooks;
    std::mutex mx;
    View v;
    std::atomic<bool> cancelFlag{false}, pending{false};
    std::vector<std::string> parts;
    FILE* fp = nullptr;
    uint64_t partSize = 0;
    std::chrono::steady_clock::time_point started;

    static std::string value(const std::string& meta, const std::string& key) {
        size_t at = 0;
        while (at < meta.size()) {
            size_t end = meta.find('\n', at);
            if (end == std::string::npos) end = meta.size();
            if (meta.compare(at, key.size() + 1, key + "=") == 0) return meta.substr(at + key.size() + 1, end - at - key.size() - 1);
            at = end + 1;
        }
        return "";
    }

    // Ad yalnızca ekranda gösterilir, dosya yolunda kullanılmaz
    static std::string cleanName(const std::string& s) {
        std::string o;
        for (unsigned char c : s) if (c >= 0x20 && c != 0x7F) o += (char)c;
        if (o.size() > 160) {
            size_t n = 160;
            while (n > 0 && ((unsigned char)o[n] & 0xC0) == 0x80) n--;
            o.resize(n);
        }
        return o;
    }

    Reason begin(const std::string& meta) {
        { std::lock_guard<std::mutex> l(mx); if (v.state == ST_RECEIVING || v.state == ST_INSTALLING) return R_BUSY; }
        std::string tid = value(meta, "title_id"), size = value(meta, "size");
        bool ok = tid.size() == 16 && !size.empty() && size.size() <= 12;
        for (char& c : tid) { ok = ok && isxdigit((unsigned char)c); c = (char)toupper((unsigned char)c); }
        for (char c : size) ok = ok && isdigit((unsigned char)c);
        uint64_t total = ok ? strtoull(size.c_str(), nullptr, 10) : 0;
        if (total == 0) return R_BAD_INFO;
        clean();
        // Zip ile açılmış dosyalar bir süre birlikte durur
        uint64_t freeB = hooks.freeBytes ? hooks.freeBytes() : 0;
        if (freeB > 0 && freeB < total * 2 + 16ULL * 1048576ULL) return R_NO_SPACE;
        SafeInstall::makeDirs(dir);
        if (!openPart()) { clean(); return R_WRITE; }
        started = std::chrono::steady_clock::now();
        cancelFlag = false;
        std::lock_guard<std::mutex> l(mx);
        uint32_t completed = v.completed;
        v = View();
        v.completed = completed;
        v.state = ST_RECEIVING;
        v.titleId = tid;
        v.name = cleanName(value(meta, "name"));
        if (v.name.empty()) v.name = tid;
        v.total = total;
        return R_NONE;
    }

    Reason block(const uint8_t* d, size_t n) {
        if (cancelFlag) return failed(R_CANCELLED);
        uint64_t received;
        { std::lock_guard<std::mutex> l(mx); received = v.received + n; if (received > v.total) n = 0; }
        if (n == 0) return failed(R_INCOMPLETE);
        while (n > 0) {
            if (partSize == partLimit && (!closeFile() || !openPart())) return failed(R_WRITE);
            size_t k = (size_t)std::min<uint64_t>(n, partLimit - partSize);
            if (fwrite(d, 1, k, fp) != k) return failed(R_WRITE);
            d += k; n -= k; partSize += k;
        }
        double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::lock_guard<std::mutex> l(mx);
        v.received = received;
        v.percent = (int)(received * 100 / v.total);
        if (sec > 0.3) v.speed = (double)received / sec;
        return R_NONE;
    }

    Reason finish() {
        if (cancelFlag) return failed(R_CANCELLED);
        if (!closeFile()) return failed(R_WRITE);
        bool complete;
        {
            std::lock_guard<std::mutex> l(mx);
            complete = v.received == v.total;
            if (complete) { v.state = ST_INSTALLING; v.percent = 0; v.speed = 0; }
        }
        if (!complete) return failed(R_INCOMPLETE);
        pending = true;
        return R_NONE;
    }

    void runInstall() {
        std::string error;
        std::string tid = view().titleId;
        bool ok = !cancelFlag && hooks.install(tid, parts, error);
        if (!ok) { failed(cancelFlag ? R_CANCELLED : R_INSTALL, error); return; }
        clean();
        std::lock_guard<std::mutex> l(mx);
        v.state = ST_DONE;
        v.percent = 100;
        v.completed++;
    }

    Reason failed(Reason r, const std::string& error = "") { drop(ST_FAILED, r, error); return r; }

    void drop(State state, Reason r, const std::string& error) {
        clean();
        std::lock_guard<std::mutex> l(mx);
        v.state = state;
        v.reason = r;
        v.error = error;
        v.percent = 0;
        v.received = 0;
        v.speed = 0;
    }

    bool openPart() {
        char n[24];
        snprintf(n, sizeof(n), "/parca%04u.bin", (unsigned)parts.size());
        fp = fopen((dir + n).c_str(), "wb");
        if (!fp) return false;
        setvbuf(fp, nullptr, _IONBF, 0);   // Bloklar zaten büyük
        parts.push_back(dir + n);
        partSize = 0;
        return true;
    }
    bool closeFile() {
        if (!fp) return true;
        bool ok = fclose(fp) == 0;
        fp = nullptr;
        return ok;
    }
};

} // namespace Cable
