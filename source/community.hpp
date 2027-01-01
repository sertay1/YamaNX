#pragma once
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <cstdlib>
#include <cctype>
#include <curl/curl.h>
#include "types.h"

namespace Community {

static constexpr const char* FB_DB_URL = "https://yamanx-sertay-default-rtdb.europe-west1.firebasedatabase.app";

static inline size_t writeCb(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t n = size * nmemb;
    ((std::string*)userp)->append((const char*)contents, n);
    return n;
}

static inline std::string httpGet(const std::string& url, long timeoutSec = 5L, bool* outOk = nullptr) {
    std::string out;
    if (outOk) *outOk = false;
    CURL* curl = curl_easy_init();
    if (!curl) return out;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSec);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "YamaNX-Switch");
    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    if (res != CURLE_OK || code != 200) {
        out.clear();
    } else if (outOk) {
        *outOk = true;
    }
    return out;
}

static inline void skipWs(const std::string& s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
}

static inline void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back((char)cp);
    } else if (cp <= 0x7FF) {
        out.push_back((char)(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back((char)(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back((char)(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

static inline int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static inline bool parseString(const std::string& s, size_t& i, std::string& out) {
    skipWs(s, i);
    if (i >= s.size() || s[i] != '"') return false;
    i++;
    out.clear();
    while (i < s.size()) {
        char c = s[i++];
        if (c == '"') return true;
        if (c == '\\' && i < s.size()) {
            char e = s[i++];
            switch (e) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  break;
                case 't':  out.push_back(' '); break;
                case 'u': {
                    if (i + 4 <= s.size()) {
                        uint32_t cp = 0;
                        bool ok = true;
                        for (int k = 0; k < 4; k++) {
                            int d = hexDigit(s[i + k]);
                            if (d < 0) { ok = false; break; }
                            cp = (cp << 4) | (uint32_t)d;
                        }
                        if (ok) {
                            i += 4;
                            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() && s[i] == '\\' && s[i+1] == 'u') {
                                uint32_t lo = 0;
                                bool ok2 = true;
                                for (int k = 0; k < 4; k++) {
                                    int d = hexDigit(s[i + 2 + k]);
                                    if (d < 0) { ok2 = false; break; }
                                    lo = (lo << 4) | (uint32_t)d;
                                }
                                if (ok2 && lo >= 0xDC00 && lo <= 0xDFFF) {
                                    i += 6;
                                    cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                                }
                            }
                            appendUtf8(out, cp);
                        }
                    }
                    break;
                }
                default: out.push_back(e); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

static inline bool parseNumber(const std::string& s, size_t& i, int64_t& outInt) {
    skipWs(s, i);
    if (i >= s.size()) return false;
    char* end = nullptr;
    double dv = strtod(s.c_str() + i, &end);
    if (!end || end == s.c_str() + i) return false;
    outInt = (int64_t)dv;
    i = (size_t)(end - s.c_str());
    return true;
}

static inline bool skipValue(const std::string& s, size_t& i, int depth = 0) {
    if (depth > 16) return false;
    skipWs(s, i);
    if (i >= s.size()) return false;
    char c = s[i];
    if (c == '"') {
        std::string tmp;
        return parseString(s, i, tmp);
    } else if (c == '{') {
        i++;
        skipWs(s, i);
        if (i < s.size() && s[i] == '}') { i++; return true; }
        while (i < s.size()) {
            std::string k;
            if (!parseString(s, i, k)) return false;
            skipWs(s, i);
            if (i >= s.size() || s[i] != ':') return false;
            i++;
            if (!skipValue(s, i, depth + 1)) return false;
            skipWs(s, i);
            if (i < s.size() && s[i] == ',') { i++; continue; }
            if (i < s.size() && s[i] == '}') { i++; return true; }
            return false;
        }
    } else if (c == '[') {
        i++;
        skipWs(s, i);
        if (i < s.size() && s[i] == ']') { i++; return true; }
        while (i < s.size()) {
            if (!skipValue(s, i, depth + 1)) return false;
            skipWs(s, i);
            if (i < s.size() && s[i] == ',') { i++; continue; }
            if (i < s.size() && s[i] == ']') { i++; return true; }
            return false;
        }
    } else if (c == 't' && s.compare(i, 4, "true") == 0) {
        i += 4; return true;
    } else if (c == 'f' && s.compare(i, 5, "false") == 0) {
        i += 5; return true;
    } else if (c == 'n' && s.compare(i, 4, "null") == 0) {
        i += 4; return true;
    } else {
        int64_t dummy = 0;
        return parseNumber(s, i, dummy);
    }
    return false;
}

// Parse /ratings.json -> { TITLEID: { uid: stars } }
static inline std::map<std::string, std::map<std::string, int>> parseRatings(const std::string& json) {
    std::map<std::string, std::map<std::string, int>> out;
    size_t i = 0;
    skipWs(json, i);
    if (i >= json.size() || json[i] != '{') return out;
    i++;
    while (i < json.size()) {
        skipWs(json, i);
        if (i < json.size() && json[i] == '}') break;
        std::string tid;
        if (!parseString(json, i, tid)) break;
        skipWs(json, i);
        if (i >= json.size() || json[i] != ':') break;
        i++;
        skipWs(json, i);
        std::transform(tid.begin(), tid.end(), tid.begin(), ::toupper);
        if (i < json.size() && json[i] == '{') {
            i++;
            std::map<std::string, int> byU;
            while (i < json.size()) {
                skipWs(json, i);
                if (i < json.size() && json[i] == '}') { i++; break; }
                std::string uid;
                if (!parseString(json, i, uid)) break;
                skipWs(json, i);
                if (i >= json.size() || json[i] != ':') break;
                i++;
                int64_t val = 0;
                if (parseNumber(json, i, val)) {
                    if (val >= 1 && val <= 5) byU[uid] = (int)val;
                } else {
                    skipValue(json, i);
                }
                skipWs(json, i);
                if (i < json.size() && json[i] == ',') i++;
            }
            if (!byU.empty()) out[tid] = std::move(byU);
        } else {
            skipValue(json, i);
        }
        skipWs(json, i);
        if (i < json.size() && json[i] == ',') i++;
    }
    return out;
}

// Parse /profiles.json -> { uid: { name, staff } }
static inline std::map<std::string, std::pair<std::string, bool>> parseProfiles(const std::string& json) {
    std::map<std::string, std::pair<std::string, bool>> out;
    size_t i = 0;
    skipWs(json, i);
    if (i >= json.size() || json[i] != '{') return out;
    i++;
    while (i < json.size()) {
        skipWs(json, i);
        if (i < json.size() && json[i] == '}') break;
        std::string uid;
        if (!parseString(json, i, uid)) break;
        skipWs(json, i);
        if (i >= json.size() || json[i] != ':') break;
        i++;
        skipWs(json, i);
        if (i < json.size() && json[i] == '{') {
            i++;
            std::string name;
            bool staff = false;
            while (i < json.size()) {
                skipWs(json, i);
                if (i < json.size() && json[i] == '}') { i++; break; }
                std::string field;
                if (!parseString(json, i, field)) break;
                skipWs(json, i);
                if (i >= json.size() || json[i] != ':') break;
                i++;
                skipWs(json, i);
                if (field == "name") {
                    parseString(json, i, name);
                } else if (field == "staff") {
                    if (json.compare(i, 4, "true") == 0) { staff = true; i += 4; }
                    else skipValue(json, i);
                } else {
                    skipValue(json, i);
                }
                skipWs(json, i);
                if (i < json.size() && json[i] == ',') i++;
            }
            if (!name.empty()) out[uid] = { name, staff };
        } else {
            skipValue(json, i);
        }
        skipWs(json, i);
        if (i < json.size() && json[i] == ',') i++;
    }
    return out;
}

// Parse /comments/<tid>.json + merge with ratings & profiles
static inline std::vector<PatchReview> buildReviews(
    const std::string& commentsJson,
    const std::string& tid,
    const std::map<std::string, std::map<std::string, int>>& ratingsMap,
    const std::map<std::string, std::pair<std::string, bool>>& profilesMap
) {
    struct RawCmt { std::string name; std::string text; int64_t ts = 0; bool dev = false; };
    std::map<std::string, RawCmt> cmts;

    size_t i = 0;
    skipWs(commentsJson, i);
    if (i < commentsJson.size() && commentsJson[i] == '{') {
        i++;
        while (i < commentsJson.size()) {
            skipWs(commentsJson, i);
            if (i < commentsJson.size() && commentsJson[i] == '}') break;
            std::string uid;
            if (!parseString(commentsJson, i, uid)) break;
            skipWs(commentsJson, i);
            if (i >= commentsJson.size() || commentsJson[i] != ':') break;
            i++;
            skipWs(commentsJson, i);
            if (i < commentsJson.size() && commentsJson[i] == '{') {
                i++;
                RawCmt rc;
                while (i < commentsJson.size()) {
                    skipWs(commentsJson, i);
                    if (i < commentsJson.size() && commentsJson[i] == '}') { i++; break; }
                    std::string field;
                    if (!parseString(commentsJson, i, field)) break;
                    skipWs(commentsJson, i);
                    if (i >= commentsJson.size() || commentsJson[i] != ':') break;
                    i++;
                    skipWs(commentsJson, i);
                    if (field == "name") parseString(commentsJson, i, rc.name);
                    else if (field == "text") parseString(commentsJson, i, rc.text);
                    else if (field == "ts") parseNumber(commentsJson, i, rc.ts);
                    else if (field == "dev") {
                        if (commentsJson.compare(i, 4, "true") == 0) { rc.dev = true; i += 4; }
                        else skipValue(commentsJson, i);
                    } else {
                        skipValue(commentsJson, i);
                    }
                    skipWs(commentsJson, i);
                    if (i < commentsJson.size() && commentsJson[i] == ',') i++;
                }
                if (!rc.text.empty()) cmts[uid] = std::move(rc);
            } else {
                skipValue(commentsJson, i);
            }
            skipWs(commentsJson, i);
            if (i < commentsJson.size() && commentsJson[i] == ',') i++;
        }
    }

    std::set<std::string> uids;
    for (const auto& kv : cmts) uids.insert(kv.first);
    std::map<std::string, int> rByU;
    auto rit = ratingsMap.find(tid);
    if (rit != ratingsMap.end()) {
        rByU = rit->second;
        for (const auto& kv : rByU) uids.insert(kv.first);
    }

    std::vector<PatchReview> list;
    list.reserve(uids.size());
    for (const auto& uid : uids) {
        PatchReview rev;
        rev.uid = uid;
        auto cit = cmts.find(uid);
        auto pit = profilesMap.find(uid);
        auto ruit = rByU.find(uid);
        if (cit != cmts.end()) {
            rev.name = cit->second.name;
            rev.text = cit->second.text;
            rev.ts = cit->second.ts;
        }
        // Only trust admin-locked profiles/<uid>/staff (never untrusted comment.dev)
        if (pit != profilesMap.end()) {
            if (rev.name.empty()) rev.name = pit->second.first;
            if (pit->second.second) rev.is_staff = true;
        }
        if (rev.name.empty()) rev.name = "Oyuncu";
        if (ruit != rByU.end()) rev.stars = ruit->second;
        list.push_back(std::move(rev));
    }

    std::sort(list.begin(), list.end(), [](const PatchReview& a, const PatchReview& b) {
        if (a.is_staff != b.is_staff) return a.is_staff > b.is_staff;
        bool ac = !a.text.empty(), bc = !b.text.empty();
        if (ac != bc) return ac > bc;
        if (a.ts != b.ts) return a.ts > b.ts;
        return a.stars > b.stars;
    });
    return list;
}

// notlar.json -> { TITLEID: [{ v, t, n }] }, en yenisi başta
static constexpr const char* NOTES_URL = "https://gist.githubusercontent.com/sertay1/fd1ba783e1b1c57ddb0c11e2e6bf1ea7/raw/notlar.json";

static inline bool parseNoteItem(const std::string& s, size_t& i, UpdateNote& out) {
    i++; // '{'
    while (true) {
        skipWs(s, i);
        if (i >= s.size()) return false;
        if (s[i] == '}') { i++; return true; }
        if (s[i] == ',') { i++; continue; }
        std::string field;
        if (!parseString(s, i, field)) return false;
        skipWs(s, i);
        if (i >= s.size() || s[i] != ':') return false;
        i++;
        skipWs(s, i);
        if (i >= s.size()) return false;
        bool isStr = (s[i] == '"');
        bool isNum = (s[i] == '-' || std::isdigit((unsigned char)s[i]));
        bool ok;
        if (field == "n" && isStr) ok = parseString(s, i, out.text);
        else if (field == "v" && isStr) ok = parseString(s, i, out.version);
        else if (field == "t" && isNum) ok = parseNumber(s, i, out.ts);
        else ok = skipValue(s, i);
        if (!ok) return false;
    }
}

static inline std::map<std::string, std::vector<UpdateNote>> parseNotes(const std::string& s) {
    std::map<std::string, std::vector<UpdateNote>> out;
    size_t i = 0;
    skipWs(s, i);
    if (i >= s.size() || s[i] != '{') return out;
    i++;
    while (true) {
        skipWs(s, i);
        if (i >= s.size() || s[i] == '}') return out;
        if (s[i] == ',') { i++; continue; }
        std::string tid;
        if (!parseString(s, i, tid)) return out;
        skipWs(s, i);
        if (i >= s.size() || s[i] != ':') return out;
        i++;
        skipWs(s, i);
        if (i >= s.size()) return out;
        if (s[i] != '[') {
            if (!skipValue(s, i)) return out;
            continue;
        }
        i++;
        std::vector<UpdateNote> list;
        while (true) {
            skipWs(s, i);
            if (i >= s.size()) return out;
            if (s[i] == ']') { i++; break; }
            if (s[i] == ',') { i++; continue; }
            if (s[i] == '{') {
                UpdateNote n;
                if (!parseNoteItem(s, i, n)) return out;
                if (n.text.find_first_not_of(" \n\t") != std::string::npos) list.push_back(std::move(n));
            } else if (!skipValue(s, i)) {
                return out;
            }
        }
        std::stable_sort(list.begin(), list.end(), [](const UpdateNote& a, const UpdateNote& b) { return a.ts > b.ts; });
        std::transform(tid.begin(), tid.end(), tid.begin(), ::toupper);
        if (!list.empty()) out[tid] = std::move(list);
    }
}

} // namespace Community
