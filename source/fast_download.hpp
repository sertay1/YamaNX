#pragma once
// YamaNX hızlı indirme.
// Dosyayı parçalara böler, birkaç bağlantıyla aynı anda indirir ve bağlantı koparsa kaldığı yerden sürdürür.
// archive.org tek bağlantıya düşük hız verdiği için gereklidir. Switch'e özgü hiçbir şey içermez;
// bilgisayarda da derlenip denenebilir.

#include <curl/curl.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace FastDownload {

static constexpr uint64_t MB = 1024ULL * 1024ULL;

struct Options {
    std::string url;
    std::string dir;                    // Yalnızca bu indirmeye ayrılmış klasör
    int connections = 4;
    uint64_t firstPart = 4 * MB;        // Bundan küçük dosyalar tek bağlantıyla iner
    uint64_t minPart = 4 * MB;
    uint64_t maxPart = 128 * MB;
    uint64_t streamPart = 2000000000ULL; // Parçalı indirme desteklenmezse FAT32 sınırı için bölme boyutu
    uint64_t resumeRewind = 1 * MB;     // Uygulama aniden kapandıysa son yazılanlara güvenme
    double noProgressTimeout = 60.0;    // Bu süre boyunca hiç veri gelmezse vazgeç
    double slowWindow = 8.0;            // Takılan bağlantıyı fark etme süresi
    double slowLimit = 64.0 * 1024.0;   // Bundan yavaş VE diğerlerinden çok geride kalan bağlantı yenilenir
    double backoffBase = 1.0;
    std::function<void(CURL*)> setup;   // TLS ayarları
    std::function<bool()> cancelled;
    std::function<void(uint64_t done, uint64_t total, double bytesPerSec, bool reconnecting)> progress;
};

enum class Status { Ok, Cancelled, DiskError, NetworkError, TlsError, HttpError };

struct Result {
    Status status = Status::NetworkError;
    long httpCode = 0;
    uint64_t total = 0;
    std::vector<std::string> parts;     // Sırayla birleştirildiğinde dosyanın tamamı
    int reconnects = 0;
};

static inline void makeDir(const std::string& p) {
#ifdef _WIN32
    ::mkdir(p.c_str());
#else
    ::mkdir(p.c_str(), 0777);
#endif
}

// Klasördeki indirme dosyalarını siler (alt klasörlere girmez)
static inline void clear(const std::string& dir) {
    std::vector<std::string> names;
    if (DIR* d = opendir(dir.c_str())) {
        while (struct dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n != "." && n != "..") names.push_back(n);
        }
        closedir(d);
    }
    for (const auto& n : names) remove((dir + "/" + n).c_str());
}

class Downloader {
public:
    explicit Downloader(const Options& o) : opt(o) {}
    ~Downloader() { closeAll(); }
    Downloader(const Downloader&) = delete;
    Downloader& operator=(const Downloader&) = delete;

    Result run() {
        makeDir(opt.dir);
        resumed = loadState();
        if (!resumed) resetPlan();

        multi = curl_multi_init();
        if (!multi) return finish(Status::NetworkError);
        limit = std::max(1, opt.connections);
        conns.clear();
        for (int i = 0; i < limit; i++) {
            conns.emplace_back(new Conn());
            conns.back()->owner = this;
            conns.back()->easy = curl_easy_init();
            if (!conns.back()->easy) return finish(Status::NetworkError);
        }

        startedAt = lastByteAt = lastTick = now();
        lastTickBytes = doneBytes();

        for (;;) {
            if (opt.cancelled && opt.cancelled()) return finish(Status::Cancelled);
            if (planned && allDone()) return finish(Status::Ok);

            startConnections();
            int running = 0;
            curl_multi_perform(multi, &running);
            Status fatal = Status::Ok;
            if (!drainMessages(fatal)) return finish(fatal);

            double t = now();
            if (t - lastByteAt > opt.noProgressTimeout)
                return finish(tlsFailures > 0 ? Status::TlsError : Status::NetworkError);
            replaceSlowConnections(t);
            tick(t);
            curl_multi_wait(multi, nullptr, 0, 50, nullptr);
            if (activeCount() == 0) usleep(20000);  // Bekleme sırasında işlemciyi boşa döndürme
        }
    }

    // Diskte duran, devam edilebilecek bayt sayısı (ağa bağlanmaz)
    uint64_t resumable() { return loadState() ? doneBytes() : 0; }

private:
    enum class Fail { None, Disk, RangeIgnored, Changed, Http };

    struct Part {
        uint64_t start = 0, len = 0, have = 0;
        bool active = false;
    };

    struct Conn {
        Downloader* owner = nullptr;
        CURL* easy = nullptr;
        FILE* fp = nullptr;
        std::vector<char> buf;
        int part = -1;
        uint64_t reqOffset = 0;
        bool checked = false;
        Fail fail = Fail::None;
        // Yanıt başlıkları
        bool hasRange = false;
        uint64_t rangeStart = 0, rangeTotal = 0, contentLength = 0;
        long retryAfter = 0;
        std::string lastModified;
        // Hız ölçümü
        double windowAt = 0;
        uint64_t windowBytes = 0;
    };

    Options opt;
    CURLM* multi = nullptr;
    std::vector<std::unique_ptr<Conn>> conns;
    std::vector<Part> parts;
    bool planned = false;      // Boyut biliniyor ve parçalar belirlendi
    bool single = false;       // Sunucu parçalı indirmeyi desteklemiyor
    bool resumed = false;
    uint64_t total = 0, partSize = 0;
    std::string lastModified;
    int limit = 1, restarts = 0, failStreak = 0, tlsFailures = 0, reconnects = 0;
    long lastHttp = 0;
    double startedAt = 0, lastByteAt = 0, nextStartAt = 0, lastTick = 0, speed = 0;
    uint64_t lastTickBytes = 0;

    static double now() {
        using namespace std::chrono;
        return duration<double>(steady_clock::now().time_since_epoch()).count();
    }

    std::string partPath(size_t i) const {
        char n[32];
        snprintf(n, sizeof(n), "/parca%04u.bin", (unsigned)i);
        return opt.dir + n;
    }
    std::string statePath() const { return opt.dir + "/durum.txt"; }

    uint64_t doneBytes() const { uint64_t s = 0; for (const auto& p : parts) s += p.have; return s; }
    bool allDone() const {
        if (parts.empty()) return false;
        for (const auto& p : parts) if (p.active || p.have != p.len) return false;
        return true;
    }
    int activeCount() const { int n = 0; for (const auto& c : conns) if (c->part >= 0) n++; return n; }

    // ── Plan ve kalıcı durum ────────────────────────────────────────────────
    void resetPlan() {
        clear(opt.dir);
        parts.assign(1, Part());
        planned = false;
        total = 0;
        lastModified.clear();
    }

    void buildPlan(uint64_t size) {
        total = size;
        partSize = std::min(opt.maxPart, std::max(opt.minPart, (total / 64 + MB - 1) / MB * MB));
        layoutParts();
        planned = true;
        saveState();
    }

    void layoutParts() {
        Part first = parts.empty() ? Part() : parts[0];
        first.start = 0;
        first.len = std::min(opt.firstPart, total);
        parts.assign(1, first);
        for (uint64_t at = first.len; at < total; at += partSize) {
            Part p;
            p.start = at;
            p.len = std::min(partSize, total - at);
            parts.push_back(p);
        }
    }

    void saveState() {
        if (single) return;
        FILE* f = fopen(statePath().c_str(), "wb");
        if (!f) return;
        fprintf(f, "YNXDL1\n%s\n%llu\n%llu\n%llu\n%s\n", opt.url.c_str(), (unsigned long long)total,
                (unsigned long long)opt.firstPart, (unsigned long long)partSize, lastModified.c_str());
        fclose(f);
    }

    static bool readLine(FILE* f, std::string& out) {
        out.clear();
        int c;
        while ((c = fgetc(f)) != EOF && c != '\n') if (c != '\r') out.push_back((char)c);
        return c != EOF || !out.empty();
    }

    bool loadState() {
        FILE* f = fopen(statePath().c_str(), "rb");
        if (!f) return false;
        std::string tag, url, sTotal, sFirst, sPart, lm;
        bool ok = readLine(f, tag) && readLine(f, url) && readLine(f, sTotal) && readLine(f, sFirst) && readLine(f, sPart);
        if (ok) readLine(f, lm);
        fclose(f);
        if (!ok || tag != "YNXDL1" || url != opt.url) return false;
        uint64_t t = strtoull(sTotal.c_str(), nullptr, 10), first = strtoull(sFirst.c_str(), nullptr, 10), ps = strtoull(sPart.c_str(), nullptr, 10);
        if (t == 0 || first != opt.firstPart || ps < MB || ps > 4000 * MB) return false;
        total = t; partSize = ps; lastModified = lm;
        parts.clear();
        layoutParts();
        for (size_t i = 0; i < parts.size(); i++) {
            struct stat st;
            uint64_t sz = (stat(partPath(i).c_str(), &st) == 0) ? (uint64_t)st.st_size : 0;
            if (sz > parts[i].len) sz = 0;
            if (sz < parts[i].len) sz = sz > opt.resumeRewind ? sz - opt.resumeRewind : 0;
            parts[i].have = sz;
        }
        planned = true;
        return true;
    }

    // ── Bağlantılar ─────────────────────────────────────────────────────────
    static size_t onHeader(char* b, size_t s, size_t n, void* u) {
        Conn* c = (Conn*)u;
        std::string h(b, s * n);
        while (!h.empty() && (h.back() == '\r' || h.back() == '\n')) h.pop_back();
        if (h.compare(0, 5, "HTTP/") == 0) {   // Yönlendirmede yeni yanıt başlar
            c->hasRange = false; c->rangeStart = c->rangeTotal = c->contentLength = 0;
            c->retryAfter = 0; c->lastModified.clear();
            return s * n;
        }
        size_t colon = h.find(':');
        if (colon == std::string::npos) return s * n;
        std::string k = h.substr(0, colon), v = h.substr(colon + 1);
        std::transform(k.begin(), k.end(), k.begin(), [](unsigned char x) { return (char)tolower(x); });
        v.erase(0, v.find_first_not_of(" \t") == std::string::npos ? v.size() : v.find_first_not_of(" \t"));
        if (k == "content-range") {
            unsigned long long a = 0, z = 0, t = 0;
            if (sscanf(v.c_str(), "bytes %llu-%llu/%llu", &a, &z, &t) == 3 && t > 0) {
                c->hasRange = true; c->rangeStart = a; c->rangeTotal = t;
            }
        } else if (k == "content-length") c->contentLength = strtoull(v.c_str(), nullptr, 10);
        else if (k == "retry-after") c->retryAfter = atol(v.c_str());
        else if (k == "last-modified") c->lastModified = v;
        return s * n;
    }

    // İlk veri gelmeden önce yanıtın beklediğimiz yanıt olduğunu doğrular
    bool checkResponse(Conn* c) {
        long code = 0;
        curl_easy_getinfo(c->easy, CURLINFO_RESPONSE_CODE, &code);
        lastHttp = code;
        if (code == 206) {
            if (!c->hasRange || c->rangeStart != c->reqOffset) { c->fail = Fail::RangeIgnored; return false; }
            if (!planned) {
                lastModified = c->lastModified;
                buildPlan(c->rangeTotal);
            } else if (c->rangeTotal != total ||
                       (resumed && !lastModified.empty() && !c->lastModified.empty() && c->lastModified != lastModified)) {
                c->fail = Fail::Changed;   // Dosya arşivde değişmiş; eski parçalarla karıştırma
                return false;
            }
            return true;
        }
        if (code == 200) {
            if (single) {
                if (c->contentLength > 0) total = c->contentLength;
                return true;
            }
            c->fail = Fail::RangeIgnored;
            return false;
        }
        c->fail = Fail::Http;
        return false;
    }

    static size_t onData(char* b, size_t s, size_t n, void* u) {
        Conn* c = (Conn*)u;
        Downloader* d = c->owner;
        size_t size = s * n;
        if (d->opt.cancelled && d->opt.cancelled()) return 0;
        if (!c->checked) {
            if (!d->checkResponse(c)) return 0;
            c->checked = true;
        }
        size_t left = size;
        const char* p = b;
        while (left > 0) {
            Part& part = d->parts[c->part];
            uint64_t room = (d->single ? d->opt.streamPart : part.len) - part.have;
            if (room == 0) {
                if (!d->single) return 0;      // Sunucu istenenden fazla gönderiyor; parça zaten tamam
                if (!d->nextStreamFile(c)) { c->fail = Fail::Disk; return 0; }
                continue;
            }
            size_t w = (size_t)std::min<uint64_t>(room, left);
            if (fwrite(p, 1, w, c->fp) != w) { c->fail = Fail::Disk; return 0; }
            part.have += w; c->windowBytes += w; p += w; left -= w;
        }
        d->lastByteAt = now();
        d->failStreak = 0;
        d->tlsFailures = 0;
        return size;
    }

    // Tek akışta FAT32'nin 4 GB sınırına takılmamak için yeni dosyaya geçer
    bool nextStreamFile(Conn* c) {
        FILE* old = c->fp;
        c->fp = nullptr;
        if (fclose(old) != 0) return false;
        parts[c->part].active = false;
        parts[c->part].len = parts[c->part].have;
        parts.push_back(Part());
        c->part = (int)parts.size() - 1;
        parts[c->part].active = true;
        return openPart(c);
    }

    bool openPart(Conn* c) {
        Part& p = parts[c->part];
        std::string path = partPath(c->part);
        c->fp = fopen(path.c_str(), p.have > 0 ? "r+b" : "wb");
        if (!c->fp) return false;
        if (c->buf.empty()) c->buf.resize(256 * 1024);
        setvbuf(c->fp, c->buf.data(), _IOFBF, c->buf.size());
        return p.have == 0 || fseek(c->fp, (long)p.have, SEEK_SET) == 0;
    }

    void startConnections() {
        if (now() < nextStartAt) return;
        int maxNow = (planned && !single) ? limit : 1;
        for (auto& cp : conns) {
            if (activeCount() >= maxNow) return;
            Conn* c = cp.get();
            if (c->part >= 0) continue;
            int pick = -1;
            for (size_t i = 0; i < parts.size(); i++)
                if (!parts[i].active && (!planned || parts[i].have < parts[i].len)) { pick = (int)i; break; }
            if (pick < 0) return;
            c->part = pick;
            c->fail = Fail::None;
            c->checked = false;
            c->windowAt = now();
            c->windowBytes = 0;
            Part& p = parts[pick];
            p.active = true;
            c->reqOffset = p.start + p.have;
            if (!openPart(c)) { c->fail = Fail::Disk; }

            curl_easy_reset(c->easy);
            curl_easy_setopt(c->easy, CURLOPT_URL, opt.url.c_str());
            curl_easy_setopt(c->easy, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(c->easy, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(c->easy, CURLOPT_MAXREDIRS, 8L);
            curl_easy_setopt(c->easy, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
            curl_easy_setopt(c->easy, CURLOPT_CONNECTTIMEOUT, 15L);
            curl_easy_setopt(c->easy, CURLOPT_LOW_SPEED_LIMIT, 50L);
            curl_easy_setopt(c->easy, CURLOPT_LOW_SPEED_TIME, 20L);
            curl_easy_setopt(c->easy, CURLOPT_BUFFERSIZE, 262144L);
            curl_easy_setopt(c->easy, CURLOPT_TCP_KEEPALIVE, 1L);
            curl_easy_setopt(c->easy, CURLOPT_HEADERFUNCTION, onHeader);
            curl_easy_setopt(c->easy, CURLOPT_HEADERDATA, c);
            curl_easy_setopt(c->easy, CURLOPT_WRITEFUNCTION, onData);
            curl_easy_setopt(c->easy, CURLOPT_WRITEDATA, c);
            curl_easy_setopt(c->easy, CURLOPT_PRIVATE, c);
            if (!single) {
                uint64_t end = planned ? p.start + p.len - 1 : opt.firstPart - 1;
                char r[64];
                snprintf(r, sizeof(r), "%llu-%llu", (unsigned long long)c->reqOffset, (unsigned long long)end);
                curl_easy_setopt(c->easy, CURLOPT_RANGE, r);
            }
            if (opt.setup) opt.setup(c->easy);
            curl_multi_add_handle(multi, c->easy);
        }
    }

    // Dosyayı kapatır, parçayı serbest bırakır. false: veri diske yazılamadı
    bool release(Conn* c) {
        curl_multi_remove_handle(multi, c->easy);
        bool ok = true;
        if (c->fp) { ok = fclose(c->fp) == 0; c->fp = nullptr; }
        if (c->part >= 0 && c->part < (int)parts.size()) parts[c->part].active = false;
        c->part = -1;
        return ok;
    }

    void closeAll() {
        for (auto& c : conns) {
            if (c->part >= 0) release(c.get());
            if (c->easy) curl_easy_cleanup(c->easy);
            c->easy = nullptr;
        }
        conns.clear();
        if (multi) { curl_multi_cleanup(multi); multi = nullptr; }
    }

    void restartFromZero() {
        for (auto& c : conns) if (c->part >= 0) release(c.get());
        resetPlan();
        resumed = false;
        restarts++;
        lastTickBytes = 0;
    }

    void backoff(double atLeast = 0) {
        double w = opt.backoffBase * (double)(1 << std::min(failStreak, 3));
        failStreak++;
        nextStartAt = now() + std::max(w, atLeast);
    }

    // Biten istekleri değerlendirir. false dönerse indirme "fatal" sonucuyla biter
    bool drainMessages(Status& fatal) {
        for (auto& cp : conns)
            if (cp->part >= 0 && cp->fail == Fail::Disk) { fatal = Status::DiskError; return false; }

        int left = 0;
        while (CURLMsg* m = curl_multi_info_read(multi, &left)) {
            if (m->msg != CURLMSG_DONE) continue;
            CURLcode rc = m->data.result;
            Conn* c = nullptr;
            curl_easy_getinfo(m->easy_handle, CURLINFO_PRIVATE, (char**)&c);
            if (!c || c->part < 0) continue;

            // Gövdesiz yanıtlarda onData hiç çağrılmaz; durum kodunu burada da denetle
            if (!c->checked && c->fail == Fail::None && rc == CURLE_OK) checkResponse(c);
            Fail fail = c->fail;
            long retryAfter = c->retryAfter;
            int pi = c->part;
            bool closed = release(c);
            if (!closed || fail == Fail::Disk) { fatal = Status::DiskError; return false; }

            if (single) {
                bool complete = rc == CURLE_OK && fail == Fail::None && (total == 0 || doneBytes() == total) && doneBytes() > 0;
                if (complete) {
                    parts[pi].len = parts[pi].have;
                    total = doneBytes();
                    planned = true;
                    return true;
                }
            } else if (planned && pi < (int)parts.size() && fail == Fail::None && parts[pi].have == parts[pi].len) {
                continue;
            }

            if (fail == Fail::RangeIgnored || fail == Fail::Changed) {
                if (restarts >= 3) { fatal = Status::NetworkError; return false; }
                if (fail == Fail::RangeIgnored) single = true;
                restartFromZero();
                return true;
            }
            if (fail == Fail::Http) {
                if (lastHttp == 416 && restarts < 3) { restartFromZero(); return true; }
                bool busy = lastHttp == 429 || lastHttp == 503;
                bool permanent = lastHttp >= 400 && lastHttp < 500 && lastHttp != 408 && lastHttp != 429;
                if (permanent) { fatal = Status::HttpError; return false; }
                if (busy) limit = std::max(1, limit / 2);   // Sunucu yoğun: daha az bağlantıyla sürdür
                reconnects++;
                backoff(busy ? (double)std::min(30L, std::max(3L, retryAfter)) * opt.backoffBase : 0);
                continue;
            }
            if (rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE) {
                if (++tlsFailures >= 3) { fatal = Status::TlsError; return false; }
            }
            reconnects++;
            if (single) { restartFromZero(); restarts--; }  // Devam edilemez, baştan
            backoff();
        }
        return true;
    }

    // Diğerleri hızlıyken takılıp kalan bağlantıyı kapatıp yeniden açar (kaldığı yerden sürer)
    void replaceSlowConnections(double t) {
        if (single || !planned) return;
        double best = 0;
        for (auto& c : conns)
            if (c->part >= 0 && t - c->windowAt > 1.0) best = std::max(best, (double)c->windowBytes / (t - c->windowAt));
        best = std::max(best, speed / std::max(1, activeCount()));
        for (auto& c : conns) {
            if (c->part < 0 || t - c->windowAt < opt.slowWindow) continue;
            double v = (double)c->windowBytes / (t - c->windowAt);
            if (v < opt.slowLimit && v < best * 0.25) {
                release(c.get());
                reconnects++;
            } else {
                c->windowAt = t;
                c->windowBytes = 0;
            }
        }
    }

    void tick(double t) {
        if (t - lastTick < 0.5) return;
        uint64_t d = doneBytes();
        double v = d >= lastTickBytes ? (double)(d - lastTickBytes) / (t - lastTick) : 0;
        speed = speed <= 0 ? v : speed * 0.8 + v * 0.2;
        lastTick = t;
        lastTickBytes = d;
        if (opt.progress) opt.progress(d, total, speed, t - lastByteAt > 4.0);
    }

    Result finish(Status s) {
        for (auto& c : conns)
            if (c->part >= 0 && !release(c.get()) && s == Status::Ok) s = Status::DiskError;
        closeAll();
        Result r;
        r.status = s;
        r.httpCode = lastHttp;
        r.total = total;
        r.reconnects = reconnects;
        if (s == Status::Ok) {
            // Diskte gerçekten yazılı olanı doğrula
            for (size_t i = 0; i < parts.size(); i++) {
                struct stat st;
                if (stat(partPath(i).c_str(), &st) != 0 || (uint64_t)st.st_size != parts[i].len) {
                    r.status = Status::DiskError;
                    r.parts.clear();
                    return r;
                }
                r.parts.push_back(partPath(i));
            }
        }
        return r;
    }
};

static inline uint64_t resumableBytes(const Options& o) { return Downloader(o).resumable(); }
static inline Result download(const Options& o) { return Downloader(o).run(); }

} // namespace FastDownload
