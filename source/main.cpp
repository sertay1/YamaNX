#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL2_gfxPrimitives.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <curl/curl.h>
#include <archive.h>
#include <archive_entry.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <mbedtls/sha256.h>
#include <dirent.h>
#include <unistd.h>
#include <thread>
#include <atomic>
#include <mutex>
#include <algorithm>
#include <map>
#include <set>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <unordered_set>

#define SCREEN_W 1280
#define SCREEN_H 720

extern "C" { mode_t umask(mode_t mask) { return 022; } }

#include "types.h"
#include "updater.hpp"
#include "home_menu_installer.hpp"
#include "community.hpp"
#include "ui_gfx.hpp"
#include <cmath>
#include <ctime>
#include <cstdlib>

// --- Updater UI globals ---
static std::string toastMessage = "";
static int toastTimer = 0;
static void showToast(const std::string& msg) {
    toastMessage = msg;
    toastTimer = 60; // ~1 saniye (60 FPS)
}

static bool manualUpdateCheckRequested = false;
static bool updateModalShownOnce = false;
static bool appletModalShownOnce = false;
static bool pendingRelaunch = false;   // döngü bitince, temizlikten sonra envSetNextLoad
static UpdateState prevUpdaterState = UpdateState::Idle;

// Forward declaration
void filterPatches();

// --- Favorites and Sorting Globals & Helpers ---
static std::set<std::string> g_favorites;
static SortMode currentSortMode = SORT_NAME_ASC;
static int sortModalSelection = 0;

struct SortOption {
    SortMode mode;
    const char* label;
    const char* shortLabel;
};

static const SortOption g_sortOptions[] = {
    { SORT_NAME_ASC,    "İsim (A - Z)",                    "A-Z" },
    { SORT_NAME_DESC,   "İsim (Z - A)",                    "Z-A" },
    { SORT_NEWEST,      "Yeniden Eskiye (Son Eklenenler)", "Yeniden Eskiye" },
    { SORT_OLDEST,      "Eskiden Yeniye (İlk Eklenenler)", "Eskiden Yeniye" },
    { SORT_SIZE_DESC,   "Boyut (Büyükten Küçüğe)",         "Boyut: Büyük" },
    { SORT_SIZE_ASC,    "Boyut (Küçükten Büyüğe)",         "Boyut: Küçük" },
    { SORT_RATING_DESC, "Puan (Yüksekten Düşüğe)",         "Puan" },
};
static constexpr int SORT_OPTIONS_COUNT = 7;

static uint64_t parseSizeToBytes(const std::string& sizeStr) {
    if (sizeStr.empty()) return 0;
    std::string s = sizeStr;
    for (char& c : s) {
        if (c == ',') c = '.';
    }
    size_t start = 0;
    while (start < s.size() && !isdigit((unsigned char)s[start]) && s[start] != '.') {
        start++;
    }
    if (start >= s.size()) return 0;
    char* end = nullptr;
    double val = strtod(s.c_str() + start, &end);
    if (val <= 0.0) return 0;
    while (end && *end == ' ') end++;
    if (!end || *end == '\0') return (uint64_t)val;
    std::string unit = end;
    std::transform(unit.begin(), unit.end(), unit.begin(), ::toupper);
    if (unit.find("GB") != std::string::npos) {
        return (uint64_t)(val * 1024.0 * 1024.0 * 1024.0);
    } else if (unit.find("MB") != std::string::npos) {
        return (uint64_t)(val * 1024.0 * 1024.0);
    } else if (unit.find("KB") != std::string::npos) {
        return (uint64_t)(val * 1024.0);
    }
    return (uint64_t)val;
}

static void loadFavorites() {
    g_favorites.clear();
    FILE* f = fopen("sdmc:/config/YamaNX/favorites.txt", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
        while (!s.empty() && s.front() == ' ') s.erase(s.begin());
        if (!s.empty()) {
            std::transform(s.begin(), s.end(), s.begin(), ::toupper);
            g_favorites.insert(s);
        }
    }
    fclose(f);
}

static void saveFavorites() {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/YamaNX", 0777);
    FILE* f = fopen("sdmc:/config/YamaNX/favorites.txt", "w");
    if (!f) return;
    for (const auto& tid : g_favorites) {
        fprintf(f, "%s\n", tid.c_str());
    }
    fclose(f);
}

static bool isFavorite(const std::string& tid) {
    std::string utid = tid;
    std::transform(utid.begin(), utid.end(), utid.begin(), ::toupper);
    return g_favorites.count(utid) > 0;
}

static void saveSortMode() {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/YamaNX", 0777);
    FILE* f = fopen("sdmc:/config/YamaNX/sort.txt", "w");
    if (!f) return;
    fprintf(f, "%d\n", (int)currentSortMode);
    fclose(f);
}

static void sortPatchesList(std::vector<Patch>& list, SortMode mode) {
    switch (mode) {
        case SORT_NAME_ASC:
            std::stable_sort(list.begin(), list.end(), [](const Patch& a, const Patch& b) {
                return a.normalized_name < b.normalized_name;
            });
            break;
        case SORT_NAME_DESC:
            std::stable_sort(list.begin(), list.end(), [](const Patch& a, const Patch& b) {
                return a.normalized_name > b.normalized_name;
            });
            break;
        case SORT_NEWEST:
            std::stable_sort(list.begin(), list.end(), [](const Patch& a, const Patch& b) {
                return a.original_index > b.original_index;
            });
            break;
        case SORT_OLDEST:
            std::stable_sort(list.begin(), list.end(), [](const Patch& a, const Patch& b) {
                return a.original_index < b.original_index;
            });
            break;
        case SORT_SIZE_DESC:
            std::stable_sort(list.begin(), list.end(), [](const Patch& a, const Patch& b) {
                if (a.size_bytes != b.size_bytes) return a.size_bytes > b.size_bytes;
                return a.normalized_name < b.normalized_name;
            });
            break;
        case SORT_SIZE_ASC:
            std::stable_sort(list.begin(), list.end(), [](const Patch& a, const Patch& b) {
                if (a.size_bytes == 0 && b.size_bytes > 0) return false;
                if (b.size_bytes == 0 && a.size_bytes > 0) return true;
                if (a.size_bytes != b.size_bytes) return a.size_bytes < b.size_bytes;
                return a.normalized_name < b.normalized_name;
            });
            break;
        case SORT_RATING_DESC:
            std::stable_sort(list.begin(), list.end(), [](const Patch& a, const Patch& b) {
                if (a.rating_avg != b.rating_avg) return a.rating_avg > b.rating_avg;
                if (a.rating_count != b.rating_count) return a.rating_count > b.rating_count;
                return a.normalized_name < b.normalized_name;
            });
            break;
    }
}

// Font romfs yerine bellekten okunur; böylece kurulum sırasında romfsExit() güvenli olur.
static std::vector<uint8_t> g_fontData;

// --- Home Menu Shortcut (NSP Forwarder) Globals & Helpers ---
static std::string g_currentNroPath = "sdmc:/switch/YamaNX.nro";
static std::string g_shortcutStatusMsg = "";

static bool isShortcutInstalled() {
    return HomeMenuInstaller::isShortcutInstalled();
}

static std::string pendingLaunchNro = "";

static std::string findInstallerNroPath() {
    static const char* candidatePaths[] = {
        "sdmc:/switch/DBI.nro",
        "sdmc:/switch/DBI/DBI.nro",
        "sdmc:/switch/dbi.nro",
        "sdmc:/switch/dbi/dbi.nro",
        "sdmc:/switch/Goldleaf.nro",
        "sdmc:/switch/Goldleaf/Goldleaf.nro",
        "sdmc:/switch/goldleaf.nro",
        "sdmc:/switch/goldleaf/goldleaf.nro",
        "sdmc:/switch/Tinleaf.nro",
        "sdmc:/switch/Tinleaf/Tinleaf.nro",
        "sdmc:/switch/Awoo-Installer.nro",
        "sdmc:/switch/Awoo-Installer/Awoo-Installer.nro"
    };
    for (const char* p : candidatePaths) {
        struct stat st;
        if (stat(p, &st) == 0 && st.st_size > 0) {
            return std::string(p);
        }
    }
    return "";
}

static std::string getInstallerName(const std::string& path) {
    std::string lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    if (lower.find("dbi") != std::string::npos) return "DBI";
    if (lower.find("goldleaf") != std::string::npos) return "Goldleaf";
    if (lower.find("tinleaf") != std::string::npos) return "Tinleaf";
    if (lower.find("awoo") != std::string::npos) return "Awoo Installer";
    return "Yükleyici";
}

static void syncShortcutPaths() {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/YamaNX", 0777);
    FILE* f = fopen("sdmc:/config/YamaNX/nro_path.txt", "w");
    if (f) {
        fprintf(f, "%s\n", g_currentNroPath.c_str());
        fclose(f);
    }
    
    mkdir("sdmc:/atmosphere", 0777);
    mkdir("sdmc:/atmosphere/contents", 0777);
    mkdir("sdmc:/atmosphere/contents/0100424018A42000", 0777);
    mkdir("sdmc:/atmosphere/contents/0100424018A42000/romfs", 0777);
    
    FILE* fNro = fopen("sdmc:/atmosphere/contents/0100424018A42000/romfs/nextNroPath", "wb");
    if (fNro) {
        fwrite(g_currentNroPath.c_str(), 1, g_currentNroPath.length(), fNro);
        fclose(fNro);
    }
    
    FILE* fArgv = fopen("sdmc:/atmosphere/contents/0100424018A42000/romfs/nextArgv", "wb");
    if (fArgv) {
        fwrite(g_currentNroPath.c_str(), 1, g_currentNroPath.length(), fArgv);
        fclose(fArgv);
    }
}

static void createShortcutNsp() {
    syncShortcutPaths();
    
    // Güvenlik yedeği olarak sdmc:/switch/YamaNX_Shortcut.nsp dosyasını da hazırla
    mkdir("sdmc:/switch", 0777);
    FILE* src = fopen("romfs:/YamaNX_Shortcut.nsp", "rb");
    if (src) {
        FILE* dst = fopen("sdmc:/switch/YamaNX_Shortcut.nsp", "wb");
        if (dst) {
            char buffer[16384];
            size_t bytes;
            while ((bytes = fread(buffer, 1, sizeof(buffer), src)) > 0) {
                fwrite(buffer, 1, bytes, dst);
            }
            fclose(dst);
        }
        fclose(src);
    }

    // Doğrudan Switch Ana Menüsüne (NCM & NS) yerel kurulum yap
    // (Önceki veya bozuk kalmış tile'ı otomatik temizleyip baştan kurar)
    std::string installMsg;
    int res = HomeMenuInstaller::installHomeMenuShortcut(installMsg);
    if (res == 1) {
        g_shortcutStatusMsg = installMsg;
        showToast("Kısayol Ana Menüye Eklendi!");
        return;
    } else if (res == 2) {
        g_shortcutStatusMsg = installMsg + "\n\nAyrıca sdmc:/switch/YamaNX_Shortcut.nsp dosyası da hazırlandı, dilerseniz DBI ile de kurabilirsiniz.";
        showToast("Sigpatches eksik!");
        return;
    }

    // Doğrudan kurulumda beklenmedik bir sistem hatası olursa yedek seçenek (DBI/Goldleaf yönlendirmesi)
    std::string installer = findInstallerNroPath();
    std::string installerName = installer.empty() ? "" : getInstallerName(installer);
    if (!installer.empty()) {
        g_shortcutStatusMsg = "Doğrudan kurulum tamamlanamadı (" + installMsg + ").\n\nAncak kısayol dosyası hazırlandı:\nsdmc:/switch/YamaNX_Shortcut.nsp\n\nCihazınızda " + installerName + " bulundu! Kurulum için (X) tuşuna basarak " + installerName + "'ı başlatabilirsiniz.";
    } else {
        g_shortcutStatusMsg = "Doğrudan kurulum tamamlanamadı (" + installMsg + ").\n\nKısayol NSP dosyası SD karta hazırlandı:\nsdmc:/switch/YamaNX_Shortcut.nsp\n\nHedef NRO: " + g_currentNroPath + "\n\nDBI, Goldleaf veya Tinfoil ile bu NSP'yi 1 defa kurabilirsiniz.";
    }
    showToast("NSP dosyası hazırlandı");
}

// --- globals ---
std::vector<Patch> all_patches;

std::atomic<float> splashProgress(0.0f);
std::string splashStatusText = "Başlatılıyor...";
std::mutex splashMutex;
std::vector<Patch> filtered_patches;
std::string searchQuery = "";
AppState currentState = STATE_TUM_YAMALAR;
int selectedMenu = 0;
int selectedIndex = 0;
static int settingsFocusIndex = 0;

SDL_Window* window = NULL;
SDL_Renderer* renderer = NULL;
TTF_Font* fontBig = NULL;
TTF_Font* fontMid = NULL;
TTF_Font* fontBoldSmall = NULL;
TTF_Font* fontSmall = NULL;
TTF_Font* fontBoldTiny = NULL;
TTF_Font* fontTiny = NULL;
SDL_Texture* texLogo = NULL;
SDL_Texture* texSplash = NULL;
SDL_Texture* texQR_SertAyTumLinkler = NULL;
SDL_Texture* texQR_SwatalkDiscord = NULL;
SDL_Texture* texQR_SonerCakirDiscord = NULL;
std::atomic<bool> qrUpdated(false);

// --- Obsidian Red v3.0 UI & Switch HUD Globals (HTML 1.111x Exact Scale) ---
static float g_navPillX = -1.0f;
static float g_navPillW = 76.0f;
static std::string g_bgCurTid = "";
static std::string g_bgPrevTid = "";
static int g_bgCurMood = 0;
static int g_bgPrevMood = -1;
static bool g_bgCurIsMood = false;
static bool g_bgPrevIsMood = false;
static float g_bgFade = 1.0f;
static float g_dlVisualProg = 0.0f;
static float g_modalAnim = 0.0f;
static float g_focusedCardScale = 1.042f;
static int g_prevFocusedIdx = -1;
static float g_prevCardScale = 1.0f;
static int g_lastSelectedIdx = -1;
static int g_reviewsMaxScroll = 0;
static u32 g_batteryPct = 100;
static bool g_batteryCharging = false;
static Uint32 g_lastBatteryPoll = 0;
static bool g_psmInitialized = false;
static char g_clockBuf[16] = "00:00";

static constexpr int TOP_BAR_H = 92;
static constexpr int BOT_BAR_H = 40;
static constexpr int GRID_COLS = 5;
static constexpr int GRID_CARD_W = 236;
static constexpr int GRID_COVER_H = 133;
static constexpr int GRID_CARD_H = 181;
static constexpr int GRID_GAP_X = 14;
static constexpr int GRID_GAP_Y = 14;
static constexpr int GRID_ROW_STEP = GRID_CARD_H + GRID_GAP_Y; // 195
static constexpr int GRID_START_X = 22;
static constexpr int GRID_BASE_Y = 102;

ModalType activeModal = MODAL_NONE;
// activePatch: raw pointer yerine güvenli kopya kullanılıyor
static Patch activePatchCopy;
static bool hasActivePatch = false;

static void toggleFavorite(const std::string& tid) {
    std::string utid = tid;
    std::transform(utid.begin(), utid.end(), utid.begin(), ::toupper);
    bool nowFav = false;
    if (g_favorites.count(utid) > 0) {
        g_favorites.erase(utid);
        nowFav = false;
        showToast("Favorilerden çıkarıldı.");
    } else {
        g_favorites.insert(utid);
        nowFav = true;
        showToast("Favorilere eklendi!");
    }
    saveFavorites();

    for (auto& p : all_patches) {
        if (p.title_id == utid) {
            p.is_favorited = nowFav;
            break;
        }
    }
    if (hasActivePatch && activePatchCopy.title_id == utid) {
        activePatchCopy.is_favorited = nowFav;
    }
    filterPatches();
}
std::atomic<bool> isDownloading(false);
std::atomic<int> downloadProgress(0);
std::string downloadStatusText = "";
std::mutex downloadStatusMutex;
std::atomic<bool> cancelDownload(false);
std::atomic<bool> appRunning(true);
Thread downloadThread;
char downloadThreadStack[0x100000] __attribute__((aligned(0x1000)));
bool threadActive = false;

bool isOfflineMode = false;
bool isAppletMode = false;

std::atomic<bool> isLoadingPatches(true);
Thread patchThread;
char patchThreadStack[0x100000] __attribute__((aligned(0x1000)));

std::string deviceGameVersion = "";

struct ReadyCover {
    std::string tid;
    SDL_Surface* surf;
};

std::deque<std::string> imageDownloadQueue; // Öncelikli sıra: ekrandaki ve yakınındaki kapaklar
std::unordered_set<std::string> g_enqueuedCovers; // O(1) anında kontrol kümesi
std::vector<std::string> g_allCoverQueue; // Arka plan genel önbellekleme sırası
std::mutex imageQueueMutex;
std::map<std::string, SDL_Texture*> coverTextures;
std::map<std::string, SDL_Texture*> blurCoverTextures;
std::vector<ReadyCover> readyCovers;
std::map<std::string, int> coverFailedCount;
std::mutex imageReadyMutex;

Thread imageThread;
char imageThreadStack[0x100000] __attribute__((aligned(0x1000)));

float currentScrollOffset = 0.0f;
float targetScrollOffset = 0.0f;
float selectedBoxX = 0.0f;
float selectedBoxY = 0.0f;

float contentOffsetY = 0.0f;

// --- touch state ---
u32 prevTouchCount = 0;
int touchStartY = 0;
int touchStartX = 0;
float scrollStartY = 0.0f;
bool touchMoved = false;
float currentMenuY = -1.0f;

// --- Helper Functions ---
// isDirEmpty removed (unused)

// Thread-safe download status helpers (defined early so all threads can use them)
static void setDownloadStatus(const std::string& s) {
    std::lock_guard<std::mutex> lk(downloadStatusMutex);
    downloadStatusText = s;
}
static std::string getDownloadStatus() {
    std::lock_guard<std::mutex> lk(downloadStatusMutex);
    return downloadStatusText;
}

bool checkInstalled(const std::string& title_id) {
    std::string manifestPath = "sdmc:/atmosphere/contents/" + title_id + "/YamaNX_manifest.txt";
    struct stat st;
    return stat(manifestPath.c_str(), &st) == 0;
}

std::string getDeviceGameVersion(const std::string& title_id_str) {
    if (title_id_str.empty()) return "";
    u64 application_id = 0;
    char* endptr;
    application_id = strtoull(title_id_str.c_str(), &endptr, 16);
    if (*endptr != '\0') return ""; // Invalid hex string
    
    bool is_installed = false;
    s32 total_out = 0;
    NsApplicationRecord* records = new NsApplicationRecord[2048];
    if (R_SUCCEEDED(nsListApplicationRecord(records, 2048, 0, &total_out))) {
        for (s32 i = 0; i < total_out; i++) {
            if (records[i].application_id == application_id) {
                is_installed = true;
                break;
            }
        }
    }
    delete[] records;

    if (!is_installed) return "";

    NsApplicationControlData controlData;
    u64 actualSize = 0;
    Result rc = nsGetApplicationControlData(NsApplicationControlSource_Storage, application_id, &controlData, sizeof(NsApplicationControlData), &actualSize);
    if (R_SUCCEEDED(rc)) {
        return std::string(controlData.nacp.display_version);
    }
    return "";
}

void removeDir(const std::string& path) {
    DIR* dir = opendir(path.c_str());
    if (dir) {
        struct dirent* ent;
        while ((ent = readdir(dir)) != NULL) {
            std::string file = ent->d_name;
            if (file != "." && file != "..") {
                std::string fullPath = path + "/" + file;
                bool isDir = false;
                if (ent->d_type != DT_UNKNOWN) {
                    isDir = (ent->d_type == DT_DIR);
                } else {
                    struct stat st;
                    if (stat(fullPath.c_str(), &st) == 0) isDir = S_ISDIR(st.st_mode);
                }
                if (isDir) removeDir(fullPath);
                else {
                    chmod(fullPath.c_str(), 0777);
                    remove(fullPath.c_str());
                }
            }
        }
        closedir(dir);
    }
    chmod(path.c_str(), 0777);
    rmdir(path.c_str());
    fsdevDeleteDirectoryRecursively(path.c_str());
}

// Boş bir klasörü siler (içi doluysa dokunmaz)
static void removeIfEmptyDir(const std::string& path) {
    DIR* d = opendir(path.c_str());
    if (!d) return;
    bool empty = true;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
            empty = false; break;
        }
    }
    closedir(d);
    if (empty) rmdir(path.c_str());
}

void removePatchByManifest(const std::string& title_id) {
    std::string manifestPath = "sdmc:/atmosphere/contents/" + title_id + "/YamaNX_manifest.txt";
    FILE* mf = fopen(manifestPath.c_str(), "r");
    if (!mf) return; // Manifest yoksa yapacak bir şey yok

    std::vector<std::string> files;
    char line[1024];
    while (fgets(line, sizeof(line), mf)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) line[--len] = '\0';
        if (len > 0) files.push_back(std::string(line));
    }
    fclose(mf);

    // Tüm dosyaları sil, üst klasörleri topla
    std::set<std::string> dirs;
    for (const auto& f : files) {
        remove(f.c_str());
        size_t pos = f.find('/', 7); // sdmc:/ sonrasından başla
        while (pos != std::string::npos) {
            dirs.insert(f.substr(0, pos));
            pos = f.find('/', pos + 1);
        }
    }

    // Manifest'i sil
    remove(manifestPath.c_str());

    // Boş klasörleri derinlikten yüzeye doğru temizle
    std::vector<std::string> sortedDirs(dirs.begin(), dirs.end());
    std::sort(sortedDirs.begin(), sortedDirs.end(), [](const std::string& a, const std::string& b) {
        return a.length() > b.length();
    });
    for (const auto& d : sortedDirs) {
        removeIfEmptyDir(d);
    }

    // titleID klasörü de boşsa kaldır
    removeIfEmptyDir("sdmc:/atmosphere/contents/" + title_id);
}

// Advance bytePos by one UTF-8 codepoint, return new position
static size_t utf8Next(const std::string& s, size_t pos) {
    if (pos >= s.size()) return pos;
    unsigned char c = (unsigned char)s[pos];
    if (c < 0x80) return pos + 1;
    if (c < 0xE0) return pos + 2;
    if (c < 0xF0) return pos + 3;
    return pos + 4;
}

std::string wrapText(const std::string& text, size_t lineLen) {
    std::string wrapped;
    std::string str = text;
    size_t pos = 0;
    while ((pos = str.find('\n')) != std::string::npos || str.length() > 0) {
        std::string lineStr;
        if (pos != std::string::npos) {
            lineStr = str.substr(0, pos);
            str.erase(0, pos + 1);
        } else {
            lineStr = str;
            str.clear();
        }
        
        if (lineStr.empty()) {
            wrapped += "\n";
            continue;
        }

        size_t bytePos = 0;
        size_t textLen = lineStr.length();
        while (bytePos < textLen) {
            size_t lineEndByte = bytePos;
            for (size_t ch = 0; ch < lineLen && lineEndByte < textLen; ch++)
                lineEndByte = utf8Next(lineStr, lineEndByte);
            if (lineEndByte >= textLen) {
                wrapped += lineStr.substr(bytePos) + "\n";
                break;
            }
            size_t sPos = lineStr.rfind(' ', lineEndByte - 1);
            if (sPos != std::string::npos && sPos > bytePos) {
                wrapped += lineStr.substr(bytePos, sPos - bytePos) + "\n";
                bytePos = sPos + 1;
            } else {
                wrapped += lineStr.substr(bytePos, lineEndByte - bytePos) + "-\n";
                bytePos = lineEndByte;
            }
        }
    }
    if (!wrapped.empty() && wrapped.back() == '\n') wrapped.pop_back();
    return wrapped;
}

std::string normalizeString(const std::string& str) {
    std::string out = "";
    for (size_t i = 0; i < str.length(); i++) {
        unsigned char c = str[i];
        if (c >= 0x80) {
            if (c == 0xC3 && i + 1 < str.length()) {
                unsigned char c2 = str[i+1];
                if (c2 == 0xA9 || c2 == 0xA8 || c2 == 0xAA || c2 == 0xAB) out += 'e';
                else if (c2 == 0xA1 || c2 == 0xA0 || c2 == 0xA2 || c2 == 0xA4) out += 'a';
                else if (c2 == 0xAD || c2 == 0xAC || c2 == 0xAE || c2 == 0xAF) out += 'i';
                else if (c2 == 0xB3 || c2 == 0xB2 || c2 == 0xB4 || c2 == 0xB6) out += 'o';
                else if (c2 == 0xBA || c2 == 0xB9 || c2 == 0xBB || c2 == 0xBC) out += 'u';
                else if (c2 == 0xA7) out += 'c';
                i++;
            } else if (c == 0xC4 && i + 1 < str.length()) {
                unsigned char c2 = str[i+1];
                if (c2 == 0x9E || c2 == 0x9F) out += 'g';
                else if (c2 == 0xB0 || c2 == 0xB1) out += 'i';
                i++;
            } else if (c == 0xC5 && i + 1 < str.length()) {
                unsigned char c2 = str[i+1];
                if (c2 == 0x9E || c2 == 0x9F) out += 's';
                i++;
            }
            continue;
        }
        if (std::isalnum(c)) out += std::tolower(c);
    }
    return out;
}

// Refresh installed status for all patches (only call when needed, not on every filter)
void refreshInstallStatus() {
    std::set<std::string> installed_games_cache;
    s32 total_out = 0;
    NsApplicationRecord* records = new NsApplicationRecord[2048];
    if (R_SUCCEEDED(nsListApplicationRecord(records, 2048, 0, &total_out))) {
        for (s32 i = 0; i < total_out; i++) {
            char hex[32];
            sprintf(hex, "%016lX", records[i].application_id);
            std::string id_str = hex;
            std::transform(id_str.begin(), id_str.end(), id_str.begin(), ::tolower);
            installed_games_cache.insert(id_str);
        }
    }
    delete[] records;

    for (auto& p : all_patches) {
        p.is_installed = checkInstalled(p.title_id);
        std::string t_id = p.title_id;
        std::transform(t_id.begin(), t_id.end(), t_id.begin(), ::tolower);
        p.game_installed = installed_games_cache.count(t_id) > 0;
    }
}

void filterPatches() {
    filtered_patches.clear();
    filtered_patches.reserve(all_patches.size()); // reallokasyon önleme
    std::string nSearch = "";
    if (!searchQuery.empty()) nSearch = normalizeString(searchQuery);
    
    for (auto& p : all_patches) {
        if ((currentState == STATE_TUM_YAMALAR || currentState == STATE_YENI_EKLENENLER) && isOfflineMode) continue;
        if (currentState == STATE_YUKLU_YAMALAR && !p.is_installed && !p.game_installed) continue;
        if (currentState == STATE_FAVORILER && !p.is_favorited) continue;
        if (!searchQuery.empty()) {
            if (p.normalized_name.find(nSearch) == std::string::npos) continue;
        }
        filtered_patches.push_back(p);
    }
    
    // Sıralama uygula
    if (currentState == STATE_YENI_EKLENENLER) {
        // En son eklenen yamalar (original_index azalan sıralama)
        std::stable_sort(filtered_patches.begin(), filtered_patches.end(), [](const Patch& a, const Patch& b) {
            return a.original_index > b.original_index;
        });
        // Arama yapılmıyorsa son eklenen 15 oyunu listele
        if (searchQuery.empty() && filtered_patches.size() > 15) {
            filtered_patches.resize(15);
        }
    } else {
        sortPatchesList(filtered_patches, currentSortMode);
    }

    if (currentState == STATE_YUKLU_YAMALAR) {
        std::stable_sort(filtered_patches.begin(), filtered_patches.end(), [](const Patch& a, const Patch& b) {
            bool a_needs_patch = a.game_installed && !a.is_installed;
            bool b_needs_patch = b.game_installed && !b.is_installed;
            return a_needs_patch && !b_needs_patch;
        });
    }

    if (!filtered_patches.empty() && selectedIndex >= (int)filtered_patches.size()) {
        selectedIndex = (int)filtered_patches.size() - 1;
    } else if (filtered_patches.empty()) {
        selectedIndex = 0;
    }
}

bool isVersionCompatible(std::string gameVer, std::string patchVer) {
    std::transform(gameVer.begin(), gameVer.end(), gameVer.begin(), ::tolower);
    std::transform(patchVer.begin(), patchVer.end(), patchVer.begin(), ::tolower);
    
    if (!gameVer.empty() && gameVer[0] == 'v') gameVer = gameVer.substr(1);
    if (!patchVer.empty() && patchVer[0] == 'v') patchVer = patchVer.substr(1);
    
    size_t ve_pos = patchVer.find(" ve ");
    if (ve_pos != std::string::npos) patchVer = patchVer.substr(0, ve_pos);
    size_t and_pos = patchVer.find(" and ");
    if (and_pos != std::string::npos) patchVer = patchVer.substr(0, and_pos);
    size_t plus_pos = patchVer.find(" +");
    if (plus_pos != std::string::npos) patchVer = patchVer.substr(0, plus_pos);
    size_t dlc_pos = patchVer.find("dlc");
    if (dlc_pos != std::string::npos) {
        size_t last_space = patchVer.find_last_of(' ', dlc_pos);
        if (last_space != std::string::npos) {
            size_t prev_space = patchVer.find_last_of(' ', last_space - 1);
            if (prev_space != std::string::npos) patchVer = patchVer.substr(0, prev_space);
            else patchVer = patchVer.substr(0, last_space);
        } else {
             patchVer = patchVer.substr(0, dlc_pos);
        }
    }

    gameVer.erase(std::remove(gameVer.begin(), gameVer.end(), ' '), gameVer.end());
    patchVer.erase(std::remove(patchVer.begin(), patchVer.end(), ' '), patchVer.end());

    return (gameVer == patchVer);
}

// --- Network & Download ---
static void applySecureTls(CURL* curl) {
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
}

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

static uint64_t getSdFreeBytes() {
    struct statvfs st;
    if (statvfs("sdmc:/", &st) != 0) return 0;
    return (uint64_t)st.f_bavail * (uint64_t)st.f_frsize;
}

static bool isHex64(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s) if (!std::isxdigit((unsigned char)c)) return false;
    return true;
}

// Deletes ONLY files installed by this run and prunes ONLY empty parent directories (#2)
static void cleanupInstalledFilesOnly(const std::vector<std::string>& files) {
    std::set<std::string> dirs;
    for (const auto& f : files) {
        remove(f.c_str());
        size_t slash = f.find_last_of('/');
        while (slash != std::string::npos && slash > 6) {
            std::string d = f.substr(0, slash);
            if (d == "sdmc:/atmosphere/contents" || d == "sdmc:/atmosphere/exefs_patches" || d == "sdmc:/atmosphere") break;
            dirs.insert(d);
            slash = d.find_last_of('/');
        }
    }
    // Remove deepest directories first; rmdir() only succeeds if empty (preserves all other mods!)
    std::vector<std::string> sortedDirs(dirs.begin(), dirs.end());
    std::sort(sortedDirs.begin(), sortedDirs.end(), [](const std::string& a, const std::string& b) {
        return a.size() > b.size();
    });
    for (const auto& d : sortedDirs) rmdir(d.c_str());
}

size_t WriteStringCallback(void *contents, size_t size, size_t nmemb, void *userp) {
    ((std::string*)userp)->append((char*)contents, size * nmemb);
    return size * nmemb;
}

size_t WriteMemoryCallback(void *contents, size_t size, size_t nmemb, void *userp) {
    size_t realsize = size * nmemb;
    std::vector<uint8_t> *mem = (std::vector<uint8_t> *)userp;
    mem->insert(mem->end(), (uint8_t*)contents, ((uint8_t*)contents) + realsize);
    return realsize;
}

struct QRItem {
    std::string filename;
    std::string url;
};

static const std::vector<QRItem> qrList = {
    {"qr_SertAyTumLinkler.png", "https://raw.githubusercontent.com/sertay1/YamaNX/main/romfs/qr_SertAyTumLinkler.png"},
    {"qr_swatalk_discord.png", "https://raw.githubusercontent.com/sertay1/YamaNX/main/romfs/qr_swatalk_discord.png"},
    {"qr_sonercakir_discord.png", "https://raw.githubusercontent.com/sertay1/YamaNX/main/romfs/qr_sonercakir_discord.png"}
};

SDL_Texture* loadQRTexture(SDL_Renderer* rnd, const std::string& filename) {
    if (!rnd) return NULL;
    std::string sdPath = "sdmc:/YamaNX_QR/" + filename;
    struct stat st;
    if (stat(sdPath.c_str(), &st) == 0 && st.st_size > 100) {
        SDL_Texture* tex = IMG_LoadTexture(rnd, sdPath.c_str());
        if (tex) return tex;
    }
    std::string romfsPath = "romfs:/" + filename;
    return IMG_LoadTexture(rnd, romfsPath.c_str());
}

void updateQRCodes() {
    mkdir("sdmc:/YamaNX_QR", 0777);
    
    CURL* curl = curl_easy_init();
    if (!curl) return;

    bool anyChanged = false;
    for (const auto& item : qrList) {
        if (!appRunning) break;
        std::vector<uint8_t> buffer;
        curl_easy_reset(curl);
        curl_easy_setopt(curl, CURLOPT_URL, item.url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteMemoryCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
        applySecureTls(curl);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 6L);

        CURLcode res = curl_easy_perform(curl);
        if (res == CURLE_OK && buffer.size() > 100) {
            std::string path = "sdmc:/YamaNX_QR/" + item.filename;
            bool isDifferent = true;
            FILE* fp = fopen(path.c_str(), "rb");
            if (fp) {
                fseek(fp, 0, SEEK_END);
                size_t sz = ftell(fp);
                fseek(fp, 0, SEEK_SET);
                if (sz == buffer.size()) {
                    std::vector<uint8_t> existing(sz);
                    fread(existing.data(), 1, sz, fp);
                    if (memcmp(existing.data(), buffer.data(), sz) == 0) {
                        isDifferent = false;
                    }
                }
                fclose(fp);
            }
            if (isDifferent) {
                FILE* out = fopen(path.c_str(), "wb");
                if (out) {
                    fwrite(buffer.data(), 1, buffer.size(), out);
                    fclose(out);
                    anyChanged = true;
                }
            }
        }
    }
    curl_easy_cleanup(curl);

    if (anyChanged) {
        qrUpdated.store(true);
    }
}

void fetchPatches(const std::string& gist_url) {
    { std::lock_guard<std::mutex> lk(splashMutex); splashStatusText = "Başlatılıyor..."; }
    splashProgress = 0.1f;
    all_patches.clear();
    std::string readBuffer;
    bool downloaded = false;
    CURL *curl = curl_easy_init();
    if(curl) {
        { std::lock_guard<std::mutex> lk(splashMutex); splashStatusText = "Yamalar taranıyor..."; }
        splashProgress = 0.3f;
        curl_easy_setopt(curl, CURLOPT_URL, gist_url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteStringCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &readBuffer);
        applySecureTls(curl);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);

        CURLcode res = CURLE_FAILED_INIT;
        for (int retry = 0; retry < 5 && appRunning; retry++) {
            readBuffer.clear();
            res = curl_easy_perform(curl);
            long http_code = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
            if (res == CURLE_OK && http_code == 200 && readBuffer.length() > 50) break;
            // Wait in small increments so appRunning can cut the loop short
            for (int w = 0; w < 20 && appRunning; w++) svcSleepThread(100000000ull);
        }
        
        long final_http_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &final_http_code);
        curl_easy_cleanup(curl);

        if (res == CURLE_OK && final_http_code == 200 && readBuffer.length() > 50) {
            downloaded = true;
            isOfflineMode = false;
            { std::lock_guard<std::mutex> lk(splashMutex); splashStatusText = "Arşiv yükleniyor..."; }
            splashProgress = 0.6f;
            FILE* fp = fopen("sdmc:/YamaNX_yamalar.txt", "wb");
            if (fp) { fwrite(readBuffer.c_str(), 1, readBuffer.size(), fp); fclose(fp); }
        } else {
            isOfflineMode = true;
        }
    } else {
        isOfflineMode = true;
    }

    if (!downloaded) {
        { std::lock_guard<std::mutex> lk(splashMutex); splashStatusText = "Çevrimdışı arşiv yükleniyor..."; }
        splashProgress = 0.5f;
        FILE* fp = fopen("sdmc:/YamaNX_yamalar.txt", "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END);
            size_t size = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            readBuffer.resize(size);
            fread(&readBuffer[0], 1, size, fp);
            fclose(fp);
        }
    }

    size_t pos = 0;
    std::string token, delimiter = "\n";
    if (!readBuffer.empty() && readBuffer.back() != '\n') readBuffer += '\n';
    while ((pos = readBuffer.find(delimiter)) != std::string::npos) {
        token = readBuffer.substr(0, pos);
        readBuffer.erase(0, pos + delimiter.length());
        // Split line by '|'
        std::vector<std::string> parts;
        size_t last = 0, next = 0;
        while ((next = token.find('|', last)) != std::string::npos) {
            parts.push_back(token.substr(last, next - last));
            last = next + 1;
        }
        parts.push_back(token.substr(last));

        // Trim \r from last part if any
        if (!parts.empty() && !parts.back().empty() && parts.back().back() == '\r') {
            parts.back().pop_back();
        }

        if (parts.size() >= 3) {
            Patch p;
            p.name = parts[0];
            p.title_id = parts[1];
            p.url = parts[2];
            p.yapimci = "";
            p.patch_version = "";
            p.size = "Bilinmiyor";

            auto isSizeString = [](const std::string& s) {
                std::string up = s;
                std::transform(up.begin(), up.end(), up.begin(), ::toupper);
                return (up.find("MB") != std::string::npos || 
                        up.find("GB") != std::string::npos || 
                        up.find("KB") != std::string::npos ||
                        up.find(" B") != std::string::npos);
            };

            if (parts.size() >= 6) {
                p.yapimci = parts[3];
                p.patch_version = parts[4];
                p.size = parts[5];
                if (parts.size() >= 7) {
                    auto trimStr = [](const std::string& s) {
                        size_t a = s.find_first_not_of(" \t\r\n");
                        size_t b = s.find_last_not_of(" \t\r\n");
                        return (a == std::string::npos) ? std::string("") : s.substr(a, b - a + 1);
                    };
                    std::string lastTrim = trimStr(parts.back());
                    std::string hashCand = lastTrim;
                    if (hashCand.rfind("sha256:", 0) == 0 || hashCand.rfind("SHA256:", 0) == 0) hashCand = hashCand.substr(7);
                    size_t descEnd = parts.size();
                    if (isHex64(hashCand)) {
                        std::transform(hashCand.begin(), hashCand.end(), hashCand.begin(), ::tolower);
                        p.sha256 = hashCand;
                        descEnd = parts.size() - 1;
                    }
                    if (descEnd > 6) {
                        std::string desc = parts[6];
                        for (size_t di = 7; di < descEnd; di++) desc += "|" + parts[di];
                        p.description = trimStr(desc);
                    }
                }
            } else if (parts.size() == 5) {
                p.yapimci = parts[3];
                if (isSizeString(parts[4])) {
                    p.size = parts[4];
                    p.patch_version = "";
                } else {
                    p.patch_version = parts[4];
                    p.size = "Bilinmiyor";
                }
            } else if (parts.size() == 4) {
                if (isSizeString(parts[3])) {
                    p.size = parts[3];
                    p.yapimci = "";
                } else {
                    p.yapimci = parts[3];
                    p.size = "Bilinmiyor";
                }
            }

            p.title_id.erase(std::remove_if(p.title_id.begin(), p.title_id.end(), [](unsigned char c){ return !std::isalnum(c); }), p.title_id.end());
            std::transform(p.title_id.begin(), p.title_id.end(), p.title_id.begin(), ::toupper);
            p.is_installed = false;
            p.normalized_name = normalizeString(p.name);
            p.size_bytes = parseSizeToBytes(p.size);
            p.original_index = (int)all_patches.size();
            p.is_favorited = isFavorite(p.title_id);
            all_patches.push_back(p);
        }
    }
    std::sort(all_patches.begin(), all_patches.end(), [](const Patch& a, const Patch& b) {
        std::string n1 = a.name; std::transform(n1.begin(), n1.end(), n1.begin(), ::tolower);
        std::string n2 = b.name; std::transform(n2.begin(), n2.end(), n2.begin(), ::tolower);
        return n1 < n2;
    });

    { std::lock_guard<std::mutex> lk(splashMutex); splashStatusText = "Neredeyse hazır..."; }
    splashProgress = 0.85f;

    filterPatches();
    
    {
        std::lock_guard<std::mutex> lock(imageQueueMutex);
        g_allCoverQueue.clear();
        g_allCoverQueue.reserve(all_patches.size());
        for (const auto& p : all_patches) {
            g_allCoverQueue.push_back(p.title_id);
        }
    }
}

// --- Community Ratings & Reviews State (Read-Only from Firebase RTDB) ---
static std::mutex g_communityMutex;
static std::map<std::string, std::map<std::string, int>> g_ratingsMap;
static std::map<std::string, std::pair<std::string, bool>> g_profilesMap;
static std::mutex g_reviewsMutex;
static std::condition_variable g_reviewsCv;
static std::string g_reviewsReqTid = "";
static std::string g_reviewsLoadedTid = "";
static bool g_reviewsLoading = false;
static bool g_reviewsError = false;
static std::atomic<bool> g_ratingsReady(false);
static std::vector<PatchReview> g_currentReviews;
static int g_reviewsScrollY = 0;
static Thread reviewsThread;
static char reviewsThreadStack[0x40000] __attribute__((aligned(0x1000)));

static int getCoverFailCount(const std::string& tid) {
    std::lock_guard<std::mutex> lk(imageReadyMutex);
    auto it = coverFailedCount.find(tid);
    return (it != coverFailedCount.end()) ? it->second : 0;
}

static void requestReviewsForPatch(const std::string& tid, bool forceRetry = false) {
    {
        std::lock_guard<std::mutex> lk(g_reviewsMutex);
        g_reviewsScrollY = 0;
        if (!forceRetry && g_reviewsLoadedTid == tid && !g_reviewsLoading && !g_reviewsError) return;
        g_reviewsReqTid = tid;
        g_reviewsLoading = true;
        g_reviewsError = false;
        g_currentReviews.clear();
    }
    g_reviewsCv.notify_one();
}

static void fetchCommunityStartup() {
    if (isOfflineMode) return;
    bool okR = false, okP = false;
    std::string rJson = Community::httpGet(std::string(Community::FB_DB_URL) + "/ratings.json", 5L, &okR);
    std::string pJson = Community::httpGet(std::string(Community::FB_DB_URL) + "/profiles.json", 5L, &okP);
    auto rMap = (!okR || rJson.empty()) ? std::map<std::string, std::map<std::string, int>>() : Community::parseRatings(rJson);
    auto pMap = (!okP || pJson.empty()) ? std::map<std::string, std::pair<std::string, bool>>() : Community::parseProfiles(pJson);
    {
        std::lock_guard<std::mutex> lk(g_communityMutex);
        if (!rMap.empty()) g_ratingsMap = std::move(rMap);
        if (!pMap.empty()) g_profilesMap = std::move(pMap);
    }
    if (!rMap.empty() || !pMap.empty()) {
        g_ratingsReady.store(true);
    }
}

static void reviewsWorkerFunc(void* arg) {
    // Load Firebase ratings/profiles asynchronously AFTER patch list opens so boot is never delayed (#9)
    while (isLoadingPatches && appRunning) {
        svcSleepThread(50000000ull);
    }
    if (appRunning && !isOfflineMode) {
        fetchCommunityStartup();
    }

    while (appRunning) {
        std::string tid;
        {
            std::unique_lock<std::mutex> lk(g_reviewsMutex);
            g_reviewsCv.wait(lk, [] { return !appRunning || !g_reviewsReqTid.empty(); });
            if (!appRunning) break;
            tid = g_reviewsReqTid;
            g_reviewsReqTid.clear();
        }
        bool fetchOk = false;
        std::string cJson = isOfflineMode ? "" : Community::httpGet(std::string(Community::FB_DB_URL) + "/comments/" + tid + ".json", 6L, &fetchOk);
        std::map<std::string, std::map<std::string, int>> rSnap;
        std::map<std::string, std::pair<std::string, bool>> pSnap;
        {
            std::lock_guard<std::mutex> clk(g_communityMutex);
            rSnap = g_ratingsMap;
            pSnap = g_profilesMap;
        }
        auto built = fetchOk ? Community::buildReviews(cJson, tid, rSnap, pSnap) : std::vector<PatchReview>();
        {
            std::lock_guard<std::mutex> lk(g_reviewsMutex);
            if (g_reviewsReqTid.empty()) {
                g_currentReviews = std::move(built);
                g_reviewsError = !fetchOk;
                g_reviewsLoadedTid = fetchOk ? tid : "";
                g_reviewsLoading = false;
            }
        }
    }
}

static void drawStarIcon(SDL_Renderer* ren, int cx, int cy, int outerR, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    Sint16 vx[10], vy[10];
    double innerR = outerR * 0.44;
    for (int k = 0; k < 10; k++) {
        double ang = (-90.0 + k * 36.0) * 3.14159265358979323846 / 180.0;
        double rad = (k % 2 == 0) ? (double)outerR : innerR;
        vx[k] = (Sint16)(cx + (int)std::round(std::cos(ang) * rad));
        vy[k] = (Sint16)(cy + (int)std::round(std::sin(ang) * rad));
    }
    filledPolygonRGBA(ren, vx, vy, 10, r, g, b, a);
}

void patchFetcherFunc(void* arg) {
    fetchPatches("https://gist.githubusercontent.com/sertay1/fd1ba783e1b1c57ddb0c11e2e6bf1ea7/raw/yamalar.txt");
    { std::lock_guard<std::mutex> lk(splashMutex); splashStatusText = "Cihazdaki oyunlar taranıyor..."; }
    refreshInstallStatus();
    filterPatches(); // Rozetler: install durumu güncellendikten sonra listeyi yenile
    { std::lock_guard<std::mutex> lk(splashMutex); splashStatusText = "Hoş geldiniz!"; }
    splashProgress = 1.0f;
    svcSleepThread(350000000ull);
    isLoadingPatches = false;
}

void imageDownloaderFunc(void* arg) {
    while (isLoadingPatches && appRunning) {
        svcSleepThread(100000000ull);
    }
    if (appRunning && !isOfflineMode) {
        updateQRCodes();
    }

    std::vector<std::string> sources = {"GITHUB", "US", "EN", "EU", "JA"};
    while (appRunning) {
        // Ana iş parçacığında GPU'ya yüklenmeyi bekleyen çok fazla kapak varsa kilidi bırakıp bekle (#7)
        bool queueFull = false;
        {
            std::lock_guard<std::mutex> rlock(imageReadyMutex);
            queueFull = (readyCovers.size() >= 8);
        }
        if (queueFull) {
            svcSleepThread(20000000ull); // 20ms bekle
            continue;
        }

        std::string targetTitleId = "";
        bool isPriority = false;
        {
            std::lock_guard<std::mutex> lock(imageQueueMutex);
            if (!imageDownloadQueue.empty()) {
                targetTitleId = imageDownloadQueue.front();
                imageDownloadQueue.pop_front();
                isPriority = true;
            } else if (!g_allCoverQueue.empty()) {
                targetTitleId = g_allCoverQueue.back();
                g_allCoverQueue.pop_back();
                isPriority = false;
            }
        }

        if (targetTitleId.empty()) {
            svcSleepThread(50000000ull); // 50ms bekle
            continue;
        }

        // Başarısızlık sayısı 3 veya üzeriyse atla
        {
            std::lock_guard<std::mutex> rlock(imageReadyMutex);
            if (coverFailedCount.find(targetTitleId) != coverFailedCount.end() && coverFailedCount[targetTitleId] >= 3) {
                continue;
            }
        }

        std::string sdPath = "sdmc:/YamaNX_Covers/" + targetTitleId + ".jpg";
        SDL_Surface* surf = nullptr;

        // 1. Önce SD kartta mevcut mu kontrol et ve arka planda Surface olarak çöz
        struct stat st;
        if (stat(sdPath.c_str(), &st) == 0 && st.st_size > 2000) {
            surf = IMG_Load(sdPath.c_str());
        }

        // 2. SD kartta yoksa veya bozuksa internetten indir
        if (!surf && !isOfflineMode) {
            CURL *curl = curl_easy_init();
            if (curl) {
                std::vector<uint8_t> buffer;
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteMemoryCallback);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
                applySecureTls(curl);
                curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
                curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT, 6L);

                for (const auto& source : sources) {
                    buffer.clear();
                    std::string url;
                    if (source == "GITHUB") url = "https://raw.githubusercontent.com/sertay1/YamaNX-Covers/main/" + targetTitleId + ".jpg";
                    else url = "https://art.gametdb.com/switch/coverm/" + source + "/" + targetTitleId + ".jpg";

                    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
                    CURLcode res = curl_easy_perform(curl);
                    if (res == CURLE_OK && buffer.size() > 2000) {
                        mkdir("sdmc:/YamaNX_Covers", 0777);
                        FILE* out = fopen(sdPath.c_str(), "wb");
                        if (out) { fwrite(buffer.data(), 1, buffer.size(), out); fclose(out); }

                        SDL_RWops* rw = SDL_RWFromMem(buffer.data(), (int)buffer.size());
                        if (rw) {
                            surf = IMG_Load_RW(rw, 1);
                        }
                        break;
                    }
                }
                curl_easy_cleanup(curl);
            }
        }

        // 3. Sonucu ana iş parçacığı için kuyruğa ekle
        {
            std::lock_guard<std::mutex> lock(imageReadyMutex);
            if (surf) {
                readyCovers.push_back({ targetTitleId, surf });
            } else {
                coverFailedCount[targetTitleId]++;
            }
        }

        // Arka plan indirimi ise SD kartı ve CPU'yu boğmamak için kısa bir bekleme yap
        if (!isPriority) {
            svcSleepThread(15000000ull); // 15ms
        }
    }
}

// sizeWorkerFunc: Boyut artık Gist'ten |X MB formatıyla okunduğu için bu thread kaldırıldı.

int xferinfo(void *p, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
    if (cancelDownload) return 1;
    if (dltotal > 0) downloadProgress = (int)((dlnow * 95) / dltotal);
    setDownloadStatus("Yama indiriliyor...");
    return 0;
}

alignas(0x1000) char g_dl_iobuf[512 * 1024];
alignas(0x1000) char g_ext_iobuf[512 * 1024];

struct DownloadContext {
    FILE* current_fp = nullptr;
    int chunk_index = 0;
    size_t current_chunk_size = 0;
    bool writeError = false;
    bool hashActive = false;
    mbedtls_sha256_context shaCtx;
    const size_t CHUNK_LIMIT = 2000000000ULL; // ~2 GB limit per chunk

    DownloadContext() {
        mbedtls_sha256_init(&shaCtx);
    }
    ~DownloadContext() {
        close();
        mbedtls_sha256_free(&shaCtx);
    }

    void resetHash(bool enable) {
        hashActive = enable;
        if (hashActive) mbedtls_sha256_starts_ret(&shaCtx, 0);
    }

    std::string finishHashHex() {
        if (!hashActive) return "";
        unsigned char digest[32];
        mbedtls_sha256_finish_ret(&shaCtx, digest);
        hashActive = false;
        static const char* hex = "0123456789abcdef";
        std::string out(64, '0');
        for (int i = 0; i < 32; i++) {
            out[i * 2]     = hex[(digest[i] >> 4) & 0xF];
            out[i * 2 + 1] = hex[digest[i] & 0xF];
        }
        return out;
    }

    bool write(const uint8_t* data, size_t size) {
        if (writeError) return false;
        if (!current_fp) {
            char path[256];
            sprintf(path, "sdmc:/YamaNX_temp.z%02d", chunk_index);
            current_fp = fopen(path, "wb");
            if (!current_fp) { writeError = true; return false; }
            std::setvbuf(current_fp, g_dl_iobuf, _IOFBF, sizeof(g_dl_iobuf));
        }

        if (hashActive && size > 0) {
            mbedtls_sha256_update_ret(&shaCtx, data, size);
        }

        if (current_chunk_size + size > CHUNK_LIMIT) {
            size_t first_part = CHUNK_LIMIT - current_chunk_size;
            if (first_part > 0 && fwrite(data, 1, first_part, current_fp) != first_part) {
                writeError = true; return false;
            }
            if (fclose(current_fp) != 0) { current_fp = nullptr; writeError = true; return false; }
            current_fp = nullptr;
            chunk_index++;
            char path[256];
            sprintf(path, "sdmc:/YamaNX_temp.z%02d", chunk_index);
            current_fp = fopen(path, "wb");
            if (!current_fp) { writeError = true; return false; }
            std::setvbuf(current_fp, g_dl_iobuf, _IOFBF, sizeof(g_dl_iobuf));

            size_t second_part = size - first_part;
            if (second_part > 0 && fwrite(data + first_part, 1, second_part, current_fp) != second_part) {
                writeError = true; return false;
            }
            current_chunk_size = second_part;
        } else {
            if (size > 0 && fwrite(data, 1, size, current_fp) != size) {
                writeError = true; return false;
            }
            current_chunk_size += size;
        }
        return true;
    }

    bool close() {
        if (current_fp) {
            bool ok = (fflush(current_fp) == 0 && !ferror(current_fp));
            if (fclose(current_fp) != 0) ok = false;
            current_fp = nullptr;
            if (!ok) writeError = true;
            return ok;
        }
        return !writeError;
    }
};

size_t curl_chunk_write_cb(void *contents, size_t size, size_t nmemb, void *userp) {
    DownloadContext* ctx = (DownloadContext*)userp;
    size_t realsize = size * nmemb;
    if (cancelDownload) return 0;
    if (!ctx->write((const uint8_t*)contents, realsize)) return 0;
    return realsize;
}

struct ExtractContext {
    int current_chunk_index = -1;
    FILE* current_fp = nullptr;
    int max_chunk_index = 0;
    la_int64_t total_size = 0;
    la_int64_t current_offset = 0;
    std::vector<la_int64_t> chunk_sizes;
    uint8_t* temp_buf = nullptr;

    ExtractContext() {
        temp_buf = new uint8_t[131072];
    }
    
    ~ExtractContext() {
        if (temp_buf) { delete[] temp_buf; temp_buf = nullptr; }
        if (current_fp) { fclose(current_fp); current_fp = nullptr; }
    }

    bool init(int max_idx) {
        max_chunk_index = max_idx;
        total_size = 0;
        for (int i = 0; i <= max_idx; i++) {
            char path[256];
            sprintf(path, "sdmc:/YamaNX_temp.z%02d", i);
            struct stat st;
            if (stat(path, &st) == 0) {
                chunk_sizes.push_back(st.st_size);
                total_size += st.st_size;
            } else {
                return false;
            }
        }
        return open_chunk(0);
    }

    bool open_chunk(int index) {
        if (current_fp) { fclose(current_fp); current_fp = nullptr; }
        char path[256];
        sprintf(path, "sdmc:/YamaNX_temp.z%02d", index);
        current_fp = fopen(path, "rb");
        if (current_fp) {
            std::setvbuf(current_fp, g_dl_iobuf, _IOFBF, sizeof(g_dl_iobuf));
            current_chunk_index = index;
            return true;
        }
        return false;
    }
};

ssize_t chunk_read_cb(struct archive *a, void *client_data, const void **buff) {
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

la_int64_t chunk_seek_cb(struct archive *a, void *client_data, la_int64_t offset, int whence) {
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

int chunk_close_cb(struct archive *a, void *client_data) {
    ExtractContext* ctx = (ExtractContext*)client_data;
    if (ctx->current_fp) { fclose(ctx->current_fp); ctx->current_fp = nullptr; }
    return ARCHIVE_OK;
}

bool extractZip(Patch& p, ExtractContext& ctx, const std::string& dest_dir, std::vector<std::string>& installedFiles, std::string& errorReason) {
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
    // the selected game's Title ID (e.g. EU vs US region), redirect it to p.title_id (#5).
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
            while (archive_read_next_header(scan, &se) == ARCHIVE_OK) {
                std::string cf = archive_entry_pathname(se);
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
            if (foundTids.size() == 1 && *foundTids.begin() != p.title_id) {
                redirectFromTid = *foundTids.begin();
            }
            archive_read_close(scan);
        }
        archive_read_free(scan);

        // Gerçek açılmış boyuta göre alan kontrolü; üzerine yazılacak eski yama dosyaları yer kazandırır
        uint64_t reusableBytes = 0;
        FILE* oldManifest = fopen(("sdmc:/atmosphere/contents/" + p.title_id + "/YamaNX_manifest.txt").c_str(), "r");
        if (oldManifest) {
            char line[1024];
            while (fgets(line, sizeof(line), oldManifest)) {
                line[strcspn(line, "\r\n")] = '\0';
                struct stat fst;
                if (line[0] && stat(line, &fst) == 0) reusableBytes += (uint64_t)fst.st_size;
            }
            fclose(oldManifest);
        }
        uint64_t freeBytes = getSdFreeBytes();
        uint64_t needBytes = (unpackedBytes > reusableBytes ? unpackedBytes - reusableBytes : 0) + 16ULL * 1024ULL * 1024ULL;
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

    while ((ret = archive_read_next_header(a, &entry)) == ARCHIVE_OK) {
        if (cancelDownload) break;
        std::string currentFile = archive_entry_pathname(entry);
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
                relPath = "YamaNX_" + p.title_id + "/" + relPath;
            }
            newPath = "sdmc:/atmosphere/exefs_patches/" + relPath;
        } else {
            std::string matchedTidUpper;
            size_t tidEndSlash = std::string::npos;
            if (!findTitleIdSeg(currentFile, matchedTidUpper, tidEndSlash)) {
                archive_read_data_skip(a);
                continue;
            }

            // Single different-region Title ID redirect (#5)
            if (!redirectFromTid.empty() && matchedTidUpper == redirectFromTid) {
                matchedTidUpper = p.title_id;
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

            newPath = dest_dir + "/" + matchedTidUpper + "/" + relPath;
        }

        // Final boundary verification (#3)
        if (newPath.rfind("sdmc:/atmosphere/contents/", 0) != 0 &&
            newPath.rfind("sdmc:/atmosphere/exefs_patches/", 0) != 0) {
            had_error = true;
            errorReason = "Güvenlik hatası: Hedef klasör dışına yazma engellendi!";
            archive_read_data_skip(a);
            break;
        }

        // Üst klasörleri oluştur
        size_t lastSlash = newPath.find_last_of('/');
        if (lastSlash != std::string::npos) {
            std::string dirPath = newPath.substr(0, lastSlash);
            size_t pos = 0;
            while ((pos = dirPath.find('/', pos + 1)) != std::string::npos) {
                mkdir(dirPath.substr(0, pos).c_str(), 0777);
            }
            mkdir(dirPath.c_str(), 0777);
        }

        // Dosyayı manuel fopen/fwrite ile yaz (FAT32 uyumlu)
        FILE* outFp = fopen(newPath.c_str(), "wb");
        if (!outFp) {
            archive_read_data_skip(a);
            had_error = true;
            errorReason = "Dosya yazılamadı: " + relPath;
            break;
        }
        // Yazmadan önce listeye ekle: hata olursa yarım kalan dosya da temizlensin
        installedFiles.push_back(newPath);
        std::setvbuf(outFp, g_ext_iobuf, _IOFBF, sizeof(g_ext_iobuf));

        const void *buff;
        size_t size;
        la_int64_t offset;
        bool fileError = false;

        for (;;) {
            if (cancelDownload) break;
            int r = archive_read_data_block(a, &buff, &size, &offset);
            if (r == ARCHIVE_EOF) break;
            if (r < ARCHIVE_WARN) { 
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
            setDownloadStatus("Çıkartılıyor ve Switch'e kuruluyor...");
        }

        // Kart dolduğunda son veriler ancak kapatırken yazılır; o hata da yakalanmalı
        if (fclose(outFp) != 0 && !fileError) {
            fileError = true;
            errorReason = "Hafıza/SD Kart dolu veya yazılamıyor";
        }

        if (fileError) { had_error = true; break; }
    }

    if (ret < ARCHIVE_WARN && ret != ARCHIVE_EOF) {
        had_error = true;
        if (errorReason.empty()) {
            const char* err = archive_error_string(a);
            errorReason = err ? err : "Bilinmeyen Zip Hatası";
        }
    }
    
    if (!had_error && installedFiles.empty()) {
        had_error = true;
        errorReason = "Arşiv içinde uygun oyun klasörü (Title ID) bulunamadı!";
    }

    archive_read_close(a);
    archive_read_free(a);
    return !cancelDownload && !had_error;
}


void downloadThreadFunc(void* arg) {
    Patch p = *(Patch*)arg;
    downloadProgress = 0;
    setDownloadStatus("Başlatılıyor...");
    appletSetMediaPlaybackState(true);
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);

    // Clean up old chunks if they exist
    for (int i=0; i<10; i++) {
        char path[256]; sprintf(path, "sdmc:/YamaNX_temp.z%02d", i);
        remove(path);
    }

    // Free space check BEFORE downloading (#54: zip + extracted coexist -> need ~2x + 16MB margin)
    {
        uint64_t freeB = getSdFreeBytes();
        uint64_t needB = (p.size_bytes > 0) ? (p.size_bytes * 2ULL + 16ULL * 1024ULL * 1024ULL) : (32ULL * 1024ULL * 1024ULL);
        if (freeB > 0 && freeB < needB) {
            unsigned long needMB = (unsigned long)((needB + 1048575ULL) / 1048576ULL);
            unsigned long freeMB = (unsigned long)(freeB / 1048576ULL);
            setDownloadStatus("HATA: Yetersiz SD alanı (" + std::to_string(freeMB) + " MB boş, ~" + std::to_string(needMB) + " MB gerekli)");
            appletSetMediaPlaybackState(false);
            appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
            isDownloading = false;
            return;
        }
    }

    DownloadContext dlCtx;
    CURLcode res = CURLE_FAILED_INIT;
    long http_code = 0;

    CURL *curl = curl_easy_init();
    if (curl) {
        for (int retry = 0; retry < 4 && !cancelDownload; retry++) {
            if (retry > 0) {
                setDownloadStatus("Bağlantı koptu, yeniden deneniyor (" + std::to_string(retry) + "/3)...");
                svcSleepThread(3000000000ull); // 3s wait
                dlCtx.close();
                for (int i=0; i<=dlCtx.chunk_index; i++) {
                    char path[256]; sprintf(path, "sdmc:/YamaNX_temp.z%02d", i); remove(path);
                }
                dlCtx.chunk_index = 0;
                dlCtx.current_chunk_size = 0;
                dlCtx.writeError = false;
                downloadProgress = 0;
            }
            dlCtx.resetHash(!p.sha256.empty());

            curl_easy_setopt(curl, CURLOPT_URL, p.url.c_str());
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_chunk_write_cb);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &dlCtx);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferinfo);
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            applySecureTls(curl);
            curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 262144L); // 256 KB receive buffer

            // Hang prevention
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 50L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 20L);

            res = curl_easy_perform(curl);
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

            if (dlCtx.writeError) break; // Do not retry when SD card is full!
            if (res == CURLE_OK && http_code < 400 && !cancelDownload) {
                break;
            }
        }
        curl_easy_cleanup(curl);
    }

    bool closeOk = dlCtx.close();
    bool diskFull = dlCtx.writeError || !closeOk;

        if (cancelDownload) {
            for (int i=0; i<=dlCtx.chunk_index; i++) {
                char path[256]; sprintf(path, "sdmc:/YamaNX_temp.z%02d", i); remove(path);
            }
            setDownloadStatus("İptal Edildi!");
        } else if (diskFull) {
            for (int i=0; i<=dlCtx.chunk_index; i++) {
                char path[256]; sprintf(path, "sdmc:/YamaNX_temp.z%02d", i); remove(path);
            }
            setDownloadStatus("HATA: SD kart dolu veya dosyaya yazılamadı!");
        } else if (res == CURLE_OK && http_code < 400) {
            // Optional SHA-256 verification when hash is provided in patch list (#35)
            if (!p.sha256.empty()) {
                std::string gotHash = dlCtx.finishHashHex();
                if (gotHash != p.sha256) {
                    for (int i=0; i<=dlCtx.chunk_index; i++) {
                        char path[256]; sprintf(path, "sdmc:/YamaNX_temp.z%02d", i); remove(path);
                    }
                    setDownloadStatus("HATA: Dosya bütünlüğü (SHA-256) doğrulanamadı!");
                    appletSetMediaPlaybackState(false);
                    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
                    isDownloading = false;
                    return;
                }
            }

            mkdir("sdmc:/atmosphere", 0777);
            mkdir("sdmc:/atmosphere/contents", 0777);
            setDownloadStatus("Zipten çıkartılıyor...");

            ExtractContext exCtx;
            if (exCtx.init(dlCtx.chunk_index)) {
                std::vector<std::string> installedFiles;
                std::string extractError = "Bilinmeyen hata";
                bool extracted = extractZip(p, exCtx, "sdmc:/atmosphere/contents", installedFiles, extractError);

                // Cleanup chunks
                for (int i=0; i<=dlCtx.chunk_index; i++) {
                    char path[256]; sprintf(path, "sdmc:/YamaNX_temp.z%02d", i); remove(path);
                }

                if (cancelDownload) {
                    cleanupInstalledFilesOnly(installedFiles);
                    setDownloadStatus("İptal Edildi!");
                } else if (extracted) {
                    std::string titleContentDir = "sdmc:/atmosphere/contents/" + p.title_id;
                    mkdir(titleContentDir.c_str(), 0777);
                    std::string manifestPath = titleContentDir + "/YamaNX_manifest.txt";
                    FILE* sig = fopen(manifestPath.c_str(), "w");
                    if (sig) {
                        for (const auto& f : installedFiles)
                            fprintf(sig, "%s\n", f.c_str());
                        fclose(sig);
                    }
                    setDownloadStatus("Tamamlandı!");
                    downloadProgress = 100;
                } else {
                    cleanupInstalledFilesOnly(installedFiles);
                    setDownloadStatus("HATA: " + extractError);
                }
            } else {
                setDownloadStatus("HATA: Okuma başlatılamadı!");
            }
        } else {
            for (int i=0; i<=dlCtx.chunk_index; i++) {
                char path[256]; sprintf(path, "sdmc:/YamaNX_temp.z%02d", i); remove(path);
            }
            setDownloadStatus("HATA: Bağlantı veya İndirme sorunu!");
        }

    appletSetMediaPlaybackState(false);
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    isDownloading = false;
}


// --- UI Rendering ---
struct TextCacheKey {
    std::string text;
    Uint32 color;
    TTF_Font* font;
    bool operator<(const TextCacheKey& o) const {
        if (font != o.font) return font < o.font;
        if (color != o.color) return color < o.color;
        return text < o.text;
    }
};

std::map<TextCacheKey, std::vector<std::pair<SDL_Texture*, SDL_Rect>>> textCache;

int drawText(const char* text, int x, int y, SDL_Color color, TTF_Font* f) {
    if (!text || text[0] == '\0' || !f) return y;
    
    Uint32 colHash = (color.r << 24) | (color.g << 16) | (color.b << 8) | color.a;
    TextCacheKey key = {std::string(text), colHash, f};
    
    if (textCache.find(key) == textCache.end()) {
        // Tüm cache'i silmek yerine eski yarısını temizle (stutter önleme)
        if (textCache.size() > 2000) {
            int toDelete = (int)textCache.size() / 2;
            auto it = textCache.begin();
            for (int d = 0; d < toDelete && it != textCache.end(); d++) {
                for (auto& tex : it->second) if (tex.first) SDL_DestroyTexture(tex.first);
                it = textCache.erase(it);
            }
        }
        
        std::vector<std::pair<SDL_Texture*, SDL_Rect>> cachedLines;
        std::string str(text); std::vector<std::string> lines; size_t pos = 0;
        while ((pos = str.find('\n')) != std::string::npos) { lines.push_back(str.substr(0, pos)); str.erase(0, pos + 1); }
        lines.push_back(str);
        
        for (const auto& line : lines) {
            if(line.empty()) { 
                cachedLines.push_back({nullptr, {0, TTF_FontHeight(f), 0, 0}});
                continue; 
            }
            SDL_Surface* surface = TTF_RenderUTF8_Blended(f, line.c_str(), color);
            if (surface) {
                SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
                cachedLines.push_back({texture, {0, surface->h, surface->w, surface->h}});
                SDL_FreeSurface(surface);
            }
        }
        textCache[key] = cachedLines;
    }
    
    int currentY = y;
    for (auto& item : textCache[key]) {
        if (item.first) {
            SDL_Rect dest = { x, currentY, item.second.w, item.second.h };
            SDL_RenderCopy(renderer, item.first, NULL, &dest);
        }
        currentY += item.second.y;
    }
    return currentY;
}

int drawTextCentered(const char* text, int centerX, int y, SDL_Color color, TTF_Font* f) {
    if (!text || text[0] == '\0' || !f) return y;
    Uint32 colHash = (color.r << 24) | (color.g << 16) | (color.b << 8) | color.a;
    TextCacheKey key = {std::string(text), colHash, f};
    // Ensure cached (reuse drawText's cache-building path)
    if (textCache.find(key) == textCache.end())
        drawText(text, -9999, -9999, color, f);
    int currentY = y;
    for (auto& item : textCache[key]) {
        if (item.first) {
            SDL_Rect dest = { centerX - item.second.w / 2, currentY, item.second.w, item.second.h };
            SDL_RenderCopy(renderer, item.first, NULL, &dest);
        }
        currentY += item.second.y;
    }
    return currentY;
}


std::string callKeyboard() {
    SwkbdConfig kbd; char out_string[256] = {0};
    Result rc = swkbdCreate(&kbd, 0);
    if (R_SUCCEEDED(rc)) {
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetGuideText(&kbd, "Aramak istediğiniz oyunu yazın");
        swkbdConfigSetInitialText(&kbd, searchQuery.c_str());
        swkbdShow(&kbd, out_string, sizeof(out_string));
        swkbdClose(&kbd);
    }
    return std::string(out_string);
}

static std::string truncateUtf8ToWidth(const std::string& text, TTF_Font* f, int maxW) {
    if (text.empty() || !f || maxW <= 0) return text;
    int w = 0, h = 0;
    TTF_SizeUTF8(f, text.c_str(), &w, &h);
    if (w <= maxW) return text;
    int ellW = 0, ellH = 0;
    TTF_SizeUTF8(f, "...", &ellW, &ellH);
    int limitW = maxW - ellW;
    if (limitW <= 0) return "...";
    size_t cut = 0, lastGood = 0;
    while (cut < text.size()) {
        size_t nxt = utf8Next(text, cut);
        std::string sub = text.substr(0, nxt);
        TTF_SizeUTF8(f, sub.c_str(), &w, &h);
        if (w > limitW) break;
        lastGood = nxt;
        cut = nxt;
    }
    while (lastGood > 0 && text[lastGood - 1] == ' ') lastGood--;
    return text.substr(0, lastGood) + "...";
}

static void drawTextMidCentered(const char* text, int cx, int cy, SDL_Color col, TTF_Font* f) {
    if (!text || text[0] == '\0' || !f) return;
    int tw = 0, th = 0;
    TTF_SizeUTF8(f, text, &tw, &th);
    drawTextCentered(text, cx, cy - th / 2, col, f);
}

static void drawTextMidLeft(const char* text, int x, int cy, SDL_Color col, TTF_Font* f) {
    if (!text || text[0] == '\0' || !f) return;
    int tw = 0, th = 0;
    TTF_SizeUTF8(f, text, &tw, &th);
    drawText(text, x, cy - th / 2, col, f);
}

// Converts common review emojis to clean readable symbols and removes unsupported 4-byte emoji glyphs
// so Switch TTF never renders ugly missing-character square boxes!
static std::string sanitizeReviewText(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        unsigned char c = (unsigned char)input[i];
        uint32_t cp = 0;
        size_t len = 1;
        if (c < 0x80) {
            cp = c; len = 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < input.size()) {
            cp = ((uint32_t)(c & 0x1F) << 6) | ((unsigned char)input[i + 1] & 0x3F);
            len = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < input.size()) {
            cp = ((uint32_t)(c & 0x0F) << 12) | (((unsigned char)input[i + 1] & 0x3F) << 6) | ((unsigned char)input[i + 2] & 0x3F);
            len = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < input.size()) {
            cp = ((uint32_t)(c & 0x07) << 18) | (((unsigned char)input[i + 1] & 0x3F) << 12) |
                 (((unsigned char)input[i + 2] & 0x3F) << 6) | ((unsigned char)input[i + 3] & 0x3F);
            len = 4;
        } else {
            i++; continue;
        }

        // Skip zero-width joiners, variation selectors & skin tone modifiers
        if (cp == 0xFE0F || cp == 0xFE0E || cp == 0x200D || (cp >= 0x1F3FB && cp <= 0x1F3FF)) {
            i += len; continue;
        }

        // Map popular review emojis cleanly
        if (cp == 0x1F602 || cp == 0x1F923 || cp == 0x1F606 || cp == 0x1F604) { out += ":D"; i += len; continue; }
        if (cp == 0x1F60A || cp == 0x1F642 || cp == 0x1F601 || cp == 0x1F603 || cp == 0x1F600) { out += ":)"; i += len; continue; }
        if (cp == 0x1F609) { out += ";)"; i += len; continue; }
        if (cp == 0x1F622 || cp == 0x1F62D || cp == 0x1F61E || cp == 0x1F641) { out += ":("; i += len; continue; }
        if (cp == 0x2764 || cp == 0x1F496 || cp == 0x1F495 || cp == 0x1F5A4 || cp == 0x1F9E1 || cp == 0x1F499 || cp == 0x1F49A || cp == 0x1F60D || cp == 0x1F970) { out += "<3"; i += len; continue; }
        if (cp == 0x1F44D) { out += "(+1)"; i += len; continue; }
        if (cp == 0x1F44E) { out += "(-1)"; i += len; continue; }
        if (cp == 0x1F525 || cp == 0x2B50 || cp == 0x1F31F || cp == 0x2728) { out += "*"; i += len; continue; }
        if (cp == 0x1F44F) { out += "(Alkış)"; i += len; continue; }
        if (cp == 0x1F64F) { out += "(Teşekkür)"; i += len; continue; }
        if (cp == 0x2705 || cp == 0x2714) { out += "(OK)"; i += len; continue; }
        if (cp == 0x274C) { out += "(X)"; i += len; continue; }

        // Strip any remaining unsupported pictographs / symbols outside standard Latin/Turkish TTF coverage
        if (cp >= 0x1F000 || (cp >= 0x2600 && cp <= 0x27BF) || (cp >= 0x2300 && cp <= 0x23FF)) {
            i += len; continue;
        }

        out.append(input, i, len);
        i += len;
    }
    // Trim extra spaces left by stripped emojis
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out;
}

static void getNavTabRect(int idx, int& outX, int& outW) {
    // Generous, non-crowded nav tabs (x=260..806 inside 220..848 pill track, giving BIG 182x68 logo full room!)
    static const int tabX[6] = { 260, 342, 406, 502, 618, 720 };
    static const int tabW[6] = {  78,  60,  92, 112,  98,  86 };
    if (idx < 0) idx = 0;
    if (idx > 5) idx = 5;
    outX = tabX[idx];
    outW = tabW[idx];
}

static void pickRandomMoodBackdrop() {
    if (!g_bgCurIsMood) {
        g_bgPrevTid = g_bgCurTid;
        g_bgPrevIsMood = false;
    } else {
        g_bgPrevMood = g_bgCurMood;
        g_bgPrevIsMood = true;
    }
    int nextMood = (g_bgCurMood + 1 + (rand() % 5)) % 6;
    g_bgCurMood = nextMood;
    g_bgCurIsMood = true;
    g_bgFade = 0.0f;
}

static void pollBatteryAndClock() {
    Uint32 nowMs = SDL_GetTicks();
    if (g_lastBatteryPoll != 0 && (nowMs - g_lastBatteryPoll) < 2000) return;
    g_lastBatteryPoll = nowMs;

    if (g_psmInitialized) {
        u32 pct = 100;
        if (R_SUCCEEDED(psmGetBatteryChargePercentage(&pct))) {
            if (pct > 100) pct = 100;
            g_batteryPct = pct;
        }
        PsmChargerType ct = PsmChargerType_Unconnected;
        if (R_SUCCEEDED(psmGetChargerType(&ct))) {
            g_batteryCharging = (ct != PsmChargerType_Unconnected);
        }
    }
    time_t nowSec = time(NULL);
    struct tm* lt = localtime(&nowSec);
    if (lt) {
        snprintf(g_clockBuf, sizeof(g_clockBuf), "%02d:%02d", lt->tm_hour, lt->tm_min);
    }
}

static void drawMagnifierIcon(int cx, int cy, Uint8 r, Uint8 g, Uint8 b) {
    aacircleRGBA(renderer, cx - 2, cy - 2, 5, r, g, b, 255);
    circleRGBA(renderer, cx - 2, cy - 2, 4, r, g, b, 255);
    thickLineRGBA(renderer, cx + 2, cy + 2, cx + 6, cy + 6, 2, r, g, b, 255);
}

static void drawCheckmark(int cx, int cy, Uint8 r, Uint8 g, Uint8 b) {
    thickLineRGBA(renderer, cx - 5, cy, cx - 1, cy + 4, 2, r, g, b, 255);
    thickLineRGBA(renderer, cx - 1, cy + 4, cx + 5, cy - 3, 2, r, g, b, 255);
}

// HTML-exact AA Joy-Con keycap badge (with optional soft dark drop shadow for buttons like "İndir (A)")
static int drawJoyConKey(int x, int centerY, const char* key, bool rectStyle = false, int sz = 22, bool withShadow = false) {
    TTF_Font* kf = fontBoldTiny ? fontBoldTiny : fontSmall;
    int kw = 0, kh = 0;
    if (kf) TTF_SizeUTF8(kf, key, &kw, &kh);
    int w = rectStyle ? std::max(sz, kw + 12) : std::max(sz, kw + 10);
    int h = sz;
    int rad = rectStyle ? 6 : (h / 2);
    int y = centerY - h / 2;
    if (withShadow) {
        UiGfx::drawAAGlow(renderer, x, y + 2, w, h, 7, 0, 0, 0, 145);
    }
    UiGfx::drawAARoundedBox(renderer, x, y, w, h, rad, 255, 255, 255, withShadow ? 50 : 36);
    UiGfx::drawAARoundedBorder(renderer, x, y, w, h, rad, false, 255, 255, 255, withShadow ? 110 : 64);
    drawTextCentered(key, x + w / 2, centerY - kh / 2, {255, 255, 255, 255}, kf);
    return w;
}

// Draws right-aligned "[Key] Action" tag (used in bottom status bar)
static int drawJoyConTagRight(int rightX, int centerY, const char* key, const char* action, bool rectStyle = false) {
    TTF_Font* af = fontSmall ? fontSmall : fontTiny;
    TTF_Font* kf = fontBoldTiny ? fontBoldTiny : fontSmall;
    int aw = 0, ah = 0, kw = 0, kh = 0;
    if (af) TTF_SizeUTF8(af, action, &aw, &ah);
    if (kf) TTF_SizeUTF8(kf, key, &kw, &kh);
    int keyW = rectStyle ? std::max(22, kw + 12) : std::max(22, kw + 10);

    int actX = rightX - aw;
    drawText(action, actX, centerY - ah / 2, {168, 174, 198, 255}, af);
    int keyX = actX - 7 - keyW;
    drawJoyConKey(keyX, centerY, key, rectStyle, 22, false);
    return keyX - 16;
}

static void drawBatteryHud(int rightX, int centerY) {
    bool charging = g_batteryCharging;
    u32 pct = g_batteryPct;
    bool critical = (!charging && pct <= 20);
    bool low = (!charging && pct > 20 && pct <= 40);

    TTF_Font* hudFont = fontBoldSmall ? fontBoldSmall : fontSmall;

    // 100% HTML-exact minimal battery color (green >= 41% or charging, amber 21-40%, red <= 20%)
    Uint8 colR = 34, colG = 197, colB = 94;
    if (critical) {
        colR = 239; colG = 68; colB = 68;
    } else if (low) {
        colR = 245; colG = 158; colB = 11;
    }
    SDL_Color battCol = { colR, colG, colB, 255 };

    // 1) Percentage text right-aligned (exact HTML green "87%")
    char pctBuf[12];
    snprintf(pctBuf, sizeof(pctBuf), "%u%%", (unsigned)pct);
    int pw = 0, ph = 0;
    if (hudFont) TTF_SizeUTF8(hudFont, pctBuf, &pw, &ph);
    int pctX = rightX - pw;
    drawTextMidLeft(pctBuf, pctX, centerY, battCol, hudFont);

    // 2) Pixel-exact 1:1 24x13 HTML battery icon (ZERO 9-slice distortion!)
    const int bw = 24, bh = 13;
    int bx = pctX - bw - 7;
    int by = centerY - bh / 2;

    if (UiGfx::texBattFrame) {
        SDL_SetTextureColorMod(UiGfx::texBattFrame, colR, colG, colB);
        SDL_SetTextureAlphaMod(UiGfx::texBattFrame, 255);
        SDL_Rect fR = { bx, by, bw, bh };
        SDL_RenderCopy(renderer, UiGfx::texBattFrame, NULL, &fR);
    }

    // Inner clean solid fill bar (padded 3px inside the 24x13 frame -> max 18x7)
    int maxFillW = bw - 6;
    int curFillW = (int)((pct * (u32)maxFillW + 50) / 100);
    if (pct > 0 && curFillW < 2) curFillW = 2;
    if (curFillW > maxFillW) curFillW = maxFillW;
    if (curFillW > 0) {
        SDL_SetRenderDrawColor(renderer, colR, colG, colB, 255);
        SDL_Rect fillR = { bx + 3, by + 3, curFillW, bh - 6 };
        SDL_RenderFillRect(renderer, &fillR);
    }

    // Subtle tiny gold lightning bolt directly to the left of battery when charging
    int leftEdge = bx;
    if (charging) {
        int lx = bx - 7;
        int ly = centerY;
        Sint16 boltX[6] = {
            (Sint16)(lx + 2), (Sint16)(lx - 3), (Sint16)(lx),
            (Sint16)(lx - 2), (Sint16)(lx + 3), (Sint16)(lx)
        };
        Sint16 boltY[6] = {
            (Sint16)(ly - 6), (Sint16)(ly + 1), (Sint16)(ly + 1),
            (Sint16)(ly + 6), (Sint16)(ly - 1), (Sint16)(ly - 1)
        };
        filledPolygonRGBA(renderer, boltX, boltY, 6, 250, 220, 90, 255);
        leftEdge = bx - 13;
    }

    // 3) Subtle vertical divider between clock and battery + clean system clock left of divider
    int divX = leftEdge - 9;
    vlineRGBA(renderer, divX, centerY - 8, centerY + 8, 255, 255, 255, 62);

    int cw = 0, ch = 0;
    if (hudFont) TTF_SizeUTF8(hudFont, g_clockBuf, &cw, &ch);
    int clkX = divX - cw - 9;
    drawTextMidLeft(g_clockBuf, clkX, centerY, {186, 194, 218, 255}, hudFont);
}

static void drawAmbientBackdrop() {
    bool hasFocusedGame = (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR &&
                           !filtered_patches.empty() && selectedIndex >= 0 && selectedIndex < (int)filtered_patches.size());

    if (hasFocusedGame) {
        const std::string& wantTid = filtered_patches[selectedIndex].title_id;
        if (g_bgCurIsMood || wantTid != g_bgCurTid) {
            if (g_bgCurIsMood) {
                g_bgPrevMood = g_bgCurMood;
                g_bgPrevIsMood = true;
            } else if (!g_bgCurTid.empty() && blurCoverTextures.find(g_bgCurTid) != blurCoverTextures.end()) {
                g_bgPrevTid = g_bgCurTid;
                g_bgPrevIsMood = false;
            }
            g_bgCurTid = wantTid;
            g_bgCurIsMood = false;
            g_bgFade = 0.0f;
        }
    } else if (!g_bgCurIsMood) {
        pickRandomMoodBackdrop();
    }

    if (g_bgFade < 1.0f) {
        g_bgFade += 0.055f;
        if (g_bgFade > 1.0f) g_bgFade = 1.0f;
    }

    SDL_Rect bgRect = { -48, -32, SCREEN_W + 96, SCREEN_H + 64 };
    auto getTex = [](bool isMood, int moodIdx, const std::string& tid) -> SDL_Texture* {
        if (isMood) {
            if (moodIdx >= 0 && moodIdx < 6) return UiGfx::texMoodBg[moodIdx];
            return UiGfx::texMoodBg[0];
        }
        auto it = blurCoverTextures.find(tid);
        if (it != blurCoverTextures.end() && it->second) return it->second;
        return UiGfx::texMoodBg[0];
    };

    if (g_bgFade < 1.0f) {
        SDL_Texture* prevTex = getTex(g_bgPrevIsMood, g_bgPrevMood, g_bgPrevTid);
        if (prevTex) {
            Uint8 aPrev = (Uint8)((1.0f - g_bgFade) * 224.0f);
            SDL_SetTextureAlphaMod(prevTex, aPrev);
            SDL_RenderCopy(renderer, prevTex, NULL, &bgRect);
            SDL_SetTextureAlphaMod(prevTex, 255);
        }
    }
    SDL_Texture* curTex = getTex(g_bgCurIsMood, g_bgCurMood, g_bgCurTid);
    if (curTex) {
        Uint8 aCur = (Uint8)(g_bgFade * 224.0f);
        SDL_SetTextureAlphaMod(curTex, aCur);
        SDL_RenderCopy(renderer, curTex, NULL, &bgRect);
        SDL_SetTextureAlphaMod(curTex, 255);
    }

    if (UiGfx::texVignette) {
        SDL_Rect fullR = { 0, 0, SCREEN_W, SCREEN_H };
        SDL_RenderCopy(renderer, UiGfx::texVignette, NULL, &fullR);
    }
}

int main(int argc, char **argv) {
    socketInitializeDefault(); curl_global_init(CURL_GLOBAL_ALL); romfsInit();
    if (argc > 0 && argv[0] && argv[0][0] != '\0') {
        std::string a0 = argv[0];
        if (a0.rfind("sdmc:/", 0) == 0) g_currentNroPath = a0;
        else if (a0[0] == '/') g_currentNroPath = "sdmc:" + a0;
        else g_currentNroPath = "sdmc:/" + a0;
    }
    syncShortcutPaths();
    loadFavorites();
    // Her açılışta varsayılan olarak İsim (A - Z) sıralamasıyla başla
    currentSortMode = SORT_NAME_ASC;
    srand((unsigned int)time(NULL));
    Updater::instance().init(argc > 0 ? argv[0] : nullptr);
    Updater::instance().checkUpdate(true);
    nsInitialize();
    g_psmInitialized = R_SUCCEEDED(psmInitialize());
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad; padInitializeDefault(&pad);
    hidInitializeTouchScreen();
    
    AppletType appletType = appletGetAppletType();
    isAppletMode = (appletType != AppletType_Application && appletType != AppletType_SystemApplication);

    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK); TTF_Init(); IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    window = SDL_CreateWindow("YamaNX", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, SCREEN_W, SCREEN_H, SDL_WINDOW_SHOWN);
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    // Fontu belleğe al: TTF_OpenFont dosyayı açık tutar ve romfs'i kilitler.
    {
        FILE* ff = fopen("romfs:/font.ttf", "rb");
        if (ff) {
            fseek(ff, 0, SEEK_END);
            long fsz = ftell(ff);
            fseek(ff, 0, SEEK_SET);
            if (fsz > 0) {
                g_fontData.resize((size_t)fsz);
                if (fread(g_fontData.data(), 1, (size_t)fsz, ff) != (size_t)fsz) g_fontData.clear();
            }
            fclose(ff);
        }
        if (!g_fontData.empty()) {
            int fsz = (int)g_fontData.size();
            fontBig       = TTF_OpenFontRW(SDL_RWFromConstMem(g_fontData.data(), fsz), 1, 28);
            fontMid       = TTF_OpenFontRW(SDL_RWFromConstMem(g_fontData.data(), fsz), 1, 20);
            fontBoldSmall = TTF_OpenFontRW(SDL_RWFromConstMem(g_fontData.data(), fsz), 1, 16);
            fontSmall     = TTF_OpenFontRW(SDL_RWFromConstMem(g_fontData.data(), fsz), 1, 15);
            fontBoldTiny  = TTF_OpenFontRW(SDL_RWFromConstMem(g_fontData.data(), fsz), 1, 13);
            fontTiny      = TTF_OpenFontRW(SDL_RWFromConstMem(g_fontData.data(), fsz), 1, 13);
        }
    }
    
    // Fallback if romfs font fails
    if (!fontBig) {
        plInitialize(PlServiceType_User); PlFontData pl_font;
        if (R_SUCCEEDED(plGetSharedFontByType(&pl_font, PlSharedFontType_Standard))) {
            fontBig       = TTF_OpenFontRW(SDL_RWFromMem(pl_font.address, pl_font.size), 1, 28);
            fontMid       = TTF_OpenFontRW(SDL_RWFromMem(pl_font.address, pl_font.size), 1, 20);
            fontBoldSmall = TTF_OpenFontRW(SDL_RWFromMem(pl_font.address, pl_font.size), 1, 16);
            fontSmall     = TTF_OpenFontRW(SDL_RWFromMem(pl_font.address, pl_font.size), 1, 15);
            fontBoldTiny  = TTF_OpenFontRW(SDL_RWFromMem(pl_font.address, pl_font.size), 1, 13);
            fontTiny      = TTF_OpenFontRW(SDL_RWFromMem(pl_font.address, pl_font.size), 1, 13);
        }
    }
    if (fontBig) TTF_SetFontStyle(fontBig, TTF_STYLE_BOLD);
    if (fontMid) TTF_SetFontStyle(fontMid, TTF_STYLE_BOLD);
    if (fontBoldSmall) TTF_SetFontStyle(fontBoldSmall, TTF_STYLE_BOLD);
    if (fontBoldTiny) TTF_SetFontStyle(fontBoldTiny, TTF_STYLE_BOLD);

    UiGfx::init(renderer);
    pollBatteryAndClock();

    texLogo = IMG_LoadTexture(renderer, "romfs:/logo.png");
    texSplash = IMG_LoadTexture(renderer, "romfs:/splash.png");
    texQR_SertAyTumLinkler = loadQRTexture(renderer, "qr_SertAyTumLinkler.png");
    texQR_SwatalkDiscord = loadQRTexture(renderer, "qr_swatalk_discord.png");
    texQR_SonerCakirDiscord = loadQRTexture(renderer, "qr_sonercakir_discord.png");
    
    threadCreate(&patchThread, patchFetcherFunc, NULL, patchThreadStack, sizeof(patchThreadStack), 0x2B, -2);
    threadStart(&patchThread);

    threadCreate(&imageThread, imageDownloaderFunc, NULL, imageThreadStack, sizeof(imageThreadStack), 0x2B, -2);
    threadStart(&imageThread);

    threadCreate(&reviewsThread, reviewsWorkerFunc, NULL, reviewsThreadStack, sizeof(reviewsThreadStack), 0x2B, -2);
    threadStart(&reviewsThread);
    // sizeThread kaldırıldı - boyut Gist verisinden okunuyor

    int inputDelay = 0;
    SDL_Color colorWhite = {255, 255, 255, 255};

    while (appRunning && appletMainLoop()) {
        pollBatteryAndClock();
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);
        u64 kHeld = padGetButtons(&pad);
        
        HidTouchScreenState touchState;
        u32 touchCount = hidGetTouchScreenStates(&touchState, 1);
        int currentTouchCount = (touchCount > 0) ? touchState.count : 0;
        int currentTouchX = (currentTouchCount > 0) ? touchState.touches[0].x : 0;
        int currentTouchY = (currentTouchCount > 0) ? touchState.touches[0].y : 0;
        bool touchJustPressed = (currentTouchCount > 0 && prevTouchCount == 0);
        bool touchJustReleased = (currentTouchCount == 0 && prevTouchCount > 0);
        if (touchJustPressed) {
            touchStartX = currentTouchX;
            touchStartY = currentTouchY;
            touchMoved = false;
        } else if (currentTouchCount > 0 && !touchMoved) {
            if (abs(currentTouchX - (int)touchStartX) > 15 || abs(currentTouchY - (int)touchStartY) > 15) {
                touchMoved = true;
            }
        }

        if (kDown & HidNpadButton_Plus) { appRunning = false; cancelDownload = true; }

        // Cleanup download thread when it finishes (no modal logic here)
        if (!isDownloading && threadActive) {
            threadWaitForExit(&downloadThread);
            threadClose(&downloadThread);
            threadActive = false;
        }

        // Apply asynchronously fetched Firebase ratings without blocking startup (#9)
        if (!isLoadingPatches && g_ratingsReady.exchange(false)) {
            std::lock_guard<std::mutex> clk(g_communityMutex);
            for (auto& p : all_patches) {
                auto it = g_ratingsMap.find(p.title_id);
                if (it != g_ratingsMap.end() && !it->second.empty()) {
                    int sum = 0;
                    for (const auto& kv : it->second) sum += kv.second;
                    p.rating_count = (int)it->second.size();
                    p.rating_avg = (double)sum / (double)p.rating_count;
                }
            }
            for (auto& fp : filtered_patches) {
                auto it = g_ratingsMap.find(fp.title_id);
                if (it != g_ratingsMap.end() && !it->second.empty()) {
                    int sum = 0;
                    for (const auto& kv : it->second) sum += kv.second;
                    fp.rating_count = (int)it->second.size();
                    fp.rating_avg = (double)sum / (double)fp.rating_count;
                }
            }
            if (hasActivePatch) {
                auto it = g_ratingsMap.find(activePatchCopy.title_id);
                if (it != g_ratingsMap.end() && !it->second.empty()) {
                    int sum = 0;
                    for (const auto& kv : it->second) sum += kv.second;
                    activePatchCopy.rating_count = (int)it->second.size();
                    activePatchCopy.rating_avg = (double)sum / (double)activePatchCopy.rating_count;
                }
            }
        }

        if (qrUpdated.load()) {
            qrUpdated.store(false);
            if (texQR_SertAyTumLinkler) SDL_DestroyTexture(texQR_SertAyTumLinkler);
            if (texQR_SwatalkDiscord) SDL_DestroyTexture(texQR_SwatalkDiscord);
            if (texQR_SonerCakirDiscord) SDL_DestroyTexture(texQR_SonerCakirDiscord);
            texQR_SertAyTumLinkler = loadQRTexture(renderer, "qr_SertAyTumLinkler.png");
            texQR_SwatalkDiscord = loadQRTexture(renderer, "qr_swatalk_discord.png");
            texQR_SonerCakirDiscord = loadQRTexture(renderer, "qr_sonercakir_discord.png");
        }

        if (Updater::instance().readyToSwap()) {
            Updater::instance().finishInstall();
        }

        if (!appletModalShownOnce && isAppletMode && !isLoadingPatches && activeModal == MODAL_NONE) {
            g_modalAnim = 0.0f;
            activeModal = MODAL_APPLET_WARNING;
            appletModalShownOnce = true;
        }
        UpdateState curUpdaterState = Updater::instance().state();
        if (manualUpdateCheckRequested) {
            if (curUpdaterState == UpdateState::UpToDate) {
                showToast("Uygulama güncel! (" + Updater::instance().currentVersion() + ")");
                manualUpdateCheckRequested = false;
            } else if (curUpdaterState == UpdateState::Error) {
                showToast("Hata: " + Updater::instance().statusMessage());
                manualUpdateCheckRequested = false;
            } else if (curUpdaterState == UpdateState::Available) {
                g_modalAnim = 0.0f;
                activeModal = MODAL_UPDATE_AVAILABLE;
                manualUpdateCheckRequested = false;
            }
        } else {
            if (curUpdaterState == UpdateState::Available && !updateModalShownOnce && activeModal == MODAL_NONE && !isLoadingPatches) {
                g_modalAnim = 0.0f;
                activeModal = MODAL_UPDATE_AVAILABLE;
                updateModalShownOnce = true;
            }
        }
        prevUpdaterState = curUpdaterState;

        bool canSelect = !(isOfflineMode && (currentState == STATE_TUM_YAMALAR || currentState == STATE_YENI_EKLENENLER)) && !isLoadingPatches;

        if (activeModal == MODAL_NONE) {
            // Touch Input (HTML-exact Top Bar + 5-Column Grid)
            if (currentTouchCount > 0) {
                if (touchJustPressed) {
                    targetScrollOffset = currentScrollOffset;
                    scrollStartY = currentScrollOffset;
                } else if (touchStartY > TOP_BAR_H && touchStartY < SCREEN_H - BOT_BAR_H) {
                    if (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR) {
                        targetScrollOffset = scrollStartY + ((int)touchStartY - currentTouchY);
                        if (targetScrollOffset < 0) targetScrollOffset = 0;
                        int maxRows = ((int)filtered_patches.size() + GRID_COLS - 1) / GRID_COLS;
                        float totalH = GRID_BASE_Y + maxRows * GRID_ROW_STEP + 24.0f;
                        float maxScroll = totalH - (float)(SCREEN_H - BOT_BAR_H);
                        if (maxScroll < 0) maxScroll = 0;
                        if (targetScrollOffset > maxScroll) targetScrollOffset = maxScroll;
                    }
                }
            } else if (touchJustReleased) {
                if (!touchMoved) {
                    if (touchStartY <= TOP_BAR_H) {
                        bool handledTop = false;
                        for (int m = 0; m < 6; m++) {
                            int tx = 0, tw = 0;
                            getNavTabRect(m, tx, tw);
                            if (touchStartX >= tx && touchStartX <= tx + tw && touchStartY >= 14 && touchStartY <= 72) {
                                if (selectedMenu != m) {
                                    contentOffsetY = 16.0f;
                                }
                                selectedMenu = m;
                                currentState = (AppState)m;
                                if (currentState == STATE_AYARLAR) { settingsFocusIndex = 0; currentScrollOffset = 0; }
                                selectedIndex = 0;
                                targetScrollOffset = 0;
                                currentScrollOffset = 0;
                                selectedBoxX = 0.0f;
                                filterPatches();
                                if (currentState == STATE_HAKKINDA || currentState == STATE_AYARLAR || filtered_patches.empty()) {
                                    pickRandomMoodBackdrop();
                                }
                                handledTop = true;
                                break;
                            }
                        }
                        if (!handledTop && touchStartX >= 856 && touchStartX <= 966 && touchStartY >= 20 && touchStartY <= 72) {
                            if (currentState == STATE_HAKKINDA || currentState == STATE_AYARLAR) {
                                selectedMenu = 0; currentState = STATE_TUM_YAMALAR;
                            }
                            searchQuery = callKeyboard();
                            selectedIndex = 0; targetScrollOffset = 0; selectedBoxX = 0.0f;
                            filterPatches();
                        } else if (!handledTop && touchStartX >= 970 && touchStartX <= 1084 && touchStartY >= 20 && touchStartY <= 72) {
                            if (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR) {
                                sortModalSelection = (int)currentSortMode;
                                g_modalAnim = 0.0f;
                                activeModal = MODAL_SORT;
                            }
                        }
                    } else if (touchStartY >= SCREEN_H - BOT_BAR_H) {
                        if (Updater::instance().isUpdateAvailable() && touchStartX >= 100 && touchStartX <= 420) {
                            g_modalAnim = 0.0f;
                            activeModal = MODAL_UPDATE_AVAILABLE;
                        } else if (isAppletMode && touchStartX >= 100 && touchStartX <= 420) {
                            g_modalAnim = 0.0f;
                            activeModal = MODAL_APPLET_WARNING;
                        } else if (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR) {
                            sortModalSelection = (int)currentSortMode;
                            g_modalAnim = 0.0f;
                            activeModal = MODAL_SORT;
                        }
                    } else if (currentState == STATE_AYARLAR) {
                        int sx = 206, sw = 868;
                        int card1Y = 232 + (int)contentOffsetY;
                        int card1H = 98;
                        int card2Y = card1Y + card1H + 16;
                        int card2H = 98;
                        if (touchStartX >= sx && touchStartX <= sx + sw && touchStartY >= card1Y && touchStartY <= card1Y + card1H) {
                            settingsFocusIndex = 0;
                            if (Updater::instance().isUpdateAvailable()) {
                                g_modalAnim = 0.0f;
                                activeModal = MODAL_UPDATE_AVAILABLE;
                            } else {
                                manualUpdateCheckRequested = true;
                                Updater::instance().checkUpdate(true);
                                showToast("Güncellemeler denetleniyor...");
                            }
                        } else if (touchStartX >= sx && touchStartX <= sx + sw && touchStartY >= card2Y && touchStartY <= card2Y + card2H) {
                            settingsFocusIndex = 1;
                            if (isShortcutInstalled()) {
                                showToast("Kısayol zaten ana menüde kurulu");
                            } else {
                                createShortcutNsp();
                                g_modalAnim = 0.0f;
                                activeModal = MODAL_SHORTCUT_INFO;
                            }
                        }
                    } else if (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR && canSelect) {
                        int startY = GRID_BASE_Y - (int)currentScrollOffset + (int)contentOffsetY;
                        for (int i = 0; i < (int)filtered_patches.size(); i++) {
                            int col = i % GRID_COLS, r = i / GRID_COLS;
                            int ix = GRID_START_X + col * (GRID_CARD_W + GRID_GAP_X);
                            int iy = startY + r * GRID_ROW_STEP;
                            if (touchStartX >= ix && touchStartX <= ix + GRID_CARD_W && touchStartY >= iy && touchStartY <= iy + GRID_CARD_H) {
                                selectedIndex = i;
                                activePatchCopy = filtered_patches[i];
                                hasActivePatch = true;
                                activePatchCopy.is_installed = checkInstalled(activePatchCopy.title_id);
                                deviceGameVersion = getDeviceGameVersion(activePatchCopy.title_id);
                                g_reviewsScrollY = 0;
                                g_reviewsMaxScroll = 0;
                                g_modalAnim = 0.0f;
                                requestReviewsForPatch(activePatchCopy.title_id);
                                activeModal = MODAL_GAME_INFO;
                                break;
                            }
                        }
                    }
                } else if (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR && !filtered_patches.empty()) {
                    int row = (int)((targetScrollOffset + 90.0f) / (float)GRID_ROW_STEP);
                    if (row < 0) row = 0;
                    int maxRow = ((int)filtered_patches.size() - 1) / GRID_COLS;
                    if (row > maxRow) row = maxRow;
                    int col = selectedIndex % GRID_COLS;
                    int newIndex = row * GRID_COLS + col;
                    if (newIndex >= (int)filtered_patches.size()) newIndex = (int)filtered_patches.size() - 1;
                    if (newIndex >= 0) selectedIndex = newIndex;
                }
            }

            if (kDown & HidNpadButton_Y) {
                if (Updater::instance().isUpdateAvailable()) {
                    g_modalAnim = 0.0f;
                    activeModal = MODAL_UPDATE_AVAILABLE;
                } else if (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR) {
                    searchQuery = callKeyboard(); selectedIndex = 0; targetScrollOffset = 0; selectedBoxX = 0.0f; filterPatches();
                }
            }

            if ((kDown & HidNpadButton_Minus) && currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR) {
                sortModalSelection = (int)currentSortMode;
                g_modalAnim = 0.0f;
                activeModal = MODAL_SORT;
            }

            if ((kDown & HidNpadButton_X) && currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR) {
                if (!filtered_patches.empty() && canSelect && selectedIndex < (int)filtered_patches.size()) {
                    toggleFavorite(filtered_patches[selectedIndex].title_id);
                }
            }

            if (kDown & HidNpadButton_B) {
                if (!searchQuery.empty()) { searchQuery = ""; selectedIndex = 0; targetScrollOffset = 0; selectedBoxX = 0.0f; filterPatches(); }
            }
            
            if (kDown & (HidNpadButton_L | HidNpadButton_ZL)) {
                if (selectedMenu > 0) { selectedMenu--; } else { selectedMenu = 5; }
                selectedIndex = 0; targetScrollOffset = 0; currentScrollOffset = 0; selectedBoxX = 0.0f;
                currentState = (AppState)selectedMenu;
                if (currentState == STATE_AYARLAR) { settingsFocusIndex = 0; }
                contentOffsetY = 16.0f;
                filterPatches();
                if (currentState == STATE_HAKKINDA || currentState == STATE_AYARLAR || filtered_patches.empty()) {
                    pickRandomMoodBackdrop();
                }
            }
            if (kDown & (HidNpadButton_R | HidNpadButton_ZR)) {
                if (selectedMenu < 5) { selectedMenu++; } else { selectedMenu = 0; }
                selectedIndex = 0; targetScrollOffset = 0; currentScrollOffset = 0; selectedBoxX = 0.0f;
                currentState = (AppState)selectedMenu;
                if (currentState == STATE_AYARLAR) { settingsFocusIndex = 0; }
                contentOffsetY = 16.0f;
                filterPatches();
                if (currentState == STATE_HAKKINDA || currentState == STATE_AYARLAR || filtered_patches.empty()) {
                    pickRandomMoodBackdrop();
                }
            }

            if (currentState == STATE_AYARLAR) {
                targetScrollOffset = 0;
                currentScrollOffset = 0;
                u64 dKeysDown = kDown & (HidNpadButton_Down | HidNpadButton_Up | HidNpadButton_StickRDown | HidNpadButton_StickRUp | HidNpadButton_StickLDown | HidNpadButton_StickLUp);
                if (dKeysDown & (HidNpadButton_Down | HidNpadButton_StickLDown | HidNpadButton_StickRDown)) {
                    if (settingsFocusIndex < 1) settingsFocusIndex++;
                }
                if (dKeysDown & (HidNpadButton_Up | HidNpadButton_StickLUp | HidNpadButton_StickRUp)) {
                    if (settingsFocusIndex > 0) settingsFocusIndex--;
                }

                if (kDown & HidNpadButton_A) {
                    if (settingsFocusIndex == 0) {
                        if (Updater::instance().isUpdateAvailable()) {
                            g_modalAnim = 0.0f;
                            activeModal = MODAL_UPDATE_AVAILABLE;
                        } else {
                            manualUpdateCheckRequested = true;
                            Updater::instance().checkUpdate(true);
                            showToast("Güncellemeler denetleniyor...");
                        }
                    } else if (settingsFocusIndex == 1) {
                        if (isShortcutInstalled()) {
                            showToast("Kısayol zaten ana menüde kurulu");
                        } else {
                            createShortcutNsp();
                            g_modalAnim = 0.0f;
                            activeModal = MODAL_SHORTCUT_INFO;
                        }
                    }
                }
            } else if (currentState == STATE_HAKKINDA) {
                targetScrollOffset = 0;
                currentScrollOffset = 0;
            } else if (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR && canSelect) {
                bool dpadUsed = false;
                if (!filtered_patches.empty()) {
                    u64 dKeysDown = kDown & (HidNpadButton_Right | HidNpadButton_Left | HidNpadButton_Down | HidNpadButton_Up | HidNpadButton_StickLRight | HidNpadButton_StickLLeft | HidNpadButton_StickLDown | HidNpadButton_StickLUp | HidNpadButton_StickRRight | HidNpadButton_StickRLeft | HidNpadButton_StickRDown | HidNpadButton_StickRUp);
                    u64 dKeysHeld = kHeld & (HidNpadButton_Right | HidNpadButton_Left | HidNpadButton_Down | HidNpadButton_Up | HidNpadButton_StickLRight | HidNpadButton_StickLLeft | HidNpadButton_StickLDown | HidNpadButton_StickLUp | HidNpadButton_StickRRight | HidNpadButton_StickRLeft | HidNpadButton_StickRDown | HidNpadButton_StickRUp);
                    
                    if (dKeysDown) {
                        inputDelay = 14;
                    } else if (dKeysHeld) {
                        if (inputDelay > 0) inputDelay--;
                        if (inputDelay == 0) {
                            inputDelay = 4;
                            dKeysDown = dKeysHeld;
                        }
                    } else {
                        inputDelay = 0;
                    }

                    if (dKeysDown) {
                        int total = (int)filtered_patches.size();
                        if (dKeysDown & (HidNpadButton_Right | HidNpadButton_StickLRight | HidNpadButton_StickRRight)) {
                            if (selectedIndex < total - 1) { selectedIndex++; dpadUsed = true; }
                        }
                        if (dKeysDown & (HidNpadButton_Left | HidNpadButton_StickLLeft | HidNpadButton_StickRLeft)) {
                            if (selectedIndex > 0) { selectedIndex--; dpadUsed = true; }
                        }
                        if (dKeysDown & (HidNpadButton_Down | HidNpadButton_StickLDown | HidNpadButton_StickRDown)) {
                            if (selectedIndex + GRID_COLS < total) {
                                selectedIndex += GRID_COLS; dpadUsed = true;
                            } else if ((selectedIndex / GRID_COLS) < ((total - 1) / GRID_COLS)) {
                                selectedIndex = total - 1; dpadUsed = true;
                            }
                        }
                        if (dKeysDown & (HidNpadButton_Up | HidNpadButton_StickLUp | HidNpadButton_StickRUp)) {
                            if (selectedIndex - GRID_COLS >= 0) { selectedIndex -= GRID_COLS; dpadUsed = true; }
                        }
                    }
                }

                if ((kDown & HidNpadButton_A) && !filtered_patches.empty() && canSelect) {
                    activePatchCopy = filtered_patches[selectedIndex]; hasActivePatch = true;
                    activePatchCopy.is_installed = checkInstalled(activePatchCopy.title_id);
                    deviceGameVersion = getDeviceGameVersion(activePatchCopy.title_id);
                    g_reviewsScrollY = 0;
                    g_reviewsMaxScroll = 0;
                    g_modalAnim = 0.0f;
                    requestReviewsForPatch(activePatchCopy.title_id);
                    activeModal = MODAL_GAME_INFO;
                }

                if (dpadUsed) {
                    int row = selectedIndex / GRID_COLS;
                    float rowTop = (float)(row * GRID_ROW_STEP);
                    float rowBot = rowTop + (float)GRID_CARD_H;
                    float visH = (float)(SCREEN_H - BOT_BAR_H - GRID_BASE_Y - 12);
                    if (rowTop < targetScrollOffset) targetScrollOffset = rowTop;
                    if (rowBot > targetScrollOffset + visH) targetScrollOffset = rowBot - visH;
                    if (targetScrollOffset < 0.0f) targetScrollOffset = 0.0f;
                }
            }
        } else if (activeModal == MODAL_GAME_INFO) {
            if (kDown & HidNpadButton_B) { activeModal = MODAL_NONE; }
            if ((kDown & HidNpadButton_X) && hasActivePatch) {
                toggleFavorite(activePatchCopy.title_id);
            }
            if ((kDown & HidNpadButton_Y) && hasActivePatch) {
                requestReviewsForPatch(activePatchCopy.title_id, true);
            }
            // Only allow scrolling when comments actually exceed the visible review list height!
            if (g_reviewsMaxScroll > 0) {
                if (kHeld & (HidNpadButton_Down | HidNpadButton_StickLDown | HidNpadButton_StickRDown)) {
                    g_reviewsScrollY += 7;
                    if (g_reviewsScrollY > g_reviewsMaxScroll) g_reviewsScrollY = g_reviewsMaxScroll;
                }
                if (kHeld & (HidNpadButton_Up | HidNpadButton_StickLUp | HidNpadButton_StickRUp)) {
                    g_reviewsScrollY -= 7;
                    if (g_reviewsScrollY < 0) g_reviewsScrollY = 0;
                }
            } else {
                g_reviewsScrollY = 0;
            }
            if ((kDown & HidNpadButton_A) && hasActivePatch) {
                if (activePatchCopy.is_installed) {
                    removePatchByManifest(activePatchCopy.title_id);
                    activePatchCopy.is_installed = false;
                    for (auto& p : all_patches) { if (p.title_id == activePatchCopy.title_id) { p.is_installed = false; break; } }
                    activeModal = MODAL_NONE; filterPatches();
                } else {
                    g_dlVisualProg = 0.0f;
                    g_modalAnim = 0.0f;
                    activeModal = MODAL_DOWNLOADING;
                    isDownloading = true; cancelDownload = false; threadActive = true;
                    threadCreate(&downloadThread, downloadThreadFunc, &activePatchCopy, downloadThreadStack, sizeof(downloadThreadStack), 0x2B, -2);
                    threadStart(&downloadThread);
                }
            }
            // Touch drag inside reviews list (strictly locked when g_reviewsMaxScroll == 0)
            static int prevModalTouchY = 0;
            if (currentTouchCount > 0) {
                if (touchJustPressed) {
                    prevModalTouchY = currentTouchY;
                } else if (touchMoved && g_reviewsMaxScroll > 0) {
                    int bw = 780, bh = 564;
                    int bx = (SCREEN_W - bw) / 2, by = (SCREEN_H - bh) / 2;
                    if (touchStartX >= bx && touchStartX <= bx + bw && touchStartY >= by + 240 && touchStartY <= by + bh) {
                        g_reviewsScrollY += (prevModalTouchY - currentTouchY);
                        if (g_reviewsScrollY < 0) g_reviewsScrollY = 0;
                        if (g_reviewsScrollY > g_reviewsMaxScroll) g_reviewsScrollY = g_reviewsMaxScroll;
                    }
                    prevModalTouchY = currentTouchY;
                }
            } else {
                prevModalTouchY = 0;
            }
            if (touchJustReleased && !touchMoved) {
                bool hasDesc = hasActivePatch && !activePatchCopy.description.empty();
                int bw = 780, bh = 564;
                int bx = (SCREEN_W - bw) / 2, by = (SCREEN_H - bh) / 2;
                int actY = hasDesc ? (by + 206) : (by + 168);
                int actH = 46;
                int btn1X = bx + 28, btn1W = 336;
                int btn2X = btn1X + btn1W + 12, btn2W = 234;
                int btn3X = btn2X + btn2W + 12, btn3W = 130;

                if (touchStartX >= btn1X && touchStartX <= btn1X + btn1W && touchStartY >= actY && touchStartY <= actY + actH && hasActivePatch) {
                    if (activePatchCopy.is_installed) {
                        removePatchByManifest(activePatchCopy.title_id);
                        activePatchCopy.is_installed = false;
                        for (auto& p : all_patches) { if (p.title_id == activePatchCopy.title_id) { p.is_installed = false; break; } }
                        activeModal = MODAL_NONE; filterPatches();
                    } else {
                        g_dlVisualProg = 0.0f;
                        g_modalAnim = 0.0f;
                        activeModal = MODAL_DOWNLOADING;
                        isDownloading = true; cancelDownload = false; threadActive = true;
                        threadCreate(&downloadThread, downloadThreadFunc, &activePatchCopy, downloadThreadStack, sizeof(downloadThreadStack), 0x2B, -2);
                        threadStart(&downloadThread);
                    }
                } else if (touchStartX >= btn2X && touchStartX <= btn2X + btn2W && touchStartY >= actY && touchStartY <= actY + actH && hasActivePatch) {
                    toggleFavorite(activePatchCopy.title_id);
                } else if (touchStartX >= btn3X && touchStartX <= btn3X + btn3W && touchStartY >= actY && touchStartY <= actY + actH) {
                    activeModal = MODAL_NONE;
                } else if (touchStartX < bx || touchStartX > bx + bw || touchStartY < by || touchStartY > by + bh) {
                    activeModal = MODAL_NONE;
                }
            }
        } else if (activeModal == MODAL_REVIEWS) {
            if (kDown & HidNpadButton_B) {
                activeModal = MODAL_GAME_INFO;
            }
            if (kHeld & (HidNpadButton_Down | HidNpadButton_StickLDown | HidNpadButton_StickRDown)) {
                g_reviewsScrollY += 10;
            }
            if (kHeld & (HidNpadButton_Up | HidNpadButton_StickLUp | HidNpadButton_StickRUp)) {
                g_reviewsScrollY -= 10;
                if (g_reviewsScrollY < 0) g_reviewsScrollY = 0;
            }
            if (touchJustReleased && !touchMoved) {
                int bx = 160, by = 70, bw = 960, bh = 580;
                if (touchStartX < bx || touchStartX > bx + bw || touchStartY < by || touchStartY > by + bh) {
                    activeModal = MODAL_GAME_INFO;
                } else if (touchStartX >= bx + bw - 140 && touchStartX <= bx + bw - 20 && touchStartY >= by + 16 && touchStartY <= by + 56) {
                    activeModal = MODAL_GAME_INFO;
                }
            }
        } else if (activeModal == MODAL_DOWNLOADING) {
            if (!cancelDownload && downloadProgress < 100 && (kDown & HidNpadButton_B)) {
                cancelDownload = true;
                setDownloadStatus("İptal ediliyor...");
            } else if (!isDownloading) {
                if (kDown & (HidNpadButton_A | HidNpadButton_B)) {
                    activeModal = MODAL_NONE;
                    if (hasActivePatch) {
                        activePatchCopy.is_installed = checkInstalled(activePatchCopy.title_id);
                        for (auto& p : all_patches) { if (p.title_id == activePatchCopy.title_id) { p.is_installed = activePatchCopy.is_installed; break; } }
                    }
                    filterPatches();
                }
            }
        } else if (activeModal == MODAL_UPDATE_AVAILABLE) {
            if (kDown & HidNpadButton_B) {
                activeModal = MODAL_NONE;
            }
            if (kDown & HidNpadButton_A) {
                activeModal = MODAL_UPDATE_DOWNLOADING;
                Updater::instance().startDownload();
            }
            if (touchJustReleased && !touchMoved) {
                int bx = 320, by = 160, bw = 640;
                int btnW = 200, btnH = 45, btnY = by + 315;
                int btnA_X = bx + 80;
                int btnB_X = bx + bw - btnW - 80;
                if (touchStartX >= btnA_X && touchStartX <= btnA_X + btnW && touchStartY >= btnY && touchStartY <= btnY + btnH) {
                    activeModal = MODAL_UPDATE_DOWNLOADING;
                    Updater::instance().startDownload();
                } else if (touchStartX >= btnB_X && touchStartX <= btnB_X + btnW && touchStartY >= btnY && touchStartY <= btnY + btnH) {
                    activeModal = MODAL_NONE;
                }
            }
        } else if (activeModal == MODAL_UPDATE_DOWNLOADING) {
            UpdateState us = Updater::instance().state();
            if (us == UpdateState::Available) {
                activeModal = MODAL_NONE;
            } else if (us == UpdateState::Downloading) {
                if (kDown & HidNpadButton_B) {
                    Updater::instance().cancel();
                    activeModal = MODAL_NONE;
                    showToast("İndirme iptal edildi.");
                }
            } else if (us == UpdateState::Installed) {
                if (kDown & (HidNpadButton_A | HidNpadButton_Plus)) {
                    pendingRelaunch = true;
                    appRunning = false;
                }
            } else if (us == UpdateState::Error) {
                if (kDown & (HidNpadButton_A | HidNpadButton_B)) {
                    activeModal = MODAL_NONE;
                }
            }

            if (touchJustReleased && !touchMoved) {
                int bx = 320, by = 160, bw = 640;
                int btnW = 240, btnH = 40, btnY = by + 300;
                int btnX = bx + (bw - btnW) / 2;
                if (touchStartX >= btnX && touchStartX <= btnX + btnW && touchStartY >= btnY && touchStartY <= btnY + btnH) {
                    if (us == UpdateState::Downloading) {
                        Updater::instance().cancel();
                        activeModal = MODAL_NONE;
                        showToast("İndirme iptal edildi.");
                    } else if (us == UpdateState::Installed) {
                        pendingRelaunch = true;
                        appRunning = false;
                    } else if (us == UpdateState::Error) {
                        activeModal = MODAL_NONE;
                    }
                }
            }
        } else if (activeModal == MODAL_SORT) {
            if (kDown & (HidNpadButton_B | HidNpadButton_Minus)) {
                activeModal = MODAL_NONE;
            }
            if (kDown & (HidNpadButton_Up | HidNpadButton_StickLUp | HidNpadButton_StickRUp)) {
                if (sortModalSelection > 0) sortModalSelection--;
                else sortModalSelection = SORT_OPTIONS_COUNT - 1;
            }
            if (kDown & (HidNpadButton_Down | HidNpadButton_StickLDown | HidNpadButton_StickRDown)) {
                if (sortModalSelection < SORT_OPTIONS_COUNT - 1) sortModalSelection++;
                else sortModalSelection = 0;
            }
            if (kDown & HidNpadButton_A) {
                currentSortMode = g_sortOptions[sortModalSelection].mode;
                saveSortMode();
                filterPatches();
                selectedIndex = 0;
                targetScrollOffset = 0.0f;
                currentScrollOffset = 0.0f;
                selectedBoxX = 0.0f;
                selectedBoxY = 0.0f;
                activeModal = MODAL_NONE;
            }
            if (touchJustReleased && !touchMoved) {
                int bw = 560, bh = 428;
                int bx = (SCREEN_W - bw) / 2, by = (SCREEN_H - bh) / 2;
                bool clickedOption = false;
                for (int i = 0; i < SORT_OPTIONS_COUNT; i++) {
                    int optY = by + 68 + i * 48;
                    int optH = 40;
                    int optX = bx + 24;
                    int optW = bw - 48;
                    if (touchStartX >= optX && touchStartX <= optX + optW && touchStartY >= optY && touchStartY <= optY + optH) {
                        sortModalSelection = i;
                        currentSortMode = g_sortOptions[i].mode;
                        saveSortMode();
                        filterPatches();
                        selectedIndex = 0;
                        targetScrollOffset = 0.0f;
                        currentScrollOffset = 0.0f;
                        selectedBoxX = 0.0f;
                        selectedBoxY = 0.0f;
                        activeModal = MODAL_NONE;
                        clickedOption = true;
                        break;
                    }
                }
                if (!clickedOption) {
                    if (touchStartX < bx || touchStartX > bx + bw || touchStartY < by || touchStartY > by + bh) {
                        activeModal = MODAL_NONE;
                    }
                }
            }
        } else if (activeModal == MODAL_SHORTCUT_INFO) {
            std::string installer = findInstallerNroPath();
            bool canLaunchInstaller = !isShortcutInstalled() && !installer.empty();

            if (canLaunchInstaller && (kDown & HidNpadButton_X)) {
                pendingLaunchNro = installer;
                appRunning = false;
            } else if (kDown & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Y)) {
                activeModal = MODAL_NONE;
            }

            if (touchJustReleased && !touchMoved) {
                int bx = 280, by = 150, bw = 720, bh = 420;
                int centerX = bx + bw / 2;
                int btnH = 46;
                int btnY = by + bh - 65;
                if (canLaunchInstaller) {
                    int btnW1 = 280;
                    int btnX1 = centerX - btnW1 - 10;
                    int btnW2 = 180;
                    int btnX2 = centerX + 10;
                    if (touchStartX >= btnX1 && touchStartX <= btnX1 + btnW1 && touchStartY >= btnY && touchStartY <= btnY + btnH) {
                        pendingLaunchNro = installer;
                        appRunning = false;
                    } else if (touchStartX >= btnX2 && touchStartX <= btnX2 + btnW2 && touchStartY >= btnY && touchStartY <= btnY + btnH) {
                        activeModal = MODAL_NONE;
                    } else if (touchStartX < bx || touchStartX > bx + bw || touchStartY < by || touchStartY > by + bh) {
                        activeModal = MODAL_NONE;
                    }
                } else {
                    int btnW = 200;
                    int btnX = centerX - btnW / 2;
                    if (touchStartX >= btnX && touchStartX <= btnX + btnW && touchStartY >= btnY && touchStartY <= btnY + btnH) {
                        activeModal = MODAL_NONE;
                    } else if (touchStartX < bx || touchStartX > bx + bw || touchStartY < by || touchStartY > by + bh) {
                        activeModal = MODAL_NONE;
                    }
                }
            }
        } else if (activeModal == MODAL_APPLET_WARNING) {
            if (kDown & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_X | HidNpadButton_Y | HidNpadButton_Plus | HidNpadButton_Minus)) {
                activeModal = MODAL_NONE;
            }
            if (touchJustReleased && !touchMoved) {
                activeModal = MODAL_NONE;
            }
        }

        static int autoRestartCountdown = 0;
        if (activeModal == MODAL_UPDATE_DOWNLOADING && Updater::instance().state() == UpdateState::Installed) {
            autoRestartCountdown++;
            if (autoRestartCountdown > 90) { // ~1.5 sn sonra otomatik yeniden başlat
                pendingRelaunch = true;
                appRunning = false;
            }
        } else {
            autoRestartCountdown = 0;
        }

        prevTouchCount = currentTouchCount;

        // Lerp scrolling, tab entrance & focus-card scale animations (HTML cubic-bezier feel)
        currentScrollOffset += (targetScrollOffset - currentScrollOffset) * 0.25f;
        contentOffsetY += (0.0f - contentOffsetY) * 0.26f;
        if (fabsf(contentOffsetY) < 0.3f) contentOffsetY = 0.0f;

        if (activeModal != MODAL_NONE) {
            g_modalAnim += (1.0f - g_modalAnim) * 0.28f;
            if (g_modalAnim > 0.995f) g_modalAnim = 1.0f;
        } else {
            g_modalAnim = 0.0f;
        }

        // Focused card pop-scale animation (matches HTML .nx-card.focused { transform: scale(1.038); })
        if (selectedIndex != g_lastSelectedIdx) {
            g_prevFocusedIdx = g_lastSelectedIdx;
            g_prevCardScale = g_focusedCardScale;
            g_focusedCardScale = 1.0f;
            g_lastSelectedIdx = selectedIndex;
        }
        g_focusedCardScale += (1.044f - g_focusedCardScale) * 0.28f;
        g_prevCardScale += (1.000f - g_prevCardScale) * 0.28f;

        // Smooth Selection Box (5-Column Grid)
        int sCol = selectedIndex % GRID_COLS;
        int sRow = selectedIndex / GRID_COLS;
        float sTargetX = (float)(GRID_START_X + sCol * (GRID_CARD_W + GRID_GAP_X));
        float sTargetY = (float)(GRID_BASE_Y + sRow * GRID_ROW_STEP) + contentOffsetY;
        
        if (selectedBoxX <= 0.1f) { selectedBoxX = sTargetX; selectedBoxY = sTargetY; }
        selectedBoxX += (sTargetX - selectedBoxX) * 0.30f;
        selectedBoxY += (sTargetY - selectedBoxY) * 0.30f;

        // Hazırlanan yüzeyleri (SDL_Surface) hem AA yuvarlak kapak hem gerçek Gaussian blur arka plan olarak GPU'ya yükle
        {
            std::vector<ReadyCover> toUpload;
            {
                std::lock_guard<std::mutex> lock(imageReadyMutex);
                int count = 0;
                while (!readyCovers.empty() && count < 3) {
                    toUpload.push_back(readyCovers.back());
                    readyCovers.pop_back();
                    count++;
                }
            }
            for (auto& item : toUpload) {
                if (item.surf) {
                    // 1) True 3-pass Gaussian blur + 1.65x saturation cover backdrop (48x27)
                    SDL_Texture* blurTex = UiGfx::createBlurredCoverTexture(renderer, item.surf);
                    if (blurTex) {
                        if (blurCoverTextures.find(item.tid) != blurCoverTextures.end() && blurCoverTextures[item.tid]) {
                            SDL_DestroyTexture(blurCoverTextures[item.tid]);
                        }
                        blurCoverTextures[item.tid] = blurTex;
                    }
                    // 2) Crisp AA rounded-top-corner cover texture (never pokes out of rounded cards!)
                    SDL_Texture* tex = UiGfx::createRoundedCoverTexture(renderer, item.surf, 10.5f, false);
                    SDL_FreeSurface(item.surf);
                    if (tex) {
                        if (coverTextures.find(item.tid) != coverTextures.end() && coverTextures[item.tid]) {
                            SDL_DestroyTexture(coverTextures[item.tid]);
                        }
                        coverTextures[item.tid] = tex;
                    }
                }
            }
        }

        // --- DRAWING (HTML-Exact Obsidian Red v3.0 + Real Blur + Anti-Aliased SDF) ---
        SDL_SetRenderDrawColor(renderer, 8, 9, 15, 255);
        SDL_RenderClear(renderer);
        
        if (isLoadingPatches) {
            // --- BRAND NEW OBSIDIAN RED SPLASH / LOADING SCREEN ---
            SDL_Rect fullR = { 0, 0, SCREEN_W, SCREEN_H };
            if (UiGfx::texMoodBg[0]) {
                SDL_SetTextureAlphaMod(UiGfx::texMoodBg[0], 150);
                SDL_RenderCopy(renderer, UiGfx::texMoodBg[0], NULL, &fullR);
                SDL_SetTextureAlphaMod(UiGfx::texMoodBg[0], 255);
            }
            if (UiGfx::texVignette) SDL_RenderCopy(renderer, UiGfx::texVignette, NULL, &fullR);

            int centerX = SCREEN_W / 2;
            // Large centered clean YamaNX logo (static, crisp — no flashing!)
            if (texLogo) {
                int lw = 1, lh = 1;
                SDL_QueryTexture(texLogo, NULL, NULL, &lw, &lh);
                int logoH = 92;
                int logoW = (lh > 0) ? (int)((float)lw * (float)logoH / (float)lh) : 248;
                SDL_Rect logoR = { centerX - logoW / 2, 224, logoW, logoH };
                SDL_RenderCopy(renderer, texLogo, NULL, &logoR);
            } else {
                drawTextCentered("YamaNX", centerX, 240, colorWhite, fontBig);
            }

            drawTextCentered("Nintendo Switch Türkçe Yama Arşivi", centerX, 336, {168, 174, 200, 255}, fontSmall);

            // Sleek AA pill progress bar with crimson glow + moving sheen
            static float visualProgress = 0.0f;
            float prog = splashProgress.load();
            visualProgress += (prog - visualProgress) * 0.07f;
            if (visualProgress > 1.0f) visualProgress = 1.0f;

            int barW = 440, barH = 10;
            int barX = centerX - barW / 2, barY = 392;
            UiGfx::drawAARoundedBox(renderer, barX, barY, barW, barH, 5, 255, 255, 255, 26);

            int fillW = std::max(14, (int)((float)barW * visualProgress));
            UiGfx::drawAAGlow(renderer, barX, barY, fillW, barH, 10, 230, 0, 18, 130);
            UiGfx::drawAARoundedBox(renderer, barX, barY, fillW, barH, 5, 230, 0, 18, 255);
            // Animated light sheen sweeping across progress fill
            {
                SDL_Rect sheenClip = { barX, barY, fillW, barH };
                SDL_RenderSetClipRect(renderer, &sheenClip);
                int shX = barX - 60 + (int)(fmodf((float)SDL_GetTicks() * 0.34f, (float)(barW + 120)));
                UiGfx::drawAARoundedBox(renderer, shX, barY, 56, barH, 5, 255, 160, 170, 120);
                SDL_RenderSetClipRect(renderer, NULL);
            }

            std::string currentStatus;
            { std::lock_guard<std::mutex> lk(splashMutex); currentStatus = splashStatusText; }
            drawTextCentered(currentStatus.c_str(), centerX, 418, {220, 224, 242, 255}, fontBoldSmall);

            drawTextCentered("by SertAy   ·   sertay1.github.io/YamaNX", centerX, SCREEN_H - 46, {128, 134, 160, 255}, fontTiny);

            SDL_RenderPresent(renderer);
            continue;
        }

        // If a modal is open, render the background scene to offscreen target so we can apply
        // true GPU frosted-glass backdrop blur (matching HTML backdrop-filter: blur(18px))!
        bool capturingModalBlur = (activeModal != MODAL_NONE) ? UiGfx::beginModalSceneCapture(renderer) : false;

        // 1) True Gaussian-Blurred PS5 Cover / Random Ambient Mood Backdrop
        drawAmbientBackdrop();

        // 2) Main Content Area (clipped cleanly between TOP_BAR_H and SCREEN_H - BOT_BAR_H)
        SDL_Rect contentClip = { 0, TOP_BAR_H, SCREEN_W, SCREEN_H - TOP_BAR_H - BOT_BAR_H };
        SDL_RenderSetClipRect(renderer, &contentClip);

        if (currentState == STATE_HAKKINDA) {
            // Geniş, temiz, köşe hatasız Hakkında ekranı (1140px genişlik, büyük QR'lar & net sosyal medya logoları)
            int cx = (SCREEN_W - 1140) / 2; // 70
            int cw = 1140;
            int topY = 98 + (int)contentOffsetY;

            // --- Üstte Belirgin Geliştirici Kartı (SertAy — köşe efekti yok, link yok, dengeli büyük QR!) ---
            int heroH = 282;
            UiGfx::drawAAGlow(renderer, cx, topY, cw, heroH, 18, 230, 0, 18, 52);
            UiGfx::drawAARoundedBox(renderer, cx, topY, cw, heroH, 20, 16, 17, 28, 238);
            UiGfx::drawAARoundedBorder(renderer, cx, topY, cw, heroH, 20, false, 255, 51, 71, 145);

            // Sol metin bloğu
            int hx = cx + 34;
            int hy = topY + 26;
            UiGfx::drawAARoundedBox(renderer, hx, hy + 2, 126, 26, 13, 230, 0, 18, 64);
            UiGfx::drawAARoundedBorder(renderer, hx, hy + 2, 126, 26, 13, false, 255, 51, 71, 140);
            drawStarIcon(renderer, hx + 16, hy + 15, 5, 255, 95, 110, 255);
            drawTextMidLeft("GELİŞTİRİCİ", hx + 27, hy + 15, {255, 115, 130, 255}, fontBoldTiny);

            drawTextMidLeft("SertAy", hx + 140, hy + 15, colorWhite, fontBig);

            const char* aboutStory =
                "Merhaba, ben SertAy. Hiçbir yazılım tecrübem olmadan, tamamen yapay zeka desteği ve büyük bir "
                "emekle geliştirdiğim YamaNX ile gönüllü çevirmenlerin (Swatalk, Soner Çakır ve topluluk "
                "emekçileri) Türkçe yamalarını Switch'te tek dokunuşla kurabilmenizi hedefledim. Tüm yama "
                "arşivini incelemek, puan vermek ve yorum yazmak için sertay1.github.io/YamaNX sitemizi "
                "ziyaret edebilirsiniz. İyi oyunlar!";
            std::string wrappedStory = wrapText(aboutStory, 82);
            drawText(wrappedStory.c_str(), hx, topY + 74, {226, 230, 245, 255}, fontSmall);

            // Belirgin, net ikonlu ve tam hizalı sosyal medya hapları (Instagram, YouTube, TikTok)
            int socY = topY + 216;
            int socH = 40;
            int socMidY = socY + socH / 2;

            // 1) Instagram — net kamera karesi + lens + flaş noktası
            int igW = 166;
            UiGfx::drawAARoundedBox(renderer, hx, socY, igW, socH, 12, 52, 18, 36, 238);
            UiGfx::drawAARoundedBorder(renderer, hx, socY, igW, socH, 12, false, 235, 64, 128, 195);
            {
                int icX = hx + 14, icY = socMidY - 10;
                roundedRectangleRGBA(renderer, icX, icY, icX + 20, icY + 20, 5, 244, 114, 182, 255);
                roundedRectangleRGBA(renderer, icX + 1, icY + 1, icX + 19, icY + 19, 4, 244, 114, 182, 255);
                circleRGBA(renderer, icX + 10, icY + 10, 4, 244, 114, 182, 255);
                aacircleRGBA(renderer, icX + 10, icY + 10, 5, 244, 114, 182, 255);
                filledCircleRGBA(renderer, icX + 15, icY + 5, 1, 255, 175, 210, 255);
                drawTextMidLeft("cilsertay", icX + 30, socMidY, colorWhite, fontBoldSmall);
            }

            // 2) YouTube — net kırmızı oynat kutusu + beyaz üçgen
            int ytX = hx + igW + 14, ytW = 152;
            UiGfx::drawAARoundedBox(renderer, ytX, socY, ytW, socH, 12, 56, 16, 18, 238);
            UiGfx::drawAARoundedBorder(renderer, ytX, socY, ytW, socH, 12, false, 255, 58, 58, 195);
            {
                int icX = ytX + 14, icY = socMidY - 9;
                UiGfx::drawAARoundedBox(renderer, icX, icY, 24, 18, 5, 255, 16, 16, 255);
                filledTrigonRGBA(renderer, icX + 9, icY + 5, icX + 9, icY + 13, icX + 17, icY + 9, 255, 255, 255, 255);
                drawTextMidLeft("SertAy", icX + 34, socMidY, colorWhite, fontBoldSmall);
            }

            // 3) TikTok — net çift renkli (cyan + magenta) nota ikonu
            int ttX = ytX + ytW + 14, ttW = 166;
            UiGfx::drawAARoundedBox(renderer, ttX, socY, ttW, socH, 12, 14, 34, 42, 238);
            UiGfx::drawAARoundedBorder(renderer, ttX, socY, ttW, socH, 12, false, 0, 242, 234, 185);
            {
                int icX = ttX + 14, icY = socMidY - 11;
                thickLineRGBA(renderer, icX + 13, icY + 2, icX + 13, icY + 16, 3, 254, 44, 85, 255);
                thickLineRGBA(renderer, icX + 13, icY + 3, icX + 20, icY + 6, 3, 254, 44, 85, 255);
                filledCircleRGBA(renderer, icX + 9, icY + 16, 5, 254, 44, 85, 255);
                thickLineRGBA(renderer, icX + 11, icY + 1, icX + 11, icY + 15, 3, 0, 242, 234, 255);
                thickLineRGBA(renderer, icX + 11, icY + 2, icX + 18, icY + 5, 3, 0, 242, 234, 255);
                filledCircleRGBA(renderer, icX + 7, icY + 15, 5, 0, 242, 234, 255);
                filledCircleRGBA(renderer, icX + 7, icY + 15, 2, 14, 34, 42, 255);
                drawTextMidLeft("cilsertay", icX + 30, socMidY, colorWhite, fontBoldSmall);
            }

            // Sağda tam kare, dikeyde dengeli ortalanmış büyük SertAy QR kodu
            {
                int qrFrame = 188;
                int qrImg = 168;
                int labelH = 18;
                int blockH = qrFrame + 10 + labelH;
                int qrFrameX = cx + cw - qrFrame - 40;
                int qrFrameY = topY + (heroH - blockH) / 2;
                UiGfx::drawAAGlow(renderer, qrFrameX, qrFrameY, qrFrame, qrFrame, 12, 0, 0, 0, 115);
                UiGfx::drawAARoundedBox(renderer, qrFrameX, qrFrameY, qrFrame, qrFrame, 16, 255, 255, 255, 255);
                if (texQR_SertAyTumLinkler) {
                    int pad = (qrFrame - qrImg) / 2;
                    SDL_Rect qrR = { qrFrameX + pad, qrFrameY + pad, qrImg, qrImg };
                    SDL_RenderCopy(renderer, texQR_SertAyTumLinkler, NULL, &qrR);
                }
                drawTextMidCentered("TÜM BAĞLANTILARIM", qrFrameX + qrFrame / 2, qrFrameY + qrFrame + 18, {255, 117, 130, 255}, fontBoldTiny);
            }

            // --- Altta BÜYÜTÜLMÜŞ 2 Sütunlu Topluluk Discord Kartları (556x256, köşe efekti yok, büyük QR!) ---
            int rowY = topY + heroH + 22;
            int cardH = 256;
            int gap = 28;
            int colW = (cw - gap) / 2; // 556px

            // Sol Kart: Swatalk Discord (Blurple)
            int lX = cx;
            UiGfx::drawAARoundedBox(renderer, lX, rowY, colW, cardH, 20, 16, 18, 32, 236);
            UiGfx::drawAARoundedBorder(renderer, lX, rowY, colW, cardH, 20, false, 88, 101, 242, 150);
            {
                int txtX = lX + 34;
                UiGfx::drawAARoundedBox(renderer, txtX, rowY + 84, 86, 26, 13, 88, 101, 242, 68);
                UiGfx::drawAARoundedBorder(renderer, txtX, rowY + 84, 86, 26, 13, false, 130, 145, 255, 135);
                drawTextMidCentered("DISCORD", txtX + 43, rowY + 97, {180, 192, 255, 255}, fontBoldTiny);
                drawText("Swatalk", txtX, rowY + 120, colorWhite, fontBig);
                drawText("Discord", txtX, rowY + 154, {168, 178, 214, 255}, fontMid);

                int qFrame = 204, qImg = 184;
                int qX = lX + colW - qFrame - 28;
                int qY = rowY + (cardH - qFrame) / 2;
                UiGfx::drawAAGlow(renderer, qX, qY, qFrame, qFrame, 10, 0, 0, 0, 105);
                UiGfx::drawAARoundedBox(renderer, qX, qY, qFrame, qFrame, 16, 255, 255, 255, 255);
                if (texQR_SwatalkDiscord) {
                    int pad = (qFrame - qImg) / 2;
                    SDL_Rect qr1 = { qX + pad, qY + pad, qImg, qImg };
                    SDL_RenderCopy(renderer, texQR_SwatalkDiscord, NULL, &qr1);
                }
            }

            // Sağ Kart: Soner Çakır Discord (Emerald)
            int rX = cx + colW + gap;
            UiGfx::drawAARoundedBox(renderer, rX, rowY, colW, cardH, 20, 14, 24, 24, 236);
            UiGfx::drawAARoundedBorder(renderer, rX, rowY, colW, cardH, 20, false, 34, 197, 94, 145);
            {
                int txtX = rX + 34;
                UiGfx::drawAARoundedBox(renderer, txtX, rowY + 84, 86, 26, 13, 34, 197, 94, 58);
                UiGfx::drawAARoundedBorder(renderer, txtX, rowY + 84, 86, 26, 13, false, 74, 222, 128, 135);
                drawTextMidCentered("DISCORD", txtX + 43, rowY + 97, {110, 231, 183, 255}, fontBoldTiny);
                drawText("Soner Çakır", txtX, rowY + 120, colorWhite, fontBig);
                drawText("Discord", txtX, rowY + 154, {162, 208, 184, 255}, fontMid);

                int qFrame = 204, qImg = 184;
                int qX = rX + colW - qFrame - 28;
                int qY = rowY + (cardH - qFrame) / 2;
                UiGfx::drawAAGlow(renderer, qX, qY, qFrame, qFrame, 10, 0, 0, 0, 105);
                UiGfx::drawAARoundedBox(renderer, qX, qY, qFrame, qFrame, 16, 255, 255, 255, 255);
                if (texQR_SonerCakirDiscord) {
                    int pad = (qFrame - qImg) / 2;
                    SDL_Rect qr2 = { qX + pad, qY + pad, qImg, qImg };
                    SDL_RenderCopy(renderer, texQR_SonerCakirDiscord, NULL, &qr2);
                }
            }
        } else if (currentState == STATE_AYARLAR) {
            // HTML-exact centered container (max-w-780 * 1.111 = 868px)
            int sx = (SCREEN_W - 868) / 2; // 206
            int sw = 868;
            int sy = 120 + (int)contentOffsetY;

            // --- Single Unified 4-Column Info Strip Card (matching HTML!) ---
            int stripH = 92;
            UiGfx::drawAARoundedBox(renderer, sx, sy, sw, stripH, 18, 16, 18, 28, 224);
            UiGfx::drawAARoundedBorder(renderer, sx, sy, sw, stripH, 18, false, 255, 255, 255, 42);

            struct InfoTile { const char* label; std::string value; SDL_Color valCol; };
            InfoTile tiles[4] = {
                { "SÜRÜM",          "v" + Updater::instance().currentVersion(), colorWhite },
                { "ÇALIŞMA MODU",   isAppletMode ? "Applet Mod" : "Tam RAM",    isAppletMode ? SDL_Color{245, 158, 11, 255} : SDL_Color{34, 197, 94, 255} },
                { "ARŞİVDEKİ YAMA", std::to_string(all_patches.size()) + " Yama", colorWhite },
                { "GELİŞTİRİCİ",    "SertAy",                                   colorWhite }
            };
            int colW = sw / 4;
            for (int t = 0; t < 4; t++) {
                int tx = sx + t * colW + 24;
                if (t > 0) vlineRGBA(renderer, sx + t * colW, sy + 20, sy + stripH - 20, 255, 255, 255, 20);
                drawText(tiles[t].label, tx, sy + 20, {109, 118, 144, 255}, fontBoldTiny);
                drawText(tiles[t].value.c_str(), tx, sy + 45, tiles[t].valCol, fontMid);
            }

            // --- Horizontal Card 1: Uygulama Güncellemesi ---
            int c1Y = sy + stripH + 20;
            int c1H = 98;
            bool focus0 = (settingsFocusIndex == 0);
            if (focus0) UiGfx::drawAAGlow(renderer, sx, c1Y, sw, c1H, 14, 230, 0, 18, 72);
            UiGfx::drawAARoundedBox(renderer, sx, c1Y, sw, c1H, 18, 16, 18, 28, 228);
            UiGfx::drawAARoundedBorder(renderer, sx, c1Y, sw, c1H, 18, focus0,
                                       focus0 ? 255 : 255, focus0 ? 51 : 255, focus0 ? 71 : 255, focus0 ? 235 : 28);

            drawText("Uygulama Güncellemesi", sx + 26, c1Y + 22, colorWhite, fontBoldSmall);
            if (Updater::instance().isUpdateAvailable()) {
                std::string updMsg = "Yeni sürüm mevcut: " + Updater::instance().releaseInfo().tagName + " — hemen güncelleyebilirsiniz.";
                drawText(updMsg.c_str(), sx + 26, c1Y + 50, {74, 222, 128, 255}, fontSmall);
            } else {
                drawText("GitHub üzerinden en son YamaNX sürümünü denetle ve tek tıkla güncelle.", sx + 26, c1Y + 50, {161, 169, 194, 255}, fontSmall);
            }

            int btn1W = 248, btn1H = 40;
            int btn1X = sx + sw - btn1W - 24;
            int btn1Y = c1Y + (c1H - btn1H) / 2;
            if (Updater::instance().isUpdateAvailable()) {
                UiGfx::drawAAGlow(renderer, btn1X, btn1Y, btn1W, btn1H, 10, 34, 197, 94, 95);
                UiGfx::drawAARoundedBox(renderer, btn1X, btn1Y, btn1W, btn1H, 12, 34, 197, 94, 255);
                drawTextMidCentered("Şimdi Güncelle (A)", btn1X + btn1W / 2, btn1Y + btn1H / 2, {12, 20, 14, 255}, fontBoldSmall);
            } else {
                UiGfx::drawAAGlow(renderer, btn1X, btn1Y, btn1W, btn1H, 10, 230, 0, 18, 105);
                UiGfx::drawAARoundedBox(renderer, btn1X, btn1Y, btn1W, btn1H, 12, 230, 0, 18, 255);
                drawTextMidCentered("Güncellemeleri Denetle (A)", btn1X + btn1W / 2, btn1Y + btn1H / 2, colorWhite, fontBoldSmall);
            }

            // --- Horizontal Card 2: Ana Menü Kısayolu (NSP Forwarder) ---
            int c2Y = c1Y + c1H + 16;
            int c2H = 98;
            bool focus1 = (settingsFocusIndex == 1);
            if (focus1) UiGfx::drawAAGlow(renderer, sx, c2Y, sw, c2H, 14, 230, 0, 18, 72);
            UiGfx::drawAARoundedBox(renderer, sx, c2Y, sw, c2H, 18, 16, 18, 28, 228);
            UiGfx::drawAARoundedBorder(renderer, sx, c2Y, sw, c2H, 18, focus1,
                                       focus1 ? 255 : 255, focus1 ? 51 : 255, focus1 ? 71 : 255, focus1 ? 235 : 28);

            drawText("Ana Menü Kısayolu (NSP Forwarder)", sx + 26, c2Y + 22, colorWhite, fontBoldSmall);
            drawText("YamaNX'i doğrudan Switch ana menüsünden tam RAM ile açmak için kısayol.", sx + 26, c2Y + 50, {161, 169, 194, 255}, fontSmall);

            bool isInst = isShortcutInstalled();
            int btn2W = isInst ? 196 : 216, btn2H = 40;
            int btn2X = sx + sw - btn2W - 24;
            int btn2Y = c2Y + (c2H - btn2H) / 2;
            if (isInst) {
                UiGfx::drawAARoundedBox(renderer, btn2X, btn2Y, btn2W, btn2H, 12, 34, 197, 94, 42);
                UiGfx::drawAARoundedBorder(renderer, btn2X, btn2Y, btn2W, btn2H, 12, false, 34, 197, 94, 105);
                drawCheckmark(btn2X + 28, btn2Y + btn2H / 2, 74, 222, 128);
                drawTextMidLeft("Kısayol Kurulu", btn2X + 46, btn2Y + btn2H / 2, {74, 222, 128, 255}, fontBoldSmall);
            } else {
                UiGfx::drawAAGlow(renderer, btn2X, btn2Y, btn2W, btn2H, 10, 230, 0, 18, 105);
                UiGfx::drawAARoundedBox(renderer, btn2X, btn2Y, btn2W, btn2H, 12, 230, 0, 18, 255);
                drawTextMidCentered("Kısayol Oluştur (A)", btn2X + btn2W / 2, btn2Y + btn2H / 2, colorWhite, fontBoldSmall);
            }
        } else if ((currentState == STATE_TUM_YAMALAR || currentState == STATE_YENI_EKLENENLER) && isOfflineMode) {
            drawTextCentered("İnternet bağlantınızı kontrol edin", SCREEN_W / 2, 310 + (int)contentOffsetY, colorWhite, fontBig);
            drawTextCentered("ve uygulamayı tekrar başlatın.", SCREEN_W / 2, 355 + (int)contentOffsetY, {168, 174, 198, 255}, fontMid);
        } else if (currentState == STATE_YENI_EKLENENLER && filtered_patches.empty() && !isLoadingPatches) {
            drawTextCentered("Yeni eklenen yama bulunamadı.", SCREEN_W / 2, 330 + (int)contentOffsetY, colorWhite, fontMid);
        } else if (currentState == STATE_FAVORILER && filtered_patches.empty() && !isLoadingPatches) {
            drawTextCentered("Henüz favorilere eklenmiş bir yama yok.", SCREEN_W / 2, 316 + (int)contentOffsetY, colorWhite, fontMid);
            drawTextCentered("Bir yamayı seçip (X) tuşuna basarak favorilere ekleyebilirsiniz.", SCREEN_W / 2, 356 + (int)contentOffsetY, {168, 174, 198, 255}, fontSmall);
        } else if (filtered_patches.empty() && !isLoadingPatches) {
            drawTextCentered("Bu listede görüntülenecek yama yok.", SCREEN_W / 2, 316 + (int)contentOffsetY, colorWhite, fontMid);
            if (!searchQuery.empty()) {
                drawTextCentered("Aramayı temizlemek için (B) tuşuna basın.", SCREEN_W / 2, 356 + (int)contentOffsetY, {168, 174, 198, 255}, fontSmall);
            }
        } else if (!isLoadingPatches) {
            int startY = GRID_BASE_Y - (int)currentScrollOffset + (int)contentOffsetY;

            // True CSS mask-image alpha dissolve: render grid into offscreen canvas so cards fade into
            // pure transparency at top/bottom with ZERO horizontal line or dark band!
            SDL_RenderSetClipRect(renderer, NULL);
            bool usingMask = UiGfx::beginMaskedGrid(renderer);
            int yOff = usingMask ? -TOP_BAR_H : 0;
            if (!usingMask) {
                SDL_RenderSetClipRect(renderer, &contentClip);
            }

            // Helper lambda to draw a single HTML-exact AA game card at scale (1.0 normal, 1.044 focused)
            auto drawGameCard = [&](int i, float scale, bool isFocused) {
                int col = i % GRID_COLS, r = i / GRID_COLS;
                int baseX = GRID_START_X + col * (GRID_CARD_W + GRID_GAP_X);
                int baseY = startY + r * GRID_ROW_STEP;
                if (baseY <= TOP_BAR_H - GRID_CARD_H - 18 || baseY >= SCREEN_H - BOT_BAR_H + 18) return;

                const Patch& pt = filtered_patches[i];
                std::string tid = pt.title_id;

                int w = (int)((float)GRID_CARD_W * scale);
                int h = (int)((float)GRID_CARD_H * scale);
                int x = baseX - (w - GRID_CARD_W) / 2;
                int y = (baseY - (h - GRID_CARD_H) / 2) + yOff;
                int covH = (int)((float)GRID_COVER_H * scale);

                // Focused card lifts forward with rich crimson drop-shadow glow
                if (isFocused) {
                    UiGfx::drawAAGlow(renderer, x, y, w, h, 18, 230, 0, 18, 128);
                }

                // Smooth AA dark-glass card surface
                UiGfx::drawAARoundedBox(renderer, x, y, w, h, 13, 16, 18, 28, isFocused ? 248 : 228);

                // AA rounded-top-corner cover (zero corners poking out!)
                auto covIt = coverTextures.find(tid);
                if (covIt != coverTextures.end() && covIt->second) {
                    SDL_Rect coverRect = { x + 1, y + 1, w - 2, covH - 1 };
                    SDL_RenderCopy(renderer, covIt->second, NULL, &coverRect);
                } else {
                    UiGfx::drawAARoundedBox(renderer, x + 1, y + 1, w - 2, covH - 1, 12, 24, 26, 40, 255);
                    if (getCoverFailCount(tid) >= 3) {
                        drawTextMidCentered("Kapak Yok", x + w / 2, y + covH / 2, {235, 85, 98, 255}, fontTiny);
                    } else {
                        drawTextMidCentered("Yükleniyor...", x + w / 2, y + covH / 2, {130, 138, 164, 255}, fontTiny);
                    }
                }

                // Subtle divider between cover & info strip
                hlineRGBA(renderer, x + 1, x + w - 2, y + covH, 255, 255, 255, 18);

                // Outer crisp border for non-focused cards
                if (!isFocused) {
                    UiGfx::drawAARoundedBorder(renderer, x, y, w, h, 13, false, 255, 255, 255, 26);
                }

                // Top-left cover badges: Favorite Star + YENİ (mathematically centered!)
                int bX = x + 8;
                if (pt.is_favorited) {
                    UiGfx::drawAARoundedBox(renderer, bX, y + 8, 24, 22, 8, 12, 14, 22, 228);
                    UiGfx::drawAARoundedBorder(renderer, bX, y + 8, 24, 22, 8, false, 245, 194, 90, 215);
                    drawStarIcon(renderer, bX + 12, y + 19, 6, 245, 194, 90, 255);
                    bX += 29;
                }
                bool isNewPatch = (pt.original_index >= (int)all_patches.size() - 15) || (currentState == STATE_YENI_EKLENENLER);
                if (isNewPatch) {
                    UiGfx::drawAARoundedBox(renderer, bX, y + 8, 42, 22, 8, 230, 0, 18, 244);
                    drawTextMidCentered("YENİ", bX + 21, y + 19, colorWhite, fontBoldTiny);
                }

                // Top-right cover status pill
                if (pt.is_installed) {
                    int bw = 54, bh = 22;
                    int px = x + w - bw - 8, py = y + 8;
                    UiGfx::drawAARoundedBox(renderer, px, py, bw, bh, 8, 22, 163, 74, 242);
                    drawTextMidCentered("Yüklü", px + bw / 2, py + bh / 2, colorWhite, fontBoldTiny);
                } else if (pt.game_installed) {
                    int bw = 74, bh = 22;
                    int px = x + w - bw - 8, py = y + 8;
                    UiGfx::drawAARoundedBox(renderer, px, py, bw, bh, 8, 196, 98, 16, 240);
                    drawTextMidCentered("Oyun Var", px + bw / 2, py + bh / 2, colorWhite, fontBoldTiny);
                }

                // Bottom-right rating pill on cover
                if (pt.rating_count > 0) {
                    char rBuf[16];
                    snprintf(rBuf, sizeof(rBuf), "%.1f", pt.rating_avg);
                    int rbw = 50, rbh = 22;
                    int rbx = x + w - rbw - 8;
                    int rby = y + covH - rbh - 7;
                    UiGfx::drawAARoundedBox(renderer, rbx, rby, rbw, rbh, 11, 10, 12, 20, 236);
                    UiGfx::drawAARoundedBorder(renderer, rbx, rby, rbw, rbh, 11, false, 245, 194, 90, 190);
                    drawStarIcon(renderer, rbx + 12, rby + rbh / 2, 5, 245, 194, 90, 255);
                    drawTextMidLeft(rBuf, rbx + 21, rby + rbh / 2, {245, 194, 90, 255}, fontBoldTiny);
                }

                // Card Footer: Bold Title + Maker (left) & Size (right)
                std::string titleCut = truncateUtf8ToWidth(pt.name, fontBoldSmall, w - 20);
                drawTextMidLeft(titleCut.c_str(), x + 10, y + covH + 14, colorWhite, fontBoldSmall);

                std::string szStr = pt.size.empty() ? "" : pt.size;
                int szW = 0, szH = 0;
                if (!szStr.empty() && fontTiny) TTF_SizeUTF8(fontTiny, szStr.c_str(), &szW, &szH);
                int makerMaxW = w - 24 - szW;
                std::string makerCut = truncateUtf8ToWidth(pt.yapimci.empty() ? "Topluluk" : pt.yapimci, fontTiny, makerMaxW);
                drawTextMidLeft(makerCut.c_str(), x + 10, y + covH + 35, {154, 162, 188, 255}, fontTiny);
                if (!szStr.empty()) {
                    drawTextMidLeft(szStr.c_str(), x + w - 10 - szW, y + covH + 35, {154, 162, 188, 255}, fontTiny);
                }
            };

            // Enqueue visible & near-screen covers first, draw ALL non-focused cards in Pass 1
            for (int i = 0; i < (int)filtered_patches.size(); ++i) {
                int r = i / GRID_COLS;
                int y = startY + r * GRID_ROW_STEP;
                if (y > TOP_BAR_H - GRID_CARD_H - 150 && y < SCREEN_H - BOT_BAR_H + 160) {
                    const std::string& tid = filtered_patches[i].title_id;
                    bool isFailed = (coverFailedCount.find(tid) != coverFailedCount.end() && coverFailedCount[tid] >= 3);
                    if (coverTextures.find(tid) == coverTextures.end() && !isFailed) {
                        std::lock_guard<std::mutex> qlock(imageQueueMutex);
                        if (g_enqueuedCovers.find(tid) == g_enqueuedCovers.end()) {
                            g_enqueuedCovers.insert(tid);
                            imageDownloadQueue.push_front(tid);
                        }
                    }
                    if (i != selectedIndex || !canSelect) {
                        float sc = (i == g_prevFocusedIdx) ? g_prevCardScale : 1.0f;
                        drawGameCard(i, sc, false);
                    }
                }
            }

            // PASS 2: Focused Card ON TOP + Smooth Gliding AA Focus Ring!
            if (!filtered_patches.empty() && canSelect && selectedIndex >= 0 && selectedIndex < (int)filtered_patches.size()) {
                drawGameCard(selectedIndex, g_focusedCardScale, true);

                int fw = (int)((float)GRID_CARD_W * g_focusedCardScale);
                int fh = (int)((float)GRID_CARD_H * g_focusedCardScale);
                int fx = (int)selectedBoxX - (fw - GRID_CARD_W) / 2;
                int fy = (int)(selectedBoxY - currentScrollOffset) - (fh - GRID_CARD_H) / 2 + yOff;

                UiGfx::drawAARoundedBorder(renderer, fx - 1, fy - 1, fw + 2, fh + 2, 14, true, 255, 51, 71, 255);
                UiGfx::drawAARoundedBorder(renderer, fx + 1, fy + 1, fw - 2, fh - 2, 12, false, 255, 255, 255, 62);
            }

            // Clearly visible sleek scrollbar (translucent track + prominent crimson thumb!)
            int maxRow = ((int)filtered_patches.size() - 1) / GRID_COLS;
            int totalListHeight = GRID_BASE_Y + maxRow * GRID_ROW_STEP + GRID_CARD_H + 24;
            int viewPortHeight = SCREEN_H - BOT_BAR_H;
            if (totalListHeight > viewPortHeight) {
                int trackY = TOP_BAR_H + 10 + yOff;
                int trackH = SCREEN_H - TOP_BAR_H - BOT_BAR_H - 20;
                int thumbH = (viewPortHeight * trackH) / totalListHeight;
                if (thumbH < 44) thumbH = 44;
                float maxScroll = (float)(totalListHeight - viewPortHeight);
                float pct = (maxScroll > 0.0f) ? (currentScrollOffset / maxScroll) : 0.0f;
                if (pct < 0.0f) pct = 0.0f;
                if (pct > 1.0f) pct = 1.0f;
                int thumbY = trackY + (int)(pct * (float)(trackH - thumbH));
                UiGfx::drawAARoundedBox(renderer, SCREEN_W - 11, trackY, 6, trackH, 3, 255, 255, 255, 34);
                UiGfx::drawAARoundedBox(renderer, SCREEN_W - 11, thumbY, 6, thumbH, 3, 255, 62, 80, 235);
            }

            if (usingMask) {
                UiGfx::endMaskedGrid(renderer, TOP_BAR_H, currentScrollOffset > 1.0f);
            }
        }

        SDL_RenderSetClipRect(renderer, NULL);

        // 3) TOP FLOATING NAVIGATION BAR (Plump HTML-screenshot proportions: 54px nav track, 48px search/sort pills!)
        {
            const int barCenterY = 48;

            // Left: BIG 68px YamaNX logo (182x68) with soft dark drop-shadow (NO flashing)
            if (texLogo) {
                UiGfx::drawLogoWithShadow(renderer, texLogo, 20, barCenterY - 34, 68);
            } else {
                drawTextMidLeft("YamaNX", 24, barCenterY, colorWhite, fontBig);
            }

            // Center: Plump Spacious Nav Pill Track (x=220..848, h=54)
            int trackX = 220, trackH = 54, trackW = 628;
            int trackY = barCenterY - trackH / 2;
            UiGfx::drawAARoundedBox(renderer, trackX, trackY, trackW, trackH, 27, 12, 14, 22, 216);
            UiGfx::drawAARoundedBorder(renderer, trackX, trackY, trackW, trackH, 27, false, 255, 255, 255, 48);

            drawJoyConKey(230, barCenterY, "L", true, 27);
            drawJoyConKey(811, barCenterY, "R", true, 27);

            int targetTabX = 0, targetTabW = 78;
            getNavTabRect(selectedMenu, targetTabX, targetTabW);
            if (g_navPillX < 0.0f) { g_navPillX = (float)targetTabX; g_navPillW = (float)targetTabW; }
            g_navPillX += ((float)targetTabX - g_navPillX) * 0.26f;
            g_navPillW += ((float)targetTabW - g_navPillW) * 0.26f;

            int px = (int)g_navPillX;
            int pw = (int)g_navPillW;
            UiGfx::drawAAGlow(renderer, px, trackY + 6, pw, trackH - 12, 12, 230, 0, 18, 130);
            UiGfx::drawAARoundedBox(renderer, px, trackY + 6, pw, trackH - 12, 21, 230, 0, 18, 255);

            int installedCnt = 0;
            for (const auto& p : all_patches) { if (p.is_installed || p.game_installed) installedCnt++; }

            static const char* navLabels[6] = { "Keşfet", "Yeni", "Yüklü", "Favoriler", "Hakkında", "Ayarlar" };
            for (int m = 0; m < 6; m++) {
                int tx = 0, tw = 0;
                getNavTabRect(m, tx, tw);
                bool active = (selectedMenu == m);
                SDL_Color lblCol = active ? colorWhite : SDL_Color{178, 186, 210, 255};
                std::string label = navLabels[m];
                if (m == 2 && installedCnt > 0) label += " " + std::to_string(installedCnt);
                if (m == 3 && !g_favorites.empty()) label += " " + std::to_string((int)g_favorites.size());
                drawTextMidCentered(label.c_str(), tx + tw / 2, barCenterY, lblCol, fontBoldSmall);

                if (m == 5 && Updater::instance().isUpdateAvailable()) {
                    filledCircleRGBA(renderer, tx + tw - 8, trackY + 13, 4, 74, 222, 128, 255);
                }
            }

            // Right: Plump Ara (Y) pill (856..964, h=48) + (-) Sort pill (972..1084, h=48) + Clock & Sleek AA Battery (..1260)
            int sX = 856, sW = 108, sH = 48;
            int sY = barCenterY - sH / 2;
            bool hasQuery = !searchQuery.empty();
            UiGfx::drawAARoundedBox(renderer, sX, sY, sW, sH, 24,
                                    hasQuery ? 52 : 12, hasQuery ? 14 : 14, hasQuery ? 24 : 22, 216);
            UiGfx::drawAARoundedBorder(renderer, sX, sY, sW, sH, 24, false,
                                       hasQuery ? 255 : 255, hasQuery ? 64 : 255, hasQuery ? 80 : 255, hasQuery ? 155 : 48);
            drawMagnifierIcon(sX + 19, barCenterY, 255, 51, 71);
            std::string sTxt = hasQuery ? truncateUtf8ToWidth(searchQuery, fontBoldSmall, 44) : "Ara";
            drawTextMidLeft(sTxt.c_str(), sX + 33, barCenterY, colorWhite, fontBoldSmall);
            drawJoyConKey(sX + sW - 31, barCenterY, "Y", false, 24);

            int rX = 972, rW = 112, rH = 48;
            int rY = barCenterY - rH / 2;
            UiGfx::drawAARoundedBox(renderer, rX, rY, rW, rH, 24, 12, 14, 22, 216);
            UiGfx::drawAARoundedBorder(renderer, rX, rY, rW, rH, 24, false, 255, 255, 255, 48);
            drawJoyConKey(rX + 10, barCenterY, "-", true, 24);
            const char* sortShort = (currentSortMode == SORT_NAME_ASC) ? "A-Z" :
                                    (currentSortMode == SORT_NAME_DESC) ? "Z-A" :
                                    (currentSortMode == SORT_NEWEST) ? "Yeni" :
                                    (currentSortMode == SORT_OLDEST) ? "Eski" :
                                    (currentSortMode == SORT_SIZE_DESC) ? "Boyut-" :
                                    (currentSortMode == SORT_SIZE_ASC) ? "Boyut+" : "Puan";
            drawTextMidCentered(sortShort, rX + 38 + (rW - 44) / 2, barCenterY, colorWhite, fontBoldSmall);

            drawBatteryHud(SCREEN_W - 20, barCenterY);
        }

        // 4) SADE ALT KONTROL ÇUBUĞU (HTML-Exact 40px, Count only + Joy-Con keycaps)
        boxRGBA(renderer, 0, SCREEN_H - BOT_BAR_H, SCREEN_W, SCREEN_H, 7, 8, 14, 218);
        hlineRGBA(renderer, 0, SCREEN_W, SCREEN_H - BOT_BAR_H, 255, 255, 255, 22);

        {
            int leftX = 24;
            int barMidY = SCREEN_H - BOT_BAR_H / 2;
            if (currentState != STATE_HAKKINDA && currentState != STATE_AYARLAR) {
                char countText[64];
                if (currentState == STATE_YENI_EKLENENLER) {
                    snprintf(countText, sizeof(countText), "%d yeni yama", (int)filtered_patches.size());
                } else {
                    snprintf(countText, sizeof(countText), "%d yama", (int)filtered_patches.size());
                }
                int cw = 0, ch = 0;
                TTF_SizeUTF8(fontBoldSmall, countText, &cw, &ch);
                drawText(countText, leftX, barMidY - ch / 2, colorWhite, fontBoldSmall);
                leftX += cw + 16;
            }
            if (Updater::instance().isUpdateAvailable()) {
                std::string uTxt = "Güncelleme: " + Updater::instance().releaseInfo().tagName + " (Y)";
                int uw = 0, uh = 0;
                TTF_SizeUTF8(fontBoldTiny, uTxt.c_str(), &uw, &uh);
                int ubw = uw + 20, ubh = 24;
                UiGfx::drawAARoundedBox(renderer, leftX, barMidY - ubh / 2, ubw, ubh, 12, 34, 197, 94, 48);
                UiGfx::drawAARoundedBorder(renderer, leftX, barMidY - ubh / 2, ubw, ubh, 12, false, 34, 197, 94, 145);
                drawTextCentered(uTxt.c_str(), leftX + ubw / 2, barMidY - uh / 2, {134, 239, 172, 255}, fontBoldTiny);
                leftX += ubw + 10;
            }
            if (isAppletMode) {
                const char* appTxt = "Applet Modu — Tam RAM ile açmanız önerilir";
                int aw = 0, ah = 0;
                TTF_SizeUTF8(fontBoldTiny, appTxt, &aw, &ah);
                int abw = aw + 20, abh = 24;
                UiGfx::drawAARoundedBox(renderer, leftX, barMidY - abh / 2, abw, abh, 12, 230, 0, 18, 52);
                UiGfx::drawAARoundedBorder(renderer, leftX, barMidY - abh / 2, abw, abh, 12, false, 255, 82, 92, 165);
                drawTextCentered(appTxt, leftX + abw / 2, barMidY - ah / 2, {255, 190, 196, 255}, fontBoldTiny);
            }

            int curX = SCREEN_W - 24;
            if (currentState == STATE_HAKKINDA) {
                curX = drawJoyConTagRight(curX, barMidY, "+", "Çıkış", false);
                curX = drawJoyConTagRight(curX, barMidY, "L/R", "Sekme", true);
            } else if (currentState == STATE_AYARLAR) {
                curX = drawJoyConTagRight(curX, barMidY, "+", "Çıkış", false);
                curX = drawJoyConTagRight(curX, barMidY, "A", "Çalıştır", false);
                curX = drawJoyConTagRight(curX, barMidY, "D-Pad", "Gezin", true);
                curX = drawJoyConTagRight(curX, barMidY, "L/R", "Sekme", true);
            } else {
                curX = drawJoyConTagRight(curX, barMidY, "+", "Çıkış", false);
                if (!searchQuery.empty()) {
                    curX = drawJoyConTagRight(curX, barMidY, "B", "Temizle", false);
                }
                curX = drawJoyConTagRight(curX, barMidY, "Y", "Ara", false);
                curX = drawJoyConTagRight(curX, barMidY, "X", "Favori", false);
                curX = drawJoyConTagRight(curX, barMidY, "A", "İncele", false);
                curX = drawJoyConTagRight(curX, barMidY, "D-Pad", "Gezin", true);
            }
        }

        // 5) MODAL OVERLAYS (HTML-Exact Frosted Blur Backdrop + AA Dark Glass + Entrance Animation)
        if (activeModal != MODAL_NONE) {
            if (capturingModalBlur) {
                UiGfx::endModalSceneCaptureAndBlur(renderer, g_modalAnim);
            }
            Uint8 bgDimA = (Uint8)(g_modalAnim * 168.0f);
            boxRGBA(renderer, 0, 0, SCREEN_W, SCREEN_H, 6, 7, 12, bgDimA);

            bool hasModalDesc = (activeModal == MODAL_GAME_INFO && !activePatchCopy.description.empty());
            int bw = 640, bh = 380;
            if (activeModal == MODAL_GAME_INFO) {
                bw = 820; bh = 584;
            } else if (activeModal == MODAL_DOWNLOADING) {
                bw = 512; bh = 248;
            } else if (activeModal == MODAL_SORT) {
                bw = 560; bh = 428;
            } else if (activeModal == MODAL_SHORTCUT_INFO) {
                bw = 720; bh = 420;
            } else if (activeModal == MODAL_APPLET_WARNING) {
                bw = 780; bh = 496;
            } else if (activeModal == MODAL_REVIEWS) {
                bw = 960; bh = 580;
            }
            int animSlideY = (int)((1.0f - g_modalAnim) * 16.0f);
            int bx = (SCREEN_W - bw) / 2;
            int by = (SCREEN_H - bh) / 2 + animSlideY;

            // Deep drop shadow + AA rounded glass body + subtle white/14% crisp border
            UiGfx::drawAAGlow(renderer, bx, by + 6, bw, bh, 26, 0, 0, 0, 165);
            UiGfx::drawAARoundedBox(renderer, bx, by, bw, bh, 20, 15, 17, 26, 248);
            UiGfx::drawAARoundedBorder(renderer, bx, by, bw, bh, 20, false, 255, 255, 255, 36);
            
            if (activeModal == MODAL_GAME_INFO) {
                // --- ULTRA-CLEAN, SPACIOUS & ORGANIZED DETAIL + REVIEWS CARD (820x584) ---
                std::string tid = activePatchCopy.title_id;
                int covX = bx + 28, covY = by + 26, covW = 214, covH = 120;
                UiGfx::drawAAGlow(renderer, covX, covY + 4, covW, covH, 10, 0, 0, 0, 120);
                auto covIt = coverTextures.find(tid);
                if (covIt != coverTextures.end() && covIt->second) {
                    SDL_Rect cR = { covX, covY, covW, covH };
                    SDL_RenderCopy(renderer, covIt->second, NULL, &cR);
                } else {
                    UiGfx::drawAARoundedBox(renderer, covX, covY, covW, covH, 10, 26, 28, 44, 255);
                }
                UiGfx::drawAARoundedBorder(renderer, covX, covY, covW, covH, 10, false, 255, 255, 255, 42);

                bool isHighSize = false;
                if (activePatchCopy.size.find("GB") != std::string::npos || activePatchCopy.size.find("gb") != std::string::npos) {
                    float s_val = strtof(activePatchCopy.size.c_str(), NULL);
                    if (s_val >= 1.0f || s_val == 0.0f) isHighSize = true;
                } else if (activePatchCopy.size.find("MB") != std::string::npos || activePatchCopy.size.find("mb") != std::string::npos) {
                    float s_val = strtof(activePatchCopy.size.c_str(), NULL);
                    if (s_val >= 1000.0f) isHighSize = true;
                }
                if (isHighSize) {
                    UiGfx::drawAARoundedBox(renderer, covX + 8, covY + covH - 26, 94, 20, 6, 196, 98, 16, 240);
                    drawTextMidCentered("Büyük Boyut", covX + 55, covY + covH - 16, colorWhite, fontBoldTiny);
                }

                // Right Column (infoW = 532px): Title -> 3 Spacious Capsules (Yapımcı|Boyut, Yama|Oyun, Durum|Title ID)
                int infoX = bx + 260;
                int infoW = (bx + bw - 28) - infoX; // 532px

                // 1) Full Wrapped Game Name (up to 2 spacious lines)
                std::string wrappedTitle = wrapText(activePatchCopy.name, 45);
                size_t nl1 = wrappedTitle.find('\n');
                if (nl1 != std::string::npos) {
                    size_t nl2 = wrappedTitle.find('\n', nl1 + 1);
                    if (nl2 != std::string::npos) wrappedTitle = wrappedTitle.substr(0, nl2);
                }
                bool titleTwoLines = (nl1 != std::string::npos);
                drawText(wrappedTitle.c_str(), infoX, by + 22, colorWhite, fontMid);

                // Compute compatibility state
                std::string pV = activePatchCopy.patch_version;
                bool hasPatchVer = (!pV.empty() && pV != "\r");
                if (hasPatchVer && pV[0] != 'V' && pV[0] != 'v' && isdigit((unsigned char)pV[0])) pV = "v" + pV;
                bool hasGameVer = !deviceGameVersion.empty();
                std::string dV = deviceGameVersion;
                if (hasGameVer && dV[0] != 'V' && dV[0] != 'v' && isdigit((unsigned char)dV[0])) dV = "v" + dV;

                const char* compatTxt = "Belirsiz";
                SDL_Color compatCol = {245, 194, 90, 255};
                if (hasPatchVer && hasGameVer) {
                    if (isVersionCompatible(deviceGameVersion, activePatchCopy.patch_version)) {
                        compatTxt = "Uyumlu";
                        compatCol = {74, 222, 128, 255};
                    } else {
                        compatTxt = "Uyumsuz";
                        compatCol = {255, 105, 118, 255};
                    }
                }

                int lineH = fontTiny ? TTF_FontHeight(fontTiny) : 16;
                SDL_Color lblCol = {140, 148, 178, 255};
                int dummyH = 0;

                // Pixel-accurate 1-or-2-line UTF-8 splitter for long Yapımcı and long Yama version fields
                auto splitTwoLines = [&](const std::string& text, int maxW, std::string& outL1, std::string& outL2) {
                    outL1 = text;
                    outL2.clear();
                    int fullW = 0;
                    TTF_SizeUTF8(fontBoldTiny, text.c_str(), &fullW, &dummyH);
                    if (fullW <= maxW || maxW <= 40) return;
                    size_t bestBreak = 0, lastFit = 0, i = 0;
                    while (i < text.size()) {
                        unsigned char c = (unsigned char)text[i];
                        size_t clen = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
                        if (i + clen > text.size()) clen = text.size() - i;
                        size_t nextI = i + clen;
                        int pw = 0;
                        TTF_SizeUTF8(fontBoldTiny, text.substr(0, nextI).c_str(), &pw, &dummyH);
                        if (pw > maxW) break;
                        lastFit = nextI;
                        if (text[i] == ' ' || text[i] == '+' || text[i] == '/' || text[i] == ',' || text[i] == '-') {
                            bestBreak = nextI;
                        }
                        i = nextI;
                    }
                    size_t cutAt = (bestBreak > 0) ? bestBreak : lastFit;
                    if (cutAt == 0) cutAt = text.size();
                    outL1 = text.substr(0, cutAt);
                    while (!outL1.empty() && outL1.back() == ' ') outL1.pop_back();
                    if (cutAt < text.size()) {
                        outL2 = text.substr(cutAt);
                        while (!outL2.empty() && outL2.front() == ' ') outL2.erase(outL2.begin());
                        outL2 = truncateUtf8ToWidth(outL2, fontBoldTiny, maxW);
                    }
                };

                // --- Capsule 1: Yapımcı (massive ~355px + auto 2-line wrap!) | Boyut ---
                std::string makerFull = activePatchCopy.yapimci.empty() ? "Topluluk" : activePatchCopy.yapimci;
                std::string sizeStr = activePatchCopy.size.empty() ? "-" : activePatchCopy.size;
                int szLblW = 0, szValW = 0, mkLblW = 0;
                TTF_SizeUTF8(fontTiny, "Boyut:", &szLblW, &dummyH);
                TTF_SizeUTF8(fontBoldTiny, sizeStr.c_str(), &szValW, &dummyH);
                TTF_SizeUTF8(fontTiny, "Yapımcı:", &mkLblW, &dummyH);

                int boyutSegW = std::max(108, std::min(168, 12 + szLblW + 5 + szValW + 12));
                int boyutDivX = infoX + infoW - boyutSegW;
                int mkValX = infoX + 12 + mkLblW + 6;
                int mkAvailW = (boyutDivX - 10) - mkValX;
                std::string mkL1, mkL2;
                splitTwoLines(makerFull, mkAvailW, mkL1, mkL2);
                bool makerTwoLines = !mkL2.empty();

                int cap1Y = titleTwoLines ? (by + 74) : (by + 54);
                int cap1H = makerTwoLines ? 46 : 30;
                int cap1MidY = cap1Y + cap1H / 2;
                UiGfx::drawAARoundedBox(renderer, infoX, cap1Y, infoW, cap1H, 9, 255, 255, 255, 13);
                UiGfx::drawAARoundedBorder(renderer, infoX, cap1Y, infoW, cap1H, 9, false, 255, 255, 255, 26);
                vlineRGBA(renderer, boyutDivX, cap1Y + 6, cap1Y + cap1H - 6, 255, 255, 255, 24);

                if (makerTwoLines) {
                    drawText("Yapımcı:", infoX + 12, cap1Y + 6, lblCol, fontTiny);
                    drawText(mkL1.c_str(), mkValX, cap1Y + 6, colorWhite, fontBoldTiny);
                    drawText(mkL2.c_str(), mkValX, cap1Y + 24, colorWhite, fontBoldTiny);
                } else {
                    int r1Y = cap1MidY - lineH / 2;
                    drawText("Yapımcı:", infoX + 12, r1Y, lblCol, fontTiny);
                    drawText(mkL1.c_str(), mkValX, r1Y, colorWhite, fontBoldTiny);
                }
                {
                    int szY = cap1MidY - lineH / 2;
                    drawText("Boyut:", boyutDivX + 12, szY, lblCol, fontTiny);
                    std::string szCut = truncateUtf8ToWidth(sizeStr, fontBoldTiny, (infoX + infoW - 10) - (boyutDivX + 12 + szLblW + 5));
                    drawText(szCut.c_str(), boyutDivX + 12 + szLblW + 5, szY, colorWhite, fontBoldTiny);
                }

                // --- Capsule 2: Yama (massive ~360px + auto 2-line wrap!) | Oyun ---
                std::string yamaFull = hasPatchVer ? pV : "-";
                std::string oyunStr = hasGameVer ? dV : "Yok";
                int yamaLblW = 0, oyunLblW = 0, oyunValW = 0;
                TTF_SizeUTF8(fontTiny, "Yama:", &yamaLblW, &dummyH);
                TTF_SizeUTF8(fontTiny, "Oyun:", &oyunLblW, &dummyH);
                TTF_SizeUTF8(fontBoldTiny, oyunStr.c_str(), &oyunValW, &dummyH);

                int oyunSegW = std::max(108, std::min(168, 12 + oyunLblW + 5 + oyunValW + 12));
                int oyunDivX = infoX + infoW - oyunSegW;
                int yamaValX = infoX + 12 + yamaLblW + 6;
                int yamaAvailW = (oyunDivX - 10) - yamaValX;
                std::string ymL1, ymL2;
                splitTwoLines(yamaFull, yamaAvailW, ymL1, ymL2);
                bool yamaTwoLines = !ymL2.empty();

                int cap2Y = cap1Y + cap1H + 7;
                int cap2H = yamaTwoLines ? 46 : 30;
                int cap2MidY = cap2Y + cap2H / 2;
                UiGfx::drawAARoundedBox(renderer, infoX, cap2Y, infoW, cap2H, 9, 255, 255, 255, 13);
                UiGfx::drawAARoundedBorder(renderer, infoX, cap2Y, infoW, cap2H, 9, false, 255, 255, 255, 26);
                vlineRGBA(renderer, oyunDivX, cap2Y + 6, cap2Y + cap2H - 6, 255, 255, 255, 24);

                if (yamaTwoLines) {
                    drawText("Yama:", infoX + 12, cap2Y + 6, lblCol, fontTiny);
                    drawText(ymL1.c_str(), yamaValX, cap2Y + 6, hasPatchVer ? colorWhite : lblCol, fontBoldTiny);
                    drawText(ymL2.c_str(), yamaValX, cap2Y + 24, hasPatchVer ? colorWhite : lblCol, fontBoldTiny);
                } else {
                    int r2Y = cap2MidY - lineH / 2;
                    drawText("Yama:", infoX + 12, r2Y, lblCol, fontTiny);
                    drawText(ymL1.c_str(), yamaValX, r2Y, hasPatchVer ? colorWhite : lblCol, fontBoldTiny);
                }
                {
                    int oyY = cap2MidY - lineH / 2;
                    drawText("Oyun:", oyunDivX + 12, oyY, lblCol, fontTiny);
                    std::string dvCut = truncateUtf8ToWidth(oyunStr, fontBoldTiny, (infoX + infoW - 10) - (oyunDivX + 12 + oyunLblW + 5));
                    drawText(dvCut.c_str(), oyunDivX + 12 + oyunLblW + 5, oyY, hasGameVer ? colorWhite : lblCol, fontBoldTiny);
                }

                // --- Capsule 3: Durum | Title ID (huge room, crisp label + cyan ID, ZERO overflow!) ---
                int cap3Y = cap2Y + cap2H + 7;
                int cap3H = 30;
                int cap3MidY = cap3Y + cap3H / 2;
                int r3Y = cap3MidY - lineH / 2;
                int c3DivX = infoX + 150;

                UiGfx::drawAARoundedBox(renderer, infoX, cap3Y, infoW, cap3H, 9, 255, 255, 255, 13);
                UiGfx::drawAARoundedBorder(renderer, infoX, cap3Y, infoW, cap3H, 9, false, 255, 255, 255, 26);
                vlineRGBA(renderer, c3DivX, cap3Y + 6, cap3Y + cap3H - 6, 255, 255, 255, 24);

                filledCircleRGBA(renderer, infoX + 16, cap3MidY, 4, compatCol.r, compatCol.g, compatCol.b, 255);
                drawText(compatTxt, infoX + 27, r3Y, compatCol, fontBoldTiny);

                {
                    int tidLblW = 0;
                    TTF_SizeUTF8(fontTiny, "Title ID:", &tidLblW, &dummyH);
                    drawText("Title ID:", c3DivX + 14, r3Y, lblCol, fontTiny);
                    drawText(activePatchCopy.title_id.c_str(), c3DivX + 14 + tidLblW + 6, r3Y, {0, 210, 255, 255}, fontBoldTiny);
                }

                int topContentBottom = std::max(covY + covH, cap3Y + cap3H);

                // Optional Clean Note Strip (only when description exists)
                if (hasModalDesc) {
                    int nY = topContentBottom + 12, nH = 32;
                    UiGfx::drawAARoundedBox(renderer, bx + 28, nY, bw - 56, nH, 9, 245, 194, 90, 22);
                    UiGfx::drawAARoundedBorder(renderer, bx + 28, nY, bw - 56, nH, 9, false, 245, 194, 90, 75);
                    std::string cleanDesc = activePatchCopy.description;
                    for (char& ch : cleanDesc) { if (ch == '\n' || ch == '\r') ch = ' '; }
                    std::string descCut = truncateUtf8ToWidth("Not: " + cleanDesc, fontSmall, bw - 80);
                    drawTextMidLeft(descCut.c_str(), bx + 40, nY + nH / 2, {245, 220, 155, 255}, fontSmall);
                    topContentBottom = nY + nH;
                }

                // Spacious Action Row (356 + 12 + 248 + 12 + 136 = 764px exact for bw=820!)
                int actY = topContentBottom + 14;
                int actH = 46;
                int actMidY = actY + actH / 2;
                int btn1X = bx + 28, btn1W = 356;
                int btn2X = btn1X + btn1W + 12, btn2W = 248;
                int btn3X = btn2X + btn2W + 12, btn3W = 136;

                // Button 1: "İndir" / "Kaldır" + Soft-Shadowed (A) Button!
                {
                    const char* b1Lbl = activePatchCopy.is_installed ? "Kaldır" : "İndir";
                    Uint8 r1 = activePatchCopy.is_installed ? 198 : 230;
                    Uint8 g1 = activePatchCopy.is_installed ? 34 : 0;
                    Uint8 b1 = activePatchCopy.is_installed ? 48 : 18;
                    UiGfx::drawAAGlow(renderer, btn1X, actY, btn1W, actH, 10, r1, g1, b1, 110);
                    UiGfx::drawAARoundedBox(renderer, btn1X, actY, btn1W, actH, 23, r1, g1, b1, 255);
                    int tw = 0, th = 0; TTF_SizeUTF8(fontBoldSmall, b1Lbl, &tw, &th);
                    int groupW = tw + 12 + 24;
                    int gx = btn1X + (btn1W - groupW) / 2;
                    drawTextMidLeft(b1Lbl, gx, actMidY, colorWhite, fontBoldSmall);
                    drawJoyConKey(gx + tw + 12, actMidY, "A", false, 24, true);
                }

                // Button 2: Favori / Favorilerde (X)
                {
                    const char* b2Lbl = activePatchCopy.is_favorited ? "Favorilerde" : "Favori Ekle";
                    if (activePatchCopy.is_favorited) {
                        UiGfx::drawAAGlow(renderer, btn2X, actY, btn2W, actH, 10, 245, 194, 90, 72);
                        UiGfx::drawAARoundedBox(renderer, btn2X, actY, btn2W, actH, 23, 245, 194, 90, 50);
                        UiGfx::drawAARoundedBorder(renderer, btn2X, actY, btn2W, actH, 23, false, 245, 194, 90, 235);
                    } else {
                        UiGfx::drawAARoundedBox(renderer, btn2X, actY, btn2W, actH, 23, 255, 255, 255, 20);
                        UiGfx::drawAARoundedBorder(renderer, btn2X, actY, btn2W, actH, 23, false, 255, 255, 255, 42);
                    }
                    int tw = 0, th = 0; TTF_SizeUTF8(fontBoldSmall, b2Lbl, &tw, &th);
                    int groupW = 14 + 8 + tw + 10 + 22;
                    int gx = btn2X + (btn2W - groupW) / 2;
                    drawStarIcon(renderer, gx + 7, actMidY, 6,
                                 activePatchCopy.is_favorited ? 245 : 170,
                                 activePatchCopy.is_favorited ? 194 : 178,
                                 activePatchCopy.is_favorited ? 90 : 204, 255);
                    drawTextMidLeft(b2Lbl, gx + 22, actMidY,
                                    activePatchCopy.is_favorited ? SDL_Color{245, 194, 90, 255} : SDL_Color{232, 236, 248, 255},
                                    fontBoldSmall);
                    drawJoyConKey(gx + 22 + tw + 10, actMidY, "X", false, 22, false);
                }

                // Button 3: Geri (B)
                {
                    UiGfx::drawAARoundedBox(renderer, btn3X, actY, btn3W, actH, 23, 255, 255, 255, 18);
                    UiGfx::drawAARoundedBorder(renderer, btn3X, actY, btn3W, actH, 23, false, 255, 255, 255, 34);
                    int tw = 0, th = 0; TTF_SizeUTF8(fontBoldSmall, "Geri", &tw, &th);
                    int groupW = tw + 10 + 22;
                    int gx = btn3X + (btn3W - groupW) / 2;
                    drawTextMidLeft("Geri", gx, actMidY, {205, 210, 232, 255}, fontBoldSmall);
                    drawJoyConKey(gx + tw + 10, actMidY, "B", false, 22, false);
                }

                // Clean Separated Reviews Section (generous vertical breathing room!)
                int trayY = actY + actH + 18;
                boxRGBA(renderer, bx + 1, trayY, bx + bw - 2, by + bh - 14, 0, 0, 0, 62);
                hlineRGBA(renderer, bx + 1, bx + bw - 2, trayY, 255, 255, 255, 24);

                int revHdrMidY = trayY + 26;
                if (activePatchCopy.rating_count > 0) {
                    drawStarIcon(renderer, bx + 36, revHdrMidY, 7, 245, 194, 90, 255);
                    char avgBuf[24];
                    snprintf(avgBuf, sizeof(avgBuf), "%.1f / 5", activePatchCopy.rating_avg);
                    int aw = 0, ah = 0; TTF_SizeUTF8(fontMid, avgBuf, &aw, &ah);
                    drawTextMidLeft(avgBuf, bx + 50, revHdrMidY, {245, 194, 90, 255}, fontMid);
                    char cntBuf[48];
                    snprintf(cntBuf, sizeof(cntBuf), "(%d oy)", activePatchCopy.rating_count);
                    drawTextMidLeft(cntBuf, bx + 58 + aw, revHdrMidY, {168, 176, 202, 255}, fontSmall);
                } else {
                    drawTextMidLeft("Topluluk Değerlendirmeleri", bx + 28, revHdrMidY, {212, 216, 236, 255}, fontBoldSmall);
                }

                {
                    const char* lblTxt = "Puan & Yorum:";
                    const char* urlTxt = "sertay1.github.io/YamaNX";
                    int lblW = 0, lblH = 0, urlW = 0, urlH = 0;
                    TTF_SizeUTF8(fontSmall, lblTxt, &lblW, &lblH);
                    TTF_SizeUTF8(fontBoldSmall, urlTxt, &urlW, &urlH);
                    int fh = fontSmall ? TTF_FontHeight(fontSmall) : 18;
                    int txtY = revHdrMidY - fh / 2;
                    int urlX = bx + bw - 28 - urlW;
                    int lblX = urlX - 6 - lblW;
                    // Kutu olmadan temiz tipografik vurgu: cyan nokta + etiket + altı çizili parlak link
                    filledCircleRGBA(renderer, lblX - 10, revHdrMidY, 3, 64, 206, 255, 255);
                    aacircleRGBA(renderer, lblX - 10, revHdrMidY, 3, 64, 206, 255, 180);
                    drawText(lblTxt, lblX, txtY, {178, 186, 214, 255}, fontSmall);
                    drawText(urlTxt, urlX, txtY, {78, 212, 255, 255}, fontBoldSmall);
                    hlineRGBA(renderer, urlX, urlX + urlW - 1, txtY + fh - 1, 78, 212, 255, 130);
                }

                hlineRGBA(renderer, bx + 28, bx + bw - 28, trayY + 52, 255, 255, 255, 16);

                // Roomy, Readable, Emoji-Safe 2-Line Reviews List (strictly locked scroll!)
                int listX = bx + 28;
                int listY = trayY + 58;
                int listW = bw - 56;
                int listH = (by + bh - 18) - listY;

                bool loadingSnap = false;
                bool errorSnap = false;
                std::vector<PatchReview> revsSnap;
                {
                    std::lock_guard<std::mutex> lk(g_reviewsMutex);
                    loadingSnap = g_reviewsLoading;
                    errorSnap = g_reviewsError;
                    revsSnap = g_currentReviews;
                }

                std::vector<std::string> wrappedBodies;
                std::vector<int> rowHeights;
                int totalRevH = 0;
                if (!loadingSnap && !errorSnap && !revsSnap.empty()) {
                    wrappedBodies.reserve(revsSnap.size());
                    rowHeights.reserve(revsSnap.size());
                    for (const auto& rev : revsSnap) {
                        std::string cleanText = sanitizeReviewText(rev.text);
                        std::string bTxt = cleanText.empty() ? "Sadece puan verdi" : wrapText(cleanText, 78);
                        int lines = 1;
                        for (char ch : bTxt) if (ch == '\n') lines++;
                        if (lines > 4) lines = 4;
                        int rh = 36 + lines * 22 + 14;
                        wrappedBodies.push_back(bTxt);
                        rowHeights.push_back(rh);
                        totalRevH += rh;
                    }
                }
                g_reviewsMaxScroll = std::max(0, totalRevH - listH);
                if (g_reviewsScrollY > g_reviewsMaxScroll) g_reviewsScrollY = g_reviewsMaxScroll;
                if (g_reviewsScrollY < 0) g_reviewsScrollY = 0;

                SDL_Rect revClip = { listX, listY, listW, listH };
                SDL_RenderSetClipRect(renderer, &revClip);

                if (loadingSnap) {
                    drawTextMidCentered("Yorumlar yükleniyor...", listX + listW / 2, listY + listH / 2, {168, 174, 200, 255}, fontSmall);
                } else if (errorSnap) {
                    drawTextMidCentered("Yorumlar yüklenemedi — yeniden denemek için (Y) basın.", listX + listW / 2, listY + listH / 2, {255, 138, 148, 255}, fontSmall);
                } else if (revsSnap.empty()) {
                    drawTextMidCentered("Henüz puan veya yorum yapılmamış.", listX + listW / 2, listY + listH / 2, {154, 162, 188, 255}, fontSmall);
                } else {
                    int curY = listY - g_reviewsScrollY;
                    int itemW = (g_reviewsMaxScroll > 0) ? (listW - 14) : listW;
                    for (size_t ri = 0; ri < revsSnap.size(); ri++) {
                        const auto& rev = revsSnap[ri];
                        int rh = rowHeights[ri];
                        if (curY + rh >= listY - 8 && curY <= listY + listH + 8) {
                            if (ri > 0) {
                                hlineRGBA(renderer, listX, listX + itemW, curY, 255, 255, 255, 16);
                            }
                            int hdrMidY = curY + 20;
                            std::string cleanAuthor = sanitizeReviewText(rev.name);
                            if (cleanAuthor.empty()) cleanAuthor = "Kullanıcı";
                            SDL_Color nameCol = rev.is_staff ? SDL_Color{74, 222, 128, 255} : colorWhite;
                            drawTextMidLeft(cleanAuthor.c_str(), listX + 2, hdrMidY, nameCol, fontBoldSmall);
                            int nw = 0, nh = 0;
                            TTF_SizeUTF8(fontBoldSmall, cleanAuthor.c_str(), &nw, &nh);
                            int cX = listX + 12 + nw;

                            if (rev.is_staff) {
                                const char* devLbl = "Geliştirici";
                                int dw = 0, dh = 0;
                                TTF_SizeUTF8(fontBoldTiny, devLbl, &dw, &dh);
                                UiGfx::drawAARoundedBox(renderer, cX, hdrMidY - 10, dw + 14, 20, 10, 34, 197, 94, 52);
                                drawTextMidCentered(devLbl, cX + (dw + 14) / 2, hdrMidY, {110, 231, 183, 255}, fontBoldTiny);
                                cX += dw + 24;
                            }
                            if (rev.stars >= 1 && rev.stars <= 5) {
                                for (int s = 0; s < 5; s++) {
                                    bool on = (s < rev.stars);
                                    drawStarIcon(renderer, cX + s * 15 + 6, hdrMidY, 6,
                                                 on ? 245 : 64, on ? 194 : 68, on ? 90 : 88, 255);
                                }
                            }

                            SDL_Color bodyCol = rev.text.empty() ? SDL_Color{136, 144, 174, 255} : SDL_Color{226, 230, 246, 255};
                            drawText(wrappedBodies[ri].c_str(), listX + 2, curY + 38, bodyCol, fontSmall);
                        }
                        curY += rh;
                    }

                    if (g_reviewsMaxScroll > 0) {
                        int sbX = listX + listW - 6;
                        int thumbH = std::max(30, (listH * listH) / totalRevH);
                        int thumbY = listY + (g_reviewsScrollY * (listH - thumbH)) / g_reviewsMaxScroll;
                        UiGfx::drawAARoundedBox(renderer, sbX, listY, 6, listH, 3, 255, 255, 255, 32);
                        UiGfx::drawAARoundedBox(renderer, sbX, thumbY, 6, thumbH, 3, 255, 62, 80, 225);
                    }
                }
                SDL_RenderSetClipRect(renderer, NULL);

            } else if (activeModal == MODAL_REVIEWS) {
                std::string titleHdr = truncateUtf8ToWidth(activePatchCopy.name, fontMid, bw - 180);
                drawText(titleHdr.c_str(), bx + 28, by + 20, colorWhite, fontMid);
                UiGfx::drawAARoundedBox(renderer, bx + bw - 134, by + 18, 110, 36, 12, 34, 37, 56, 255);
                drawTextCentered("Geri (B)", bx + bw - 79, by + 27, colorWhite, fontSmall);

            } else if (activeModal == MODAL_DOWNLOADING) {
                // HTML-exact sleek compact download modal (512x248)
                int centerX = bx + bw / 2;
                std::string titleCut = truncateUtf8ToWidth(activePatchCopy.name, fontMid, bw - 48);

                float targetProg = (float)downloadProgress.load();
                if (targetProg <= 0.0f) g_dlVisualProg = 0.0f;
                else g_dlVisualProg += (targetProg - g_dlVisualProg) * 0.22f;
                if (g_dlVisualProg > 100.0f) g_dlVisualProg = 100.0f;

                drawTextCentered(titleCut.c_str(), centerX, by + 28, colorWhite, fontMid);

                std::string statusSnap = getDownloadStatus();
                bool isErr = (statusSnap.rfind("HATA:", 0) == 0);
                bool isDone = (downloadProgress == 100 && !isDownloading && !isErr);
                SDL_Color stCol = isDone ? SDL_Color{74, 222, 128, 255} : (isErr ? SDL_Color{248, 113, 113, 255} : SDL_Color{161, 169, 194, 255});
                drawTextCentered(statusSnap.c_str(), centerX, by + 62, stCol, fontSmall);

                int barW = bw - 64, barH = 14;
                int barX = bx + 32, barY = by + 110;
                UiGfx::drawAARoundedBox(renderer, barX, barY, barW, barH, 7, 255, 255, 255, 24);

                if (g_dlVisualProg > 0.5f) {
                    int fillW = std::max(14, (int)((g_dlVisualProg * (float)barW) / 100.0f));
                    if (fillW > barW) fillW = barW;
                    Uint8 fR = isDone ? 34 : 230;
                    Uint8 fG = isDone ? 197 : 18;
                    Uint8 fB = isDone ? 94 : 36;
                    UiGfx::drawAAGlow(renderer, barX, barY, fillW, barH, 10, fR, fG, fB, 110);
                    UiGfx::drawAARoundedBox(renderer, barX, barY, fillW, barH, 7, fR, fG, fB, 255);
                    if (isDownloading && !cancelDownload) {
                        SDL_Rect shClip = { barX, barY, fillW, barH };
                        SDL_RenderSetClipRect(renderer, &shClip);
                        int shX = barX - 60 + (int)(fmodf((float)SDL_GetTicks() * 0.34f, (float)(barW + 120)));
                        UiGfx::drawAARoundedBox(renderer, shX, barY, 54, barH, 7, 255, 255, 255, 95);
                        SDL_RenderSetClipRect(renderer, NULL);
                    }
                }

                char progStr[32];
                snprintf(progStr, sizeof(progStr), "%%%d", (int)downloadProgress);
                int pw = 0, ph = 0;
                TTF_SizeUTF8(fontBoldSmall, progStr, &pw, &ph);
                drawText(isDone ? "Kurulum tamamlandı" : "İşlem devam ediyor...", barX, barY + 24, {161, 169, 194, 255}, fontTiny);
                drawText(progStr, barX + barW - pw, barY + 22, colorWhite, fontBoldSmall);

                int btnY = by + 182, btnW = 196, btnH = 38;
                int btnX = centerX - btnW / 2;
                if (downloadProgress < 100 && !cancelDownload && isDownloading) {
                    UiGfx::drawAARoundedBox(renderer, btnX, btnY, btnW, btnH, 19, 255, 255, 255, 24);
                    UiGfx::drawAARoundedBorder(renderer, btnX, btnY, btnW, btnH, 19, false, 255, 255, 255, 42);
                    drawTextCentered("İptal Et (B)", centerX, btnY + 9, colorWhite, fontBoldSmall);
                } else if (downloadProgress == 100 || !isDownloading) {
                    UiGfx::drawAARoundedBox(renderer, btnX, btnY, btnW, btnH, 19, isDone ? 22 : 230, isDone ? 163 : 0, isDone ? 74 : 18, 255);
                    drawTextCentered("Tamam (A)", centerX, btnY + 9, colorWhite, fontBoldSmall);
                }
            } else if (activeModal == MODAL_UPDATE_AVAILABLE) {
                ReleaseInfo rInfo = Updater::instance().releaseInfo();
                int centerX = bx + bw / 2;
                
                drawTextCentered("YENİ GÜNCELLEME MEVCUT!", centerX, by + 24, colorWhite, fontMid);
                std::string verText = "Mevcut: v" + Updater::instance().currentVersion() + "  ->  Yeni: " + rInfo.tagName;
                drawTextCentered(verText.c_str(), centerX, by + 54, {161, 169, 194, 255}, fontSmall);
                hlineRGBA(renderer, bx + 28, bx + bw - 28, by + 80, 255, 255, 255, 24);
                
                int noteX = bx + 28, noteY = by + 94, noteW = bw - 56, noteH = 188;
                UiGfx::drawAARoundedBox(renderer, noteX, noteY, noteW, noteH, 12, 10, 11, 18, 255);
                UiGfx::drawAARoundedBorder(renderer, noteX, noteY, noteW, noteH, 12, false, 255, 255, 255, 24);
                
                std::string notes = rInfo.body.empty() ? "Değişiklik notu belirtilmemiş." : rInfo.body;
                std::string wrappedNotes = wrapText(notes, 54);
                SDL_Rect noteClip = { noteX + 10, noteY + 10, noteW - 20, noteH - 20 };
                SDL_RenderSetClipRect(renderer, &noteClip);
                drawText(wrappedNotes.c_str(), noteX + 14, noteY + 12, {220, 224, 242, 255}, fontSmall);
                SDL_RenderSetClipRect(renderer, NULL);
                
                int btnW = 200, btnH = 42, btnA_X = bx + 80, btnB_X = bx + bw - btnW - 80, btnY = by + 308;
                UiGfx::drawAARoundedBox(renderer, btnA_X, btnY, btnW, btnH, 21, 34, 197, 94, 255);
                drawTextCentered("Güncelle (A)", btnA_X + btnW / 2, btnY + 11, {12, 20, 14, 255}, fontBoldSmall);
                
                UiGfx::drawAARoundedBox(renderer, btnB_X, btnY, btnW, btnH, 21, 255, 255, 255, 22);
                UiGfx::drawAARoundedBorder(renderer, btnB_X, btnY, btnW, btnH, 21, false, 255, 255, 255, 38);
                drawTextCentered("Geç (B)", btnB_X + btnW / 2, btnY + 11, colorWhite, fontBoldSmall);
                
            } else if (activeModal == MODAL_UPDATE_DOWNLOADING) {
                UpdateState us = Updater::instance().state();
                int centerX = bx + bw / 2;
                
                drawTextCentered("UYGULAMA GÜNCELLENİYOR", centerX, by + 34, colorWhite, fontMid);
                std::string msg = Updater::instance().statusMessage();
                drawTextCentered(msg.c_str(), centerX, by + 124, {212, 216, 236, 255}, fontMid);
                
                int barY = by + 178, barW = 540, barH = 18, barX = bx + (bw - barW) / 2;
                UiGfx::drawAARoundedBox(renderer, barX, barY, barW, barH, 9, 255, 255, 255, 24);
                
                int prog = Updater::instance().progress();
                if (prog > 0) {
                    int fillW = std::max(14, (prog * barW) / 100);
                    UiGfx::drawAARoundedBox(renderer, barX, barY, fillW, barH, 9,
                                            (us == UpdateState::Installed) ? 34 : 230,
                                            (us == UpdateState::Installed) ? 197 : 14,
                                            (us == UpdateState::Installed) ? 94 : 32, 255);
                }
                
                char progStr[32];
                snprintf(progStr, sizeof(progStr), "%%%d", prog);
                drawTextCentered(progStr, centerX, barY + 28, colorWhite, fontBoldSmall);
                
                int btnY = by + 292, btnW = 240, btnH = 42, btnX = bx + (bw - btnW) / 2;
                if (us == UpdateState::Downloading) {
                    UiGfx::drawAARoundedBox(renderer, btnX, btnY, btnW, btnH, 21, 255, 255, 255, 22);
                    drawTextCentered("İptal Et (B)", centerX, btnY + 11, colorWhite, fontBoldSmall);
                } else if (us == UpdateState::Installed) {
                    UiGfx::drawAARoundedBox(renderer, btnX, btnY, btnW, btnH, 21, 34, 197, 94, 255);
                    drawTextCentered("Yeniden Başlat (A)", centerX, btnY + 11, {12, 20, 14, 255}, fontBoldSmall);
                } else if (us == UpdateState::Error) {
                    UiGfx::drawAARoundedBox(renderer, btnX, btnY, btnW, btnH, 21, 196, 36, 48, 255);
                    drawTextCentered("Kapat (B)", centerX, btnY + 11, colorWhite, fontBoldSmall);
                }
            } else if (activeModal == MODAL_SORT) {
                int centerX = bx + bw / 2;
                drawTextCentered("Sıralama Seçenekleri", centerX, by + 20, colorWhite, fontMid);
                hlineRGBA(renderer, bx + 24, bx + bw - 24, by + 56, 255, 255, 255, 24);
                
                for (int i = 0; i < SORT_OPTIONS_COUNT; i++) {
                    int optY = by + 68 + i * 48;
                    int optH = 40;
                    int optX = bx + 24;
                    int optW = bw - 48;
                    
                    bool isCursor = (i == sortModalSelection);
                    bool isCurrent = (g_sortOptions[i].mode == currentSortMode);
                    
                    if (isCursor) {
                        UiGfx::drawAAGlow(renderer, optX, optY, optW, optH, 8, 230, 0, 18, 68);
                        UiGfx::drawAARoundedBox(renderer, optX, optY, optW, optH, 12, 46, 16, 24, 240);
                        UiGfx::drawAARoundedBorder(renderer, optX, optY, optW, optH, 12, true, 255, 51, 71, 240);
                    } else {
                        UiGfx::drawAARoundedBox(renderer, optX, optY, optW, optH, 12, 255, 255, 255, 12);
                        UiGfx::drawAARoundedBorder(renderer, optX, optY, optW, optH, 12, false, 255, 255, 255, 22);
                    }
                    
                    SDL_Color textColor = isCursor ? colorWhite : SDL_Color{174, 180, 204, 255};
                    drawText(g_sortOptions[i].label, optX + 18, optY + 10, textColor, isCursor ? fontBoldSmall : fontSmall);
                    
                    int cx = optX + optW - 24;
                    int cy = optY + optH / 2;
                    if (isCurrent) {
                        filledCircleRGBA(renderer, cx, cy, 9, 34, 197, 94, 255);
                        drawCheckmark(cx, cy, 255, 255, 255);
                    }
                }
            } else if (activeModal == MODAL_SHORTCUT_INFO) {
                int centerX = bx + bw / 2;
                bool isSuccess = isShortcutInstalled();

                if (isSuccess) {
                    const char* title = "Kısayol Switch Ana Menüsüne Eklendi!";
                    int tw = 0, th = 0;
                    TTF_SizeUTF8(fontMid, title, &tw, &th);
                    int badgeR = 11, spacing = 12;
                    int totalW = tw + spacing + badgeR * 2;
                    int startTitleX = centerX - totalW / 2;
                    drawText(title, startTitleX, by + 28, colorWhite, fontMid);
                    int badgeX = startTitleX + tw + spacing + badgeR;
                    int badgeY = by + 28 + th / 2;
                    filledCircleRGBA(renderer, badgeX, badgeY, badgeR, 34, 197, 94, 255);
                    drawCheckmark(badgeX, badgeY, 255, 255, 255);
                } else {
                    drawTextCentered("Ana Menü Kısayolu", centerX, by + 28, colorWhite, fontMid);
                }

                hlineRGBA(renderer, bx + 32, bx + bw - 32, by + 72, 255, 255, 255, 24);

                int cardX = bx + 32, cardY = by + 90, cardW = bw - 64, cardH = 225;
                UiGfx::drawAARoundedBox(renderer, cardX, cardY, cardW, cardH, 14, 10, 11, 18, 255);
                UiGfx::drawAARoundedBorder(renderer, cardX, cardY, cardW, cardH, 14, false, 255, 255, 255, 24);

                if (isSuccess) {
                    drawTextCentered("Artık Switch Ana Menüsünden YamaNX'i\ndirekt olarak başlatabilirsiniz!", centerX, cardY + 80, {220, 224, 240, 255}, fontMid);
                } else {
                    std::string wrappedMsg = wrapText(g_shortcutStatusMsg, 56);
                    drawText(wrappedMsg.c_str(), cardX + 24, cardY + 24, colorWhite, fontSmall);
                }

                std::string installer = findInstallerNroPath();
                bool canLaunchInstaller = !isShortcutInstalled() && !installer.empty();
                int btnH = 42, btnY = by + bh - 64;

                if (canLaunchInstaller) {
                    std::string instName = getInstallerName(installer);
                    std::string launchBtnText = instName + "'ı Başlat (X)";
                    int btnW1 = 280, btnX1 = centerX - btnW1 - 10;
                    UiGfx::drawAARoundedBox(renderer, btnX1, btnY, btnW1, btnH, 21, 34, 197, 94, 255);
                    drawTextCentered(launchBtnText.c_str(), btnX1 + btnW1 / 2, btnY + 11, {12, 20, 14, 255}, fontBoldSmall);

                    int btnW2 = 180, btnX2 = centerX + 10;
                    UiGfx::drawAARoundedBox(renderer, btnX2, btnY, btnW2, btnH, 21, 255, 255, 255, 22);
                    drawTextCentered("Tamam (B)", btnX2 + btnW2 / 2, btnY + 11, colorWhite, fontBoldSmall);
                } else {
                    int btnW = 200, btnX = centerX - btnW / 2;
                    UiGfx::drawAARoundedBox(renderer, btnX, btnY, btnW, btnH, 21, isSuccess ? 34 : 230, isSuccess ? 197 : 0, isSuccess ? 94 : 18, 255);
                    drawTextCentered(isSuccess ? "Harika!" : "Tamam", centerX, btnY + 11, isSuccess ? SDL_Color{12, 20, 14, 255} : colorWhite, fontBoldSmall);
                }
            } else if (activeModal == MODAL_APPLET_WARNING) {
                int centerX = bx + bw / 2;

                // Modern Header: Centered Amber Badge + Title
                const char* hdrTitle = "APPLET MODU UYARISI";
                int htw = 0, hth = 0;
                TTF_SizeUTF8(fontMid, hdrTitle, &htw, &hth);
                int hdrGroupW = 28 + 12 + htw;
                int hdrX = centerX - hdrGroupW / 2;
                int hdrMidY = by + 36;
                UiGfx::drawAAGlow(renderer, hdrX, hdrMidY - 14, 28, 28, 8, 245, 194, 90, 90);
                filledCircleRGBA(renderer, hdrX + 14, hdrMidY, 13, 245, 194, 90, 255);
                thickLineRGBA(renderer, hdrX + 14, hdrMidY - 7, hdrX + 14, hdrMidY + 1, 2, 18, 18, 24, 255);
                filledCircleRGBA(renderer, hdrX + 14, hdrMidY + 6, 2, 18, 18, 24, 255);
                drawTextMidLeft(hdrTitle, hdrX + 40, hdrMidY, {245, 194, 90, 255}, fontMid);

                hlineRGBA(renderer, bx + 32, bx + bw - 32, by + 68, 255, 255, 255, 22);

                drawTextMidCentered("YamaNX şu anda kısıtlı bellek (Applet) modunda çalışıyor.", centerX, by + 90, colorWhite, fontBoldSmall);
                drawTextMidCentered("Bu modda indirme ve kurulum sırasında çökme / bellek hataları yaşanabilir.", centerX, by + 114, {178, 186, 212, 255}, fontSmall);

                int boxW = bw - 64, boxX = bx + 32;

                // 1. YÖNTEM (ÖNERİLEN) — dynamically measured pill width (ZERO text overflow!)
                int m1_y = by + 140, m1_h = 114;
                UiGfx::drawAARoundedBox(renderer, boxX, m1_y, boxW, m1_h, 16, 28, 16, 22, 238);
                UiGfx::drawAARoundedBorder(renderer, boxX, m1_y, boxW, m1_h, 16, false, 255, 51, 71, 145);
                {
                    const char* tag1 = "1. YÖNTEM (ÖNERİLEN)";
                    int t1w = 0, t1h = 0; TTF_SizeUTF8(fontBoldTiny, tag1, &t1w, &t1h);
                    int p1W = t1w + 28, p1H = 26;
                    UiGfx::drawAARoundedBox(renderer, boxX + 20, m1_y + 14, p1W, p1H, 13, 230, 0, 18, 255);
                    drawTextMidCentered(tag1, boxX + 20 + p1W / 2, m1_y + 14 + p1H / 2, colorWhite, fontBoldTiny);
                    drawTextMidLeft("Ayarlar menüsünden 'Kısayol Oluştur' ile ana menüye YamaNX ekleyin.", boxX + 20, m1_y + 62, colorWhite, fontSmall);
                    drawTextMidLeft("Kısayol sayesinde uygulamayı doğrudan tam yetkiyle başlatabilirsiniz.", boxX + 20, m1_y + 88, {182, 190, 216, 255}, fontSmall);
                }

                // 2. YÖNTEM (OYUNLA AÇMA) — dynamically measured pill width (ZERO text overflow!)
                int m2_y = m1_y + m1_h + 16, m2_h = 114;
                UiGfx::drawAARoundedBox(renderer, boxX, m2_y, boxW, m2_h, 16, 18, 22, 36, 238);
                UiGfx::drawAARoundedBorder(renderer, boxX, m2_y, boxW, m2_h, 16, false, 88, 101, 242, 150);
                {
                    const char* tag2 = "2. YÖNTEM (OYUNLA AÇMA)";
                    int t2w = 0, t2h = 0; TTF_SizeUTF8(fontBoldTiny, tag2, &t2w, &t2h);
                    int p2W = t2w + 28, p2H = 26;
                    UiGfx::drawAARoundedBox(renderer, boxX + 20, m2_y + 14, p2W, p2H, 13, 88, 101, 242, 255);
                    drawTextMidCentered(tag2, boxX + 20 + p2W / 2, m2_y + 14 + p2H / 2, colorWhite, fontBoldTiny);
                    drawTextMidLeft("Konsolunuzdaki herhangi bir oyunu başlatırken [R] tuşuna basılı tutun.", boxX + 20, m2_y + 62, colorWhite, fontSmall);
                    drawTextMidLeft("Açılan tam yetkili Homebrew menüsünden YamaNX'e giriş yapın.", boxX + 20, m2_y + 88, {182, 190, 216, 255}, fontSmall);
                }

                // Modern glowing emerald "Anladım (A)" button
                int btnW = 220, btnH = 44, btnX = centerX - btnW / 2, btnY = by + bh - 66;
                int btnMidY = btnY + btnH / 2;
                UiGfx::drawAAGlow(renderer, btnX, btnY, btnW, btnH, 10, 34, 197, 94, 95);
                UiGfx::drawAARoundedBox(renderer, btnX, btnY, btnW, btnH, 22, 34, 197, 94, 255);
                int atw = 0, ath = 0; TTF_SizeUTF8(fontBoldSmall, "Anladım", &atw, &ath);
                int agW = atw + 10 + 22;
                int agX = centerX - agW / 2;
                drawTextMidLeft("Anladım", agX, btnMidY, {10, 20, 14, 255}, fontBoldSmall);
                drawJoyConKey(agX + atw + 10, btnMidY, "A", false, 22, true);
            }
        }

        // --- BOTTOM-CENTER TOAST (Matches HTML #nx-toast — NEVER overlaps detail modal!) ---
        if (toastTimer > 0) {
            toastTimer--;
            int tw = 0, th = 0;
            TTF_SizeUTF8(fontBoldTiny, toastMessage.c_str(), &tw, &th);
            int padX = 24, padY = 9;
            int bw = tw + padX * 2;
            int bh = th + padY * 2;
            int bx = (SCREEN_W - bw) / 2;
            int by = SCREEN_H - BOT_BAR_H - bh - 12;

            UiGfx::drawAAGlow(renderer, bx, by, bw, bh, 12, 0, 0, 0, 140);
            UiGfx::drawAARoundedBox(renderer, bx, by, bw, bh, bh / 2, 16, 18, 28, 246);
            UiGfx::drawAARoundedBorder(renderer, bx, by, bw, bh, bh / 2, false, 255, 51, 71, 225);
            drawTextCentered(toastMessage.c_str(), bx + bw / 2, by + padY, colorWhite, fontBoldTiny);
        }

        SDL_RenderPresent(renderer);
    }

    appRunning = false;
    g_reviewsCv.notify_all();
    Updater::instance().shutdown();
    cancelDownload = true;
    // Give threads a moment to notice appRunning=false before waiting
    svcSleepThread(100000000ull);
    threadWaitForExit(&patchThread);  threadClose(&patchThread);
    threadWaitForExit(&imageThread);  threadClose(&imageThread);
    threadWaitForExit(&reviewsThread); threadClose(&reviewsThread);
    // sizeThread kaldırıldı
    if (threadActive) { threadWaitForExit(&downloadThread); threadClose(&downloadThread); }

    for (auto const& [key, val] : coverTextures) if (val) SDL_DestroyTexture(val);
    for (auto const& [key, val] : blurCoverTextures) if (val) SDL_DestroyTexture(val);
    for (auto& item : readyCovers) {
        if (item.surf) SDL_FreeSurface(item.surf);
    }
    readyCovers.clear();
    for (auto& kv : textCache) {
        for (auto& tex : kv.second) if (tex.first) SDL_DestroyTexture(tex.first);
    }
    textCache.clear();
    
    if (fontBig) TTF_CloseFont(fontBig);
    if (fontMid) TTF_CloseFont(fontMid);
    if (fontBoldSmall) TTF_CloseFont(fontBoldSmall);
    if (fontSmall) TTF_CloseFont(fontSmall);
    if (fontBoldTiny) TTF_CloseFont(fontBoldTiny);
    if (fontTiny) TTF_CloseFont(fontTiny);
    if (texLogo) SDL_DestroyTexture(texLogo);
    if (texSplash) SDL_DestroyTexture(texSplash);
    UiGfx::shutdown();
    if (texQR_SertAyTumLinkler) SDL_DestroyTexture(texQR_SertAyTumLinkler);
    if (texQR_SwatalkDiscord) SDL_DestroyTexture(texQR_SwatalkDiscord);
    if (texQR_SonerCakirDiscord) SDL_DestroyTexture(texQR_SonerCakirDiscord);
    
    plExit();
    if (!Updater::instance().romfsReleased()) {
        romfsExit();
    }
    SDL_DestroyRenderer(renderer); SDL_DestroyWindow(window);
    IMG_Quit(); TTF_Quit(); SDL_Quit(); socketExit(); curl_global_cleanup();
    if (g_psmInitialized) psmExit();
    nsExit();

    if (!pendingLaunchNro.empty()) {
        if (envHasNextLoad()) {
            std::string args = "\"" + pendingLaunchNro + "\"";
            envSetNextLoad(pendingLaunchNro.c_str(), args.c_str());
        }
    } else if (pendingRelaunch) {
        Updater::instance().relaunch();
    }
    return 0;
}
