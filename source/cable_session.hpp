#pragma once
// "Kabloyla Yama Al" ekranının arka planı: iki bağlantı türünü birlikte dinler.
// Switch'in aygıt olduğu yön: Windows, Mac, iPhone/iPad. Switch'in yönettiği yön: Android.
// Ekran açıkken çalışır, kapanınca USB tamamen bırakılır.

#include <switch.h>
#include <atomic>
#include <cstdio>
#include <string>
#include "cable_receive.hpp"
#include "patch_install.hpp"
#include "usb_android.hpp"
#include "usb_link.hpp"

class CableSession {
public:
    Cable::Receiver receiver;
    std::atomic<bool> phoneConnected{false};
    std::string pcError;      // Boş değilse bilgisayar yolu açılamadı
    std::string phoneError;

    explicit CableSession(std::function<uint64_t()> freeBytes) : receiver(PatchInstall::cableDir(), {
        freeBytes,
        [this, freeBytes](const std::string& titleId, const std::vector<std::string>& parts, std::string& error) {
            PatchInstall::Hooks h;
            h.cancelled = [this]() { return stop.load() || receiver.cancelled(); };
            h.freeBytes = freeBytes;
            h.progress = [this](int p) { receiver.setInstallPercent(p); };
            return PatchInstall::installFromParts(titleId, parts, h, error);
        } }) {}

    bool isOpen() const { return opened; }
    bool isClosing() const { return opened && stop; }
    // iPhone bağlı ama yönetilen taraf o oldu; iOS bu yönde uygulamalara kabloyu kullandırmaz
    bool appleReversed() const { return phoneReady && phone.appleSeen && !pcConnected(); }
    bool pcConnected() const { return pcReady && pc.state() == UsbState_Configured; }

    void open() {
        if (opened) return;
        stop = false; pc.stop = false; phone.stop = false;
        phoneConnected = false; phone.appleSeen = false;
        pcError.clear(); phoneError.clear();
        receiver.reset();
        appletSetMediaPlaybackState(true);   // Ekran kapanıp aktarımı kesmesin
        const char* step = "";
        Result rc = pc.open(&step);
        pcReady = R_SUCCEEDED(rc);
        if (!pcReady) pcError = code(rc);
        rc = phone.open();
        phoneReady = R_SUCCEEDED(rc);
        if (!phoneReady) phoneError = code(rc);
        opened = true;
        start(0, installEntry);
        if (pcReady) start(1, pcEntry);
        if (phoneReady) start(2, phoneEntry);
    }

    // Kapanmayı başlatır; beklemeden döner. Bitince poll() kaynakları bırakır
    void requestClose() {
        if (!opened) return;
        stop = true; pc.stop = true; phone.stop = true;
    }

    void poll() { if (opened && stop && running == 0) finishClose(); }

    void closeNow() {
        requestClose();
        if (opened) finishClose();
    }

private:
    struct Worker { Thread thread; bool started = false; };
    UsbLink pc;
    AndroidLink phone;
    bool opened = false, pcReady = false, phoneReady = false;
    std::atomic<bool> stop{false};
    std::atomic<int> running{0};
    Worker workers[3];

    static std::string code(Result rc) {
        char b[32];
        snprintf(b, sizeof(b), "%04d-%04d", 2000 + R_MODULE(rc), R_DESCRIPTION(rc));
        return b;
    }

    void start(int i, ThreadFunc f) {
        Worker& w = workers[i];
        running++;
        if (R_SUCCEEDED(threadCreate(&w.thread, f, this, NULL, i == 0 ? 0x100000 : 0x40000, 0x2B, -2))) {
            if (R_SUCCEEDED(threadStart(&w.thread))) { w.started = true; return; }
            threadClose(&w.thread);
        }
        running--;
        (i == 2 ? phoneError : pcError) = "iş parçacığı";
    }

    void finishClose() {
        for (auto& w : workers) if (w.started) { threadWaitForExit(&w.thread); threadClose(&w.thread); w.started = false; }
        phone.close();
        pc.close();
        pcReady = phoneReady = false;
        phoneConnected = false;
        receiver.clean();
        appletSetMediaPlaybackState(false);
        opened = false;
        stop = false;
    }

    static void installEntry(void* p) {
        auto* s = (CableSession*)p;
        s->receiver.installLoop(s->stop);
        s->running--;
    }
    static void pcEntry(void* p) {
        auto* s = (CableSession*)p;
        bool sessionOpen = false;
        while (s->pc.waitConnected()) {
            Cable::Server(s->pc, s->receiver.sink()).run(sessionOpen);
            sessionOpen = s->pc.timedOut;    // Kablo takılı ama gönderen program kapandı
            s->pc.timedOut = false;
            svcSleepThread(100000000ULL);
        }
        s->running--;
    }
    static void phoneEntry(void* p) {
        auto* s = (CableSession*)p;
        while (s->phone.waitConnected()) {
            s->phoneConnected = true;
            Cable::Server(s->phone, s->receiver.sink()).run();
            s->phoneConnected = false;
            s->phone.timedOut = false;
            svcSleepThread(300000000ULL);
        }
        s->running--;
    }
};
