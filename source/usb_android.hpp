#pragma once
// YamaNX kablo bağlantısı: Android telefon.
// Telefonlar Switch'e takılınca kendini "bağlanan cihaz" sayar; yöneten taraf Switch olur.
// Bu yüzden Switch, Android'in herkese açık aksesuar protokolüyle (AOA) telefonu YamaNX uygulamasına bağlar.
// OTG adaptörü gerekmez. Mesajlar yine cable_protocol.hpp'dekilerdir.

#include <switch.h>
#include <malloc.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include "cable_protocol.hpp"

class AndroidLink : public Cable::Transport {
public:
    std::atomic<bool> stop{false};
    std::atomic<bool> appleSeen{false};            // iPhone/iPad ters yönde bağlandı: yöneten taraf Switch oldu
    std::function<void(const std::string&)> log;   // Teşhis için

    ~AndroidLink() { close(); }

    Result open() {
        rx = (u8*)memalign(0x1000, Cable::RX_SIZE);
        tx = (u8*)memalign(0x1000, TX_SIZE);
        ctrl = (u8*)memalign(0x1000, 0x1000);
        if (!rx || !tx || !ctrl) { close(); return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory); }
        Result rc = usbHsInitialize();
        if (R_FAILED(rc)) { close(); return rc; }
        ready = true;
        // Bütün aygıtlar. Bayraksız filtreye izin verilmediği için her zaman sağlanan bir koşul kullanılır
        filter.Flags = UsbHsInterfaceFilterFlags_bcdDevice_Min;
        filter.bcdDevice_Min = 0;
        rc = usbHsCreateInterfaceAvailableEvent(&available, true, 0, &filter);
        haveEvent = R_SUCCEEDED(rc);
        if (!haveEvent) say("Aygit olayi acilamadi", rc);
        return 0;
    }

    void close() {
        disconnect(true);
        if (haveEvent) { usbHsDestroyInterfaceAvailableEvent(&available, 0); haveEvent = false; }
        if (ready) { usbHsExit(); ready = false; }
        free(rx); free(tx); free(ctrl);
        rx = tx = ctrl = nullptr;
    }

    // Telefon YamaNX'e bağlanana kadar bekler. false: stop istendi
    bool waitConnected() {
        disconnect(false);
        while (!stop) {
            if (scan()) return true;
            if (haveEvent) eventWait(&available, 300000000ULL);
            else svcSleepThread(300000000ULL);
        }
        return false;
    }

    uint8_t* rxBuffer() override { return rx; }
    int read(uint8_t* buf, size_t size) override { return transfer(epIn, buf, std::min<size_t>(size, MAX_XFER)); }
    bool write(const uint8_t* buf, size_t size) override {
        while (size > 0) {
            size_t n = std::min(size, TX_SIZE);
            memcpy(tx, buf, n);
            if (transfer(epOut, tx, n) != (int)n) return false;
            buf += n; size -= n;
        }
        return true;
    }

private:
    static constexpr size_t TX_SIZE = 0x10000;
    static constexpr size_t MAX_XFER = 0x40000;
    static constexpr u16 GOOGLE = 0x18D1, APPLE = 0x05AC;

    u8 *rx = nullptr, *tx = nullptr, *ctrl = nullptr;
    bool ready = false, haveEvent = false, connected = false;
    UsbHsInterfaceFilter filter = {};
    Event available = {};
    UsbHsClientIfSession iface = {};
    UsbHsClientEpSession epIn = {}, epOut = {};
    UsbHsInterface list[16] = {};
    std::map<u32, u64> tried;     // Aygıt -> yeniden deneme zamanı
    std::string lastSeen;

    static u64 nowMs() { return armTicksToNs(armGetSystemTick()) / 1000000ULL; }
    void say(const std::string& s) { if (log) log(s); }
    void say(const char* what, Result rc) {
        char b[96];
        snprintf(b, sizeof(b), "%s: %04d-%04d (0x%X)", what, 2000 + R_MODULE(rc), R_DESCRIPTION(rc), rc);
        say(std::string(b));
    }

    static bool isAccessory(const UsbHsInterface& i) {
        return i.device_desc.idVendor == GOOGLE && i.device_desc.idProduct >= 0x2D00 && i.device_desc.idProduct <= 0x2D05;
    }

    bool scan() {
        s32 n = 0;
        memset(list, 0, sizeof(list));
        if (R_SUCCEEDED(usbHsQueryAllInterfaces(&filter, list, sizeof(list), &n))) {
            n = std::min<s32>(n, 16);
            showDevices(n);
            bool apple = false;
            for (s32 k = 0; k < n; k++) if (list[k].device_desc.idVendor == APPLE) apple = true;
            appleSeen = apple;
        }
        memset(list, 0, sizeof(list));
        n = 0;
        Result rc = usbHsQueryAvailableInterfaces(&filter, list, sizeof(list), &n);
        if (R_FAILED(rc)) return false;
        n = std::min<s32>(n, 16);
        for (s32 k = 0; k < n; k++)
            if (isAccessory(list[k]) && list[k].inf.interface_desc.bInterfaceNumber == 0) return connect(list[k]);
        for (s32 k = 0; k < n; k++) {
            const UsbHsInterface& i = list[k];
            u8 cls = i.inf.interface_desc.bInterfaceClass;
            // Telefonlar dosya aktarımı için 06 ya da FF sınıfını kullanır; bellek, kol gibi aygıtlara dokunma
            if (isAccessory(i) || i.device_desc.idVendor == 0x057E || i.device_desc.idVendor == APPLE || (cls != 0x06 && cls != 0xFF)) continue;
            u64& next = tried[i.deviceID];
            if (nowMs() < next) continue;
            next = nowMs() + 5000;
            startAccessory(list[k]);
            break;
        }
        return false;
    }

    void showDevices(s32 n) {
        std::string s;
        for (s32 k = 0; k < n; k++) {
            char b[40];
            snprintf(b, sizeof(b), "%04X:%04X/%02X ", list[k].device_desc.idVendor, list[k].device_desc.idProduct, list[k].inf.interface_desc.bInterfaceClass);
            s += b;
        }
        if (s == lastSeen) return;
        lastSeen = s;
        say(s.empty() ? std::string("Takili aygit yok") : "Takili: " + s);
    }

    // Telefona "aksesuar moduna geç" der. Telefon bağlantıyı bırakıp yeni kimlikle geri gelir
    void startAccessory(UsbHsInterface& target) {
        UsbHsClientIfSession s = {};
        Result rc = usbHsAcquireUsbIf(&s, &target);
        if (R_FAILED(rc)) { say("Telefon arayuzu alinamadi", rc); return; }
        u32 done = 0;
        memset(ctrl, 0, 0x1000);
        rc = usbHsIfCtrlXfer(&s, 0xC0, 51, 0, 0, 2, ctrl, &done);
        u16 version = (u16)(ctrl[0] | (ctrl[1] << 8));
        if (R_FAILED(rc) || done < 2 || version == 0) {
            say("Aygit aksesuar modunu desteklemiyor", rc);
            usbHsIfClose(&s);
            return;
        }
        static const char* const text[] = { "SertAy", "YamaNX", "YamaNX Switch", "1", "https://sertay1.github.io/YamaNX/", "YamaNX0001" };
        for (u16 k = 0; k < 6 && R_SUCCEEDED(rc); k++) {
            memset(ctrl, 0, 0x1000);
            strcpy((char*)ctrl, text[k]);
            rc = usbHsIfCtrlXfer(&s, 0x40, 52, 0, k, (u16)(strlen(text[k]) + 1), ctrl, &done);
        }
        if (R_SUCCEEDED(rc)) rc = usbHsIfCtrlXfer(&s, 0x40, 53, 0, 0, 0, ctrl, &done);
        char b[64];
        snprintf(b, sizeof(b), "Telefona YamaNX modu istendi (AOA %u)", version);
        if (R_FAILED(rc)) say("Aksesuar modu baslatilamadi", rc); else say(std::string(b));
        usbHsIfClose(&s);
    }

    bool connect(UsbHsInterface& target) {
        Result rc = usbHsAcquireUsbIf(&iface, &target);
        if (R_FAILED(rc)) { say("Aksesuar arayuzu alinamadi", rc); iface = {}; return false; }
        connected = true;
        struct usb_endpoint_descriptor *in = nullptr, *out = nullptr;
        for (int k = 0; k < 15; k++) {
            auto* a = &iface.inf.inf.input_endpoint_descs[k];
            auto* b = &iface.inf.inf.output_endpoint_descs[k];
            if (!in && a->bLength && (a->bmAttributes & 3) == USB_TRANSFER_TYPE_BULK) in = a;
            if (!out && b->bLength && (b->bmAttributes & 3) == USB_TRANSFER_TYPE_BULK) out = b;
        }
        rc = (in && out) ? 0 : MAKERESULT(Module_Libnx, LibnxError_NotFound);
        if (R_SUCCEEDED(rc)) rc = usbHsIfOpenUsbEp(&iface, &epIn, 1, MAX_XFER, in);
        if (R_SUCCEEDED(rc)) rc = usbHsIfOpenUsbEp(&iface, &epOut, 1, TX_SIZE, out);
        if (R_FAILED(rc)) { say("Aksesuar uclari acilamadi", rc); disconnect(false); return false; }
        return true;
    }

    void disconnect(bool reset) {
        if (!connected) return;
        if (serviceIsActive(&epIn.s)) usbHsEpClose(&epIn);
        if (serviceIsActive(&epOut.s)) usbHsEpClose(&epOut);
        if (reset) usbHsIfResetDevice(&iface);   // Telefon normal moduna dönsün
        usbHsIfClose(&iface);
        epIn = {}; epOut = {}; iface = {};
        connected = false;
    }

    bool stillThere() {
        if (R_FAILED(eventWait(usbHsGetInterfaceStateChangeEvent(), 0))) return true;
        eventClear(usbHsGetInterfaceStateChangeEvent());
        s32 n = 0;
        memset(list, 0, sizeof(list));
        if (R_FAILED(usbHsQueryAcquiredInterfaces(list, sizeof(list), &n))) return true;
        for (s32 k = 0; k < std::min<s32>(n, 16); k++) if (list[k].inf.ID == usbHsIfGetID(&iface)) return true;
        return false;
    }

    int transfer(UsbHsClientEpSession& ep, void* buf, size_t size) {
        if (!connected || stop || timedOut) return -1;
        Event* e = usbHsEpGetXferEvent(&ep);
        u32 id = 0, count = 0;
        const u64 t0 = nowMs();
        eventClear(e);
        if (R_FAILED(usbHsEpPostBufferAsync(&ep, buf, (u32)size, 0, &id))) return -1;
        while (R_FAILED(eventWait(e, 100000000ULL))) {
            if (&ep == &epIn && inMessage && nowMs() - t0 > MESSAGE_TIMEOUT_MS) timedOut = true;
            if (!stop && !timedOut && stillThere()) continue;
            usbHsEpClose(&ep);     // Bekleyen aktarımı iptal eder
            ep = {};
            return -1;
        }
        eventClear(e);
        UsbHsXferReport r = {};
        if (R_FAILED(usbHsEpGetXferReport(&ep, &r, 1, &count)) || count != 1 || R_FAILED(r.res)) return -1;
        return (int)r.transferredSize;
    }
};
