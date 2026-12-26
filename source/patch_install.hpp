#pragma once
// YamaNX arşiv kurulumu: indirilen ZIP parçalarını açar ve SafeInstall ile yerine koyar.
// Hem internetten inen hem de kabloyla gelen yamalar aynı yoldan kurulur.
// Switch'e özgü hiçbir şey içermez; bilgisayarda da derlenip denenebilir.

#include <archive.h>
#include <archive_entry.h>
#include <sys/stat.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <set>
#include <string>
#include <vector>
#include "safe_install.hpp"

#ifndef YNX_SD
#define YNX_SD "sdmc:"
#endif

namespace PatchInstall {

struct Hooks {
    std::function<bool()> cancelled;
    std::function<uint64_t()> freeBytes;   // 0: bilinmiyor
    std::function<void(int percent)> progress;   // İsteğe bağlı
};

static inline std::string contentsDir()     { return YNX_SD "/atmosphere/contents"; }
static inline std::string exefsPatchesDir() { return YNX_SD "/atmosphere/exefs_patches"; }
static inline std::string workDir()         { return YNX_SD "/config/YamaNX/kurulum"; }
static inline std::string downloadDir()     { return YNX_SD "/config/YamaNX/indirme"; }

static inline std::string cableDir()        { return YNX_SD "/config/YamaNX/kablo"; }

static inline SafeInstall makeInstaller() { return SafeInstall(workDir(), { contentsDir(), exefsPatchesDir() }); }

static bool isSafeRelPath(const std::string& rel) {
    if (rel.empty() || rel[0] == '/' || rel[0] == '\\') return false;
    if (rel.find(':') != std::string::npos || rel.find('\0') != std::string::npos) return false;
    size_t i = 0;
    while (i < rel.size()) {
        size_t slash = rel.find('/', i);
        std::string seg = (slash == std::string::npos) ? rel.substr(i) : rel.substr(i, slash - i);
        if (seg == ".." || seg == ".") return false;
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return true;
}

struct ExtractContext {
    int current_chunk_index = -1;
    FILE* current_fp = nullptr;
    int max_chunk_index = 0;
    la_int64_t total_size = 0;
    la_int64_t current_offset = 0;
    std::vector<la_int64_t> chunk_sizes;
    std::vector<std::string> paths;
    std::vector<char> io_buf;
    uint8_t* temp_buf = nullptr;

    ExtractContext() : io_buf(512 * 1024) {
        temp_buf = new uint8_t[131072];
    }
    
    ~ExtractContext() {
        if (temp_buf) { delete[] temp_buf; temp_buf = nullptr; }
        if (current_fp) { fclose(current_fp); current_fp = nullptr; }
    }

    bool init(const std::vector<std::string>& files) {
        paths = files;
        if (paths.empty()) return false;
        max_chunk_index = (int)paths.size() - 1;
        total_size = 0;
        chunk_sizes.clear();
        for (const auto& p : paths) {
            struct stat st;
            if (stat(p.c_str(), &st) != 0) return false;
            chunk_sizes.push_back(st.st_size);
            total_size += st.st_size;
        }
        return open_chunk(0);
    }

    bool open_chunk(int index) {
        if (current_fp) { fclose(current_fp); current_fp = nullptr; }
        current_fp = fopen(paths[index].c_str(), "rb");
        if (!current_fp) return false;
        std::setvbuf(current_fp, io_buf.data(), _IOFBF, io_buf.size());
        current_chunk_index = index;
        return true;
    }
};

static ssize_t chunk_read_cb(struct archive *a, void *client_data, const void **buff) {
    ExtractContext* ctx = (ExtractContext*)client_data;
    if (!ctx->current_fp) return 0;
    
    size_t r = fread(ctx->temp_buf, 1, 131072, ctx->current_fp);
    if (r == 0) {
        if (ctx->current_chunk_index < ctx->max_chunk_index) {
            if (ctx->open_chunk(ctx->current_chunk_index + 1)) {
                r = fread(ctx->temp_buf, 1, 131072, ctx->current_fp);
            }
        }
    }
    if (r > 0) {
        *buff = ctx->temp_buf;
        ctx->current_offset += r;
        return r;
    }
    return 0; // EOF
}

static la_int64_t chunk_seek_cb(struct archive *a, void *client_data, la_int64_t offset, int whence) {
    ExtractContext* ctx = (ExtractContext*)client_data;
    la_int64_t target_offset = 0;
    if (whence == SEEK_SET) target_offset = offset;
    else if (whence == SEEK_CUR) target_offset = ctx->current_offset + offset;
    else if (whence == SEEK_END) target_offset = ctx->total_size + offset;

    if (target_offset < 0) target_offset = 0;
    if (target_offset > ctx->total_size) target_offset = ctx->total_size;

    la_int64_t accum = 0;
    for (int i = 0; i <= ctx->max_chunk_index; i++) {
        la_int64_t csize = ctx->chunk_sizes[i];
        if (target_offset >= accum && target_offset < accum + csize) {
            if (ctx->current_chunk_index != i || !ctx->current_fp) {
                ctx->open_chunk(i);
            }
            fseek(ctx->current_fp, target_offset - accum, SEEK_SET);
            ctx->current_offset = target_offset;
            return ctx->current_offset;
        }
        accum += csize;
    }
    
    if (target_offset == ctx->total_size) {
        ctx->open_chunk(ctx->max_chunk_index);
        fseek(ctx->current_fp, 0, SEEK_END);
        ctx->current_offset = target_offset;
        return ctx->current_offset;
    }
    return -1;
}

static int chunk_close_cb(struct archive *a, void *client_data) {
    ExtractContext* ctx = (ExtractContext*)client_data;
    if (ctx->current_fp) { fclose(ctx->current_fp); ctx->current_fp = nullptr; }
    return ARCHIVE_OK;
}

// Uyarı veren başlıklar da kullanılabilir (ör. dosya adı dönüştürme uyarısı); döngü orada bitmemeli
static inline bool headerUsable(int r) { return r == ARCHIVE_OK || r == ARCHIVE_WARN; }

static inline const char* entryName(struct archive_entry* e) {
    const char* n = archive_entry_pathname(e);
    return n ? n : archive_entry_pathname_utf8(e);
}

// Dönüştürülemeyen karakterlerin yerine '?' veya U+FFFD konur; böyle bir ad oyunda işe yaramaz
static inline bool nameDamaged(const std::string& n) {
    return n.find('?') != std::string::npos || n.find("\xEF\xBF\xBD") != std::string::npos;
}

// Arşivdeki dosyaları güvenli kurulumun geçici klasörüne açar; oyun klasörlerine dokunmaz
static bool extractZip(const std::string& titleId, ExtractContext& ctx, SafeInstall& inst, const Hooks& hooks, std::string& errorReason) {
    auto cancelDownload = [&]() { return hooks.cancelled && hooks.cancelled(); };
    std::vector<char> outBuf(512 * 1024);
    // Helper: extract 16-hex Title ID directory segment before romfs/exefs
    auto findTitleIdSeg = [](const std::string& path, std::string& outTidUpper, size_t& outSlash) -> bool {
        outTidUpper.clear();
        outSlash = std::string::npos;
        size_t segStart = 0;
        while (segStart < path.size()) {
            size_t slashPos = path.find('/', segStart);
            if (slashPos == std::string::npos) break;
            std::string seg = path.substr(segStart, slashPos - segStart);
            std::string segLower = seg;
            std::transform(segLower.begin(), segLower.end(), segLower.begin(), ::tolower);
            if (segLower == "romfs" || segLower == "exefs") break;
            if (seg.size() == 16) {
                bool allHex = true;
                for (char ch : seg) {
                    if (!std::isxdigit(static_cast<unsigned char>(ch))) { allHex = false; break; }
                }
                if (allHex) {
                    outTidUpper = seg;
                    std::transform(outTidUpper.begin(), outTidUpper.end(), outTidUpper.begin(), ::toupper);
                    outSlash = slashPos;
                    return true;
                }
            }
            segStart = slashPos + 1;
        }
        return false;
    };

    // Pass 1: Detect unique Title IDs in the archive; if there is exactly ONE and it differs from
    // the selected game's Title ID (e.g. EU vs US region), redirect it to titleId (#5).
    std::string redirectFromTid;
    uint64_t unpackedBytes = 0;
    {
        struct archive *scan = archive_read_new();
        archive_read_support_format_all(scan);
        archive_read_support_filter_all(scan);
        archive_read_set_read_callback(scan, chunk_read_cb);
        archive_read_set_seek_callback(scan, chunk_seek_cb);
        archive_read_set_close_callback(scan, chunk_close_cb);
        archive_read_set_callback_data(scan, &ctx);
        if (archive_read_open1(scan) == ARCHIVE_OK) {
            std::set<std::string> foundTids;
            struct archive_entry *se = nullptr;
            while (headerUsable(archive_read_next_header(scan, &se))) {
                const char* rawName = entryName(se);
                std::string cf = rawName ? rawName : "";
                std::replace(cf.begin(), cf.end(), '\\', '/');
                std::string tidU; size_t sl = std::string::npos;
                bool willInstall = findTitleIdSeg(cf, tidU, sl);
                if (willInstall) foundTids.insert(tidU);
                std::string cfLower = cf;
                std::transform(cfLower.begin(), cfLower.end(), cfLower.begin(), ::tolower);
                if ((willInstall || cfLower.find("exefs_patches/") != std::string::npos) &&
                    cfLower.find("__macosx") == std::string::npos && archive_entry_size_is_set(se)) {
                    la_int64_t entrySize = archive_entry_size(se);
                    if (entrySize > 0) unpackedBytes += (uint64_t)entrySize;
                }
                archive_read_data_skip(scan);
            }
            if (foundTids.size() == 1 && *foundTids.begin() != titleId) {
                redirectFromTid = *foundTids.begin();
            }
            archive_read_close(scan);
        }
        archive_read_free(scan);

        // Gerçek açılmış boyuta göre alan kontrolü. Eski dosyalar kurulum bitene kadar durur, yer kazandırmaz
        uint64_t freeBytes = hooks.freeBytes ? hooks.freeBytes() : 0;
        uint64_t needBytes = unpackedBytes + 16ULL * 1024ULL * 1024ULL;
        if (freeBytes > 0 && unpackedBytes > 0 && freeBytes < needBytes) {
            errorReason = "Yetersiz SD alanı (" + std::to_string(freeBytes / 1048576ULL) + " MB boş, ~" +
                          std::to_string((needBytes + 1048575ULL) / 1048576ULL) + " MB gerekli)";
            return false;
        }

        // Rewind ExtractContext for actual extraction pass
        ctx.current_offset = 0;
        if (!ctx.open_chunk(0)) {
            errorReason = "Arşiv okuma başa sarılamadı";
            return false;
        }
    }

    struct archive *a;
    struct archive_entry *entry;
    a = archive_read_new();
    archive_read_support_format_all(a);
    archive_read_support_filter_all(a);

    archive_read_set_read_callback(a, chunk_read_cb);
    archive_read_set_seek_callback(a, chunk_seek_cb);
    archive_read_set_close_callback(a, chunk_close_cb);
    archive_read_set_callback_data(a, &ctx);

    if (archive_read_open1(a) != ARCHIVE_OK) {
        const char* err = archive_error_string(a);
        errorReason = err ? err : "Arşiv açılamadı (Bozuk veya geçersiz format)";
        archive_read_free(a);
        return false;
    }

    int ret = ARCHIVE_OK;
    bool had_error = false;

    int shownPercent = -1;
    auto report = [&]() {
        if (!hooks.progress || ctx.total_size <= 0) return;
        int p = (int)(std::min(ctx.current_offset, ctx.total_size) * 100 / ctx.total_size);
        if (p > shownPercent) { shownPercent = p; hooks.progress(p); }   // Arşiv başa sarıp okuyabilir; yüzde geri gitmesin
    };

    while (headerUsable(ret = archive_read_next_header(a, &entry))) {
        if (cancelDownload()) break;
        const char* rawName = entryName(entry);
        if (!rawName) {
            had_error = true;
            errorReason = "Arşivde okunamayan dosya adı var";
            break;
        }
        std::string currentFile = rawName;
        std::replace(currentFile.begin(), currentFile.end(), '\\', '/');

        std::string currentFileLower = currentFile;
        std::transform(currentFileLower.begin(), currentFileLower.end(), currentFileLower.begin(), ::tolower);

        // __MACOSX çöp dosyalarını atla
        if (currentFileLower.find("__macosx") != std::string::npos) {
            archive_read_data_skip(a);
            continue;
        }

        // Klasörleri atla
        if (!currentFile.empty() && currentFile.back() == '/') {
            archive_read_data_skip(a);
            continue;
        }

        // 1. Önce ZIP içinde 'exefs_patches/' klasörü var mı kontrol et
        size_t exefsPatchesPos = std::string::npos;
        size_t epSearchPos = 0;
        const std::string epNeedle = "exefs_patches/";
        while ((epSearchPos = currentFileLower.find(epNeedle, epSearchPos)) != std::string::npos) {
            if (epSearchPos == 0 || currentFileLower[epSearchPos - 1] == '/') {
                exefsPatchesPos = epSearchPos;
                break;
            }
            epSearchPos += 1;
        }

        std::string relPath;
        std::string newPath;

        if (exefsPatchesPos != std::string::npos) {
            relPath = currentFile.substr(exefsPatchesPos + epNeedle.size());
            if (!isSafeRelPath(relPath)) {
                had_error = true;
                errorReason = "Güvenlik hatası: Arşivde geçersiz dosya yolu!";
                archive_read_data_skip(a);
                break;
            }
            if (relPath.find('/') == std::string::npos) {
                relPath = "YamaNX_" + titleId + "/" + relPath;
            }
            newPath = exefsPatchesDir() + "/" + relPath;
        } else {
            std::string matchedTidUpper;
            size_t tidEndSlash = std::string::npos;
            if (!findTitleIdSeg(currentFile, matchedTidUpper, tidEndSlash)) {
                archive_read_data_skip(a);
                continue;
            }

            // Single different-region Title ID redirect (#5)
            if (!redirectFromTid.empty() && matchedTidUpper == redirectFromTid) {
                matchedTidUpper = titleId;
            }

            relPath = currentFile.substr(tidEndSlash + 1);
            if (!isSafeRelPath(relPath)) {
                had_error = true;
                errorReason = "Güvenlik hatası: Arşivde geçersiz dosya yolu!";
                archive_read_data_skip(a);
                break;
            }

            // titleID kök dizinindeki görsel ve çöp dosyaları atla
            if (relPath.find('/') == std::string::npos) {
                std::string ext = "";
                size_t dotPos = relPath.rfind('.');
                if (dotPos != std::string::npos) {
                    ext = relPath.substr(dotPos);
                    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
                }
                static const char* skipExts[] = {
                    ".jpg", ".jpeg", ".png", ".gif", ".bmp", ".webp",
                    ".torrent", ".url", ".bat", ".lnk", ".nfo", nullptr
                };
                bool skip = false;
                for (int i = 0; skipExts[i]; i++) {
                    if (ext == skipExts[i]) { skip = true; break; }
                }
                if (skip) { archive_read_data_skip(a); continue; }
            }

            newPath = contentsDir() + "/" + matchedTidUpper + "/" + relPath;
        }

        // Final boundary verification (#3)
        if (newPath.rfind(contentsDir() + "/", 0) != 0 &&
            newPath.rfind(exefsPatchesDir() + "/", 0) != 0) {
            had_error = true;
            errorReason = "Güvenlik hatası: Hedef klasör dışına yazma engellendi!";
            archive_read_data_skip(a);
            break;
        }

        if (nameDamaged(newPath)) {
            had_error = true;
            errorReason = "Arşivde okunamayan dosya adı var";
            break;
        }

        // Önce geçici klasöre yaz; yerine taşıma ancak arşivin tamamı sağlam çıkarsa yapılır
        FILE* outFp = fopen(inst.stage(newPath).c_str(), "wb");
        if (!outFp) {
            archive_read_data_skip(a);
            had_error = true;
            errorReason = "Dosya yazılamadı: " + relPath;
            break;
        }
        std::setvbuf(outFp, outBuf.data(), _IOFBF, outBuf.size());

        const void *buff;
        size_t size;
        la_int64_t offset;
        bool fileError = false;

        for (;;) {
            if (cancelDownload()) break;
            int r = archive_read_data_block(a, &buff, &size, &offset);
            if (r == ARCHIVE_EOF) break;
            report();
            if (r != ARCHIVE_OK) {   // Uyarı da dahil: bozuk (CRC hatalı) dosya kurulmaz
                fileError = true; 
                const char* err = archive_error_string(a);
                errorReason = err ? err : "Zip içinden veri okunamadı";
                break; 
            }
            if (size > 0 && fwrite(buff, 1, size, outFp) != size) {
                fileError = true;
                errorReason = "Hafıza/SD Kart dolu veya yazılamıyor";
                break;
            }
        }

        // Kart dolduğunda son veriler ancak kapatırken yazılır; o hata da yakalanmalı
        if (fclose(outFp) != 0 && !fileError) {
            fileError = true;
            errorReason = "Hafıza/SD Kart dolu veya yazılamıyor";
        }

        if (fileError) { had_error = true; break; }
    }

    // Arşivin sonuna gelinmeden durulduysa kurulum eksiktir
    if (!had_error && !cancelDownload() && ret != ARCHIVE_EOF) {
        had_error = true;
        if (errorReason.empty()) {
            const char* err = archive_error_string(a);
            errorReason = err ? err : "Bilinmeyen Zip Hatası";
        }
    }
    
    if (!had_error && inst.count() == 0) {
        had_error = true;
        errorReason = "Arşiv içinde uygun oyun klasörü (Title ID) bulunamadı!";
    }

    archive_read_close(a);
    archive_read_free(a);
    return !cancelDownload() && !had_error;
}

// Parçaları kurar. false: hata veya iptal; oyun klasörleri önceki hâlinde kalır
static bool installFromParts(const std::string& titleId, const std::vector<std::string>& parts, const Hooks& hooks, std::string& errorReason) {
    SafeInstall inst = makeInstaller();
    if (!inst.begin()) {
        errorReason = "Yarım kalan önceki kurulum geri alınamadı (SD kart yazılamıyor olabilir)";
        return false;
    }
    bool ok = false;
    {
        ExtractContext ctx;
        if (!ctx.init(parts)) errorReason = "İndirilen dosya okunamadı";
        else ok = extractZip(titleId, ctx, inst, hooks, errorReason);
    }
    if (ok) {
        // Kaldırma işlemi bu listeyi kullanır. Liste de dosyalarla birlikte yerine taşınır
        std::string manifest = contentsDir() + "/" + titleId + "/YamaNX_manifest.txt";
        std::vector<std::string> files = inst.finalPaths();
        FILE* f = fopen(inst.stage(manifest).c_str(), "wb");
        ok = f != nullptr;
        if (f) {
            for (const auto& p : files) if (p != manifest) ok = fprintf(f, "%s\n", p.c_str()) > 0 && ok;
            ok = fclose(f) == 0 && ok;
        }
        if (!ok) errorReason = "Hafıza/SD Kart dolu veya yazılamıyor";
    }
    if (!ok) { inst.discard(); return false; }
    if (!inst.commit()) {
        errorReason = "Dosyalar yerine taşınamadı, önceki hâline döndürüldü";
        return false;
    }
    return true;
}

} // namespace PatchInstall
