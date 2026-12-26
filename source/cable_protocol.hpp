#pragma once
// YamaNX kablo protokolü (Switch tarafı).
// USB "Still Image" sınıfının (PTP) herkese açık mesaj biçimini kullanır, çünkü Windows, Android ve iOS
// bu sınıfı ek sürücü olmadan tanır. Yalnızca YamaNX'e yama gönderme komutları vardır:
// karttaki dosyaları listeleme, okuma ya da silme komutu bilerek yoktur.
// Switch'e özgü hiçbir şey içermez; bilgisayarda da derlenip denenebilir.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace Cable {

static constexpr uint32_t MAGIC = 0x31584E59;          // "YNX1"
static constexpr uint32_t VERSION = 1;
static constexpr uint32_t MAX_BLOCK = 4 * 1024 * 1024;
static constexpr uint32_t MAX_META = 64 * 1024;
static constexpr size_t RX_SIZE = 1024 * 1024;         // Tek seferde okunan en büyük USB aktarımı

enum Op : uint16_t {
    OP_GET_DEVICE_INFO = 0x1001, OP_OPEN_SESSION = 0x1002, OP_CLOSE_SESSION = 0x1003,
    OP_GET_STORAGE_IDS = 0x1004, OP_GET_STORAGE_INFO = 0x1005,
    OP_GET_NUM_OBJECTS = 0x1006, OP_GET_OBJECT_HANDLES = 0x1007,
    OP_YNX_HELLO = 0x9E01, OP_YNX_BEGIN = 0x9E02, OP_YNX_BLOCK = 0x9E03,
    OP_YNX_FINISH = 0x9E04, OP_YNX_CANCEL = 0x9E05, OP_YNX_STATUS = 0x9E06
};

enum Code : uint16_t {
    RC_OK = 0x2001, RC_ERROR = 0x2002, RC_NO_SESSION = 0x2003, RC_NOT_SUPPORTED = 0x2005,
    RC_BAD_PARAMETER = 0x2006, RC_BAD_STORAGE = 0x2008, RC_BUSY = 0x2019, RC_SESSION_OPEN = 0x201E,
    RC_YNX_BAD_CRC = 0xA101,       // Blok bozuk geldi, yeniden gönder
    RC_YNX_BAD_ORDER = 0xA102,     // Beklenen blok bu değil (1. parametre: beklenen sıra)
    RC_YNX_NOT_STARTED = 0xA103,   // Önce BEGIN gerekli
    RC_YNX_REFUSED = 0xA104        // Uygulama aktarımı kabul etmedi (1. parametre: Reason)
};

// Neden reddedildiği ya da kurulamadığı
enum Reason : uint32_t {
    R_NONE = 0, R_BAD_INFO = 1, R_NO_SPACE = 2, R_WRITE = 3, R_BUSY = 4,
    R_INCOMPLETE = 5, R_INSTALL = 6, R_CANCELLED = 7
};

// STATUS yanıtı: [durum, yüzde, Reason]
enum State : uint32_t { ST_WAITING = 0, ST_RECEIVING = 1, ST_INSTALLING = 2, ST_DONE = 3, ST_FAILED = 4 };

struct Transport {
    virtual ~Transport() {}
    // Tek USB aktarımı okur. Kısa paketle ya da tampon dolunca biter. 0: boş paket, -1: bağlantı yok
    virtual int read(uint8_t* buf, size_t size) = 0;
    virtual bool write(const uint8_t* buf, size_t size) = 0;
    virtual uint8_t* rxBuffer() = 0;   // En az RX_SIZE bayt

    // Mesajın ortasında bu kadar süre veri gelmezse gönderen program kapanmış demektir: read -1 döner, timedOut olur
    static constexpr uint32_t MESSAGE_TIMEOUT_MS = 8000;
    std::atomic<bool> inMessage{false};
    std::atomic<bool> timedOut{false};
};

// Gelen yamayı ne yapacağına uygulama karar verir
struct Sink {
    // Dönüş değeri Reason: R_NONE dışındakiler aktarımı bitirir
    std::function<uint32_t(const std::string& meta)> begin;
    std::function<uint32_t(const uint8_t* data, size_t size)> block;
    std::function<uint32_t(uint32_t blocks)> finish;
    std::function<void()> cancel;                 // Aktarım sürerken vazgeçildi ya da bağlantı koptu
    std::function<void()> cancelInstall;          // Gönderen, kurulum sürerken vazgeçti
    std::function<void(uint32_t out[3])> status;
};

static inline uint32_t crc32(const uint8_t* p, size_t n) {
    static uint32_t t[8][256];
    static const bool ready = [] {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[0][i] = c;
        }
        for (uint32_t i = 0; i < 256; i++)
            for (int k = 1; k < 8; k++) t[k][i] = (t[k - 1][i] >> 8) ^ t[0][t[k - 1][i] & 0xFF];
        return true;
    }();
    (void)ready;
    uint32_t c = 0xFFFFFFFFu;
    for (; n >= 8; n -= 8, p += 8) {
        uint32_t a, b;
        memcpy(&a, p, 4);
        memcpy(&b, p + 4, 4);
        a ^= c;
        c = t[7][a & 0xFF] ^ t[6][(a >> 8) & 0xFF] ^ t[5][(a >> 16) & 0xFF] ^ t[4][a >> 24] ^
            t[3][b & 0xFF] ^ t[2][(b >> 8) & 0xFF] ^ t[1][(b >> 16) & 0xFF] ^ t[0][b >> 24];
    }
    while (n--) c = t[0][(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
}

class Server {
public:
    Server(Transport& t, const Sink& s) : io(t), sink(s) {}

    std::function<void(uint16_t op, uint16_t code)> onCommand;   // Teşhis için

    // Bağlantı kopana kadar komutları işler. sessionOpen: kablo çıkmadı, karşı taraf oturumu hâlâ açık sanıyor
    void run(bool sessionOpen = false) {
        session = sessionOpen;
        io.inMessage = false;
        io.timedOut = false;
        pos = avail = 0;
        while (serveOne()) {}
        abortTransfer();
    }

private:
    enum Type : uint16_t { T_COMMAND = 1, T_DATA = 2, T_RESPONSE = 3 };
    static constexpr uint32_t HEADER = 12;

    struct Header { uint32_t length = 0; uint16_t type = 0, code = 0; uint32_t id = 0; };

    // Küçük uçlu veri yazıcı
    struct Bytes {
        std::vector<uint8_t> v;
        void u8(uint8_t x) { v.push_back(x); }
        void u16(uint16_t x) { u8((uint8_t)x); u8((uint8_t)(x >> 8)); }
        void u32(uint32_t x) { u16((uint16_t)x); u16((uint16_t)(x >> 16)); }
        void str(const char* s) {
            size_t n = strlen(s);
            if (n == 0) { u8(0); return; }
            u8((uint8_t)(n + 1));
            for (size_t i = 0; i <= n; i++) u16((uint8_t)s[i]);
        }
        void array16(const std::vector<uint16_t>& a) { u32((uint32_t)a.size()); for (uint16_t x : a) u16(x); }
    };

    Transport& io;
    Sink sink;
    size_t pos = 0, avail = 0;
    bool session = false, active = false;
    uint32_t nextBlock = 0;
    uint32_t params[5] = {0};
    int paramCount = 0;
    bool havePending = false;      // Veri beklerken gelen yeni komut
    Header pending;
    std::vector<uint8_t> data;

    // ── Bayt akışı ──────────────────────────────────────────────────────────
    bool fill() {
        for (;;) {
            int n = io.read(io.rxBuffer(), RX_SIZE);
            if (n < 0) return false;
            if (n > 0) { pos = 0; avail = (size_t)n; return true; }
        }
    }
    bool readBytes(uint8_t* dst, size_t n) {   // dst boşsa atlar
        while (n > 0) {
            if (avail == 0 && !fill()) return false;
            io.inMessage = true;
            size_t k = std::min(n, avail);
            if (dst) { memcpy(dst, io.rxBuffer() + pos, k); dst += k; }
            pos += k; avail -= k; n -= k;
        }
        return true;
    }
    static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
    static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

    bool readHeader(Header& h) {
        uint8_t b[HEADER];
        if (!readBytes(b, HEADER)) return false;
        h.length = le32(b); h.type = le16(b + 4); h.code = le16(b + 6); h.id = le32(b + 8);
        return true;
    }

    // ── Gönderme ────────────────────────────────────────────────────────────
    bool send(uint16_t type, uint16_t code, uint32_t id, const std::vector<uint8_t>& body) {
        Bytes b;
        b.u32((uint32_t)(HEADER + body.size()));
        b.u16(type); b.u16(code); b.u32(id);
        b.v.insert(b.v.end(), body.begin(), body.end());
        return io.write(b.v.data(), b.v.size());
    }
    bool respond(const Header& c, uint16_t code, const std::vector<uint32_t>& p = {}) {
        Bytes b;
        for (uint32_t x : p) b.u32(x);
        if (onCommand) onCommand(c.code, code);
        return send(T_RESPONSE, code, c.id, b.v);
    }

    // ── Komutlar ────────────────────────────────────────────────────────────
    bool serveOne() {
        Header h;
        if (avail == 0 && !havePending) io.inMessage = false;
        if (havePending) { h = pending; havePending = false; }
        else {
            if (!readHeader(h)) return false;
            if (h.type == T_DATA && h.length >= HEADER) return readBytes(nullptr, h.length - HEADER);  // Sahipsiz veri
        }
        if (h.type != T_COMMAND || h.length < HEADER || h.length > HEADER + 20 || (h.length & 3)) {
            avail = 0;   // Tanınmayan mesaj: aktarımın kalanını at, sıradakini bekle
            return true;
        }
        uint8_t b[20];
        uint32_t n = h.length - HEADER;
        if (!readBytes(b, n)) return false;
        memset(params, 0, sizeof(params));
        paramCount = (int)(n / 4);
        for (int i = 0; i < paramCount; i++) params[i] = le32(b + i * 4);
        return dispatch(h);
    }

    bool dispatch(const Header& c) {
        if (c.code == OP_GET_DEVICE_INFO) return send(T_DATA, c.code, c.id, deviceInfo()) && respond(c, RC_OK);
        if (c.code == OP_OPEN_SESSION) {
            if (paramCount < 1 || params[0] == 0) return respond(c, RC_BAD_PARAMETER);
            if (session) return respond(c, RC_SESSION_OPEN, {1});
            session = true;
            return respond(c, RC_OK);
        }
        bool hasData = c.code == OP_YNX_BEGIN || c.code == OP_YNX_BLOCK;
        if (hasData) {
            bool tooBig = false, replaced = false;
            if (!readData(c, c.code == OP_YNX_BEGIN ? MAX_META : MAX_BLOCK, tooBig, replaced)) return false;
            if (replaced) return true;
            if (tooBig) return respond(c, RC_BAD_PARAMETER);
        }
        if (!session) return respond(c, RC_NO_SESSION);

        switch (c.code) {
            case OP_CLOSE_SESSION:
                abortTransfer();
                session = false;
                return respond(c, RC_OK);
            // Windows'un sürücüsü bunları sorabilir: gösterilecek depolama ve dosya yok
            case OP_GET_STORAGE_IDS:
            case OP_GET_OBJECT_HANDLES: { Bytes b; b.u32(0); return send(T_DATA, c.code, c.id, b.v) && respond(c, RC_OK); }
            case OP_GET_NUM_OBJECTS: return respond(c, RC_OK, {0});
            case OP_GET_STORAGE_INFO: return respond(c, RC_BAD_STORAGE);

            case OP_YNX_HELLO: return respond(c, RC_OK, { MAGIC, VERSION, MAX_BLOCK, active ? 1u : 0u, nextBlock });
            case OP_YNX_BEGIN: {
                abortTransfer();
                uint32_t reason = sink.begin(std::string(data.begin(), data.end()));
                active = reason == R_NONE;
                nextBlock = 0;
                return result(c, reason);
            }
            case OP_YNX_BLOCK: {
                if (!active) return respond(c, RC_YNX_NOT_STARTED);
                if (data.empty() || crc32(data.data(), data.size()) != params[1]) return respond(c, RC_YNX_BAD_CRC, {nextBlock});
                if (nextBlock > 0 && params[0] == nextBlock - 1) return respond(c, RC_OK, {nextBlock});  // Yanıtı kaybolmuş blok
                if (params[0] != nextBlock) return respond(c, RC_YNX_BAD_ORDER, {nextBlock});
                if (uint32_t reason = sink.block(data.data(), data.size())) { active = false; nextBlock = 0; return result(c, reason); }
                nextBlock++;
                return respond(c, RC_OK, {nextBlock});
            }
            case OP_YNX_FINISH: {
                if (!active) return respond(c, RC_YNX_NOT_STARTED);
                if (params[0] != nextBlock) return respond(c, RC_YNX_BAD_ORDER, {nextBlock});
                active = false;
                return result(c, sink.finish(nextBlock));
            }
            case OP_YNX_CANCEL:
                if (active) abortTransfer(); else if (sink.cancelInstall) sink.cancelInstall();
                return respond(c, RC_OK);
            case OP_YNX_STATUS: {
                uint32_t s[3] = {0};
                if (sink.status) sink.status(s);
                return respond(c, RC_OK, { s[0], s[1], s[2] });
            }
            default: return respond(c, RC_NOT_SUPPORTED);
        }
    }

    bool result(const Header& c, uint32_t reason) { return reason == R_NONE ? respond(c, RC_OK) : respond(c, RC_YNX_REFUSED, {reason}); }

    // Komutun veri bölümünü okur
    bool readData(const Header& c, uint32_t maxSize, bool& tooBig, bool& replaced) {
        Header d;
        if (!readHeader(d)) return false;
        if (d.type == T_COMMAND) { pending = d; havePending = true; replaced = true; return true; }  // Karşı taraf vazgeçmiş
        // Sıra numarasına bakılmaz (Apple kendi numarasını verebilir); eski bir blok gelirse sağlaması tutmaz
        if (d.type != T_DATA || d.length < HEADER || d.code != c.code) { avail = 0; tooBig = true; return true; }
        uint32_t n = d.length - HEADER;
        if (n > maxSize) { tooBig = true; return readBytes(nullptr, n); }
        data.resize(n);
        return n == 0 || readBytes(data.data(), n);
    }

    void abortTransfer() {
        if (active && sink.cancel) sink.cancel();
        active = false;
        nextBlock = 0;
    }

    static std::vector<uint8_t> deviceInfo() {
        Bytes b;
        b.u16(100);                          // PTP 1.00
        b.u32(6); b.u16(100);                // MTP uzantısı
        b.str("microsoft.com: 1.0;");
        b.u16(0);
        b.array16({ OP_GET_DEVICE_INFO, OP_OPEN_SESSION, OP_CLOSE_SESSION, OP_GET_STORAGE_IDS, OP_GET_STORAGE_INFO,
                    OP_GET_NUM_OBJECTS, OP_GET_OBJECT_HANDLES,
                    OP_YNX_HELLO, OP_YNX_BEGIN, OP_YNX_BLOCK, OP_YNX_FINISH, OP_YNX_CANCEL, OP_YNX_STATUS });
        b.array16({});                       // Olay yok
        b.array16({});                       // Cihaz özelliği yok
        b.array16({});                       // Çekim biçimi yok
        b.array16({ 0x3000 });               // Tanımsız dosya
        b.str("SertAy");
        b.str("YamaNX");
        b.str("1.0");
        b.str("00000000000000000000000059414D41");
        return b.v;
    }
};

} // namespace Cable
