#pragma once
// YamaNX kablo bağlantısı: Switch'i USB aygıtı olarak tanıtır (libnx usb:ds).
// Mesajların anlamı cable_protocol.hpp'dedir; burada yalnızca bayt taşınır.

#include <switch.h>
#include <malloc.h>
#include <atomic>
#include <cstring>
#include "cable_protocol.hpp"

class UsbLink : public Cable::Transport {
public:
    static constexpr u16 VID = 0x057E;
    static constexpr u16 PID = 0x594E;   // "YN": başka uygulamalar için kurulmuş sürücülerle çakışmasın

    std::atomic<bool> stop{false};
    std::atomic<u32> setupCount{0};
    std::atomic<u32> lastSetup{0};

    ~UsbLink() { close(); }

    // Hata olursa hangi adımda olduğunu "step" söyler
    Result open(const char** step) {
        *step = "sistem surumu";
        if (hosversionBefore(5, 0, 0)) return MAKERESULT(Module_Libnx, LibnxError_IncompatSysVer);
        *step = "bellek";
        rx = (u8*)memalign(0x1000, Cable::RX_SIZE);
        tx = (u8*)memalign(0x1000, TX_SIZE);
        ctrl = (u8*)memalign(0x1000, 0x1000);
        if (!rx || !tx || !ctrl) { close(); return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory); }
        *step = "usb:ds";
        Result rc = usbDsInitialize();
        if (R_FAILED(rc)) { close(); return rc; }
        ready = true;
        rc = configure(step);
        if (R_FAILED(rc)) close();
        return rc;
    }

    void close() {
        if (ready) { usbDsDisable(); usbDsExit(); ready = false; }
        free(rx); free(tx); free(ctrl);
        rx = tx = ctrl = nullptr;
        iface = nullptr; epIn = epOut = epEvent = nullptr;
    }

    UsbState state() const { UsbState s = UsbState_Detached; if (ready) usbDsGetState(&s); return s; }
    UsbDeviceSpeed speed() const {
        UsbDeviceSpeed s = UsbDeviceSpeed_None;
        if (ready && hosversionAtLeast(8, 0, 0)) usbDsGetSpeed(&s);
        return s;
    }

    // Bilgisayar ya da telefon bağlantıyı kurana kadar bekler. false: stop istendi
    bool waitConnected() {
        while (!stop) {
            if (state() == UsbState_Configured) return true;
            pumpSetup();
            svcSleepThread(50000000ULL);
        }
        return false;
    }

    uint8_t* rxBuffer() override { return rx; }
    int read(uint8_t* buf, size_t size) override { return transfer(epOut, buf, size); }
    bool write(const uint8_t* buf, size_t size) override {
        while (size > 0) {
            size_t n = std::min(size, TX_SIZE);
            memcpy(tx, buf, n);
            if (transfer(epIn, tx, n) != (int)n) return false;
            buf += n; size -= n;
        }
        return true;
    }

private:
    static constexpr size_t TX_SIZE = 0x10000;
    u8 *rx = nullptr, *tx = nullptr, *ctrl = nullptr;
    bool ready = false;
    UsbDsInterface* iface = nullptr;
    UsbDsEndpoint *epIn = nullptr, *epOut = nullptr, *epEvent = nullptr;

    Result configure(const char** step) {
        Result rc;
#define YNX_TRY(name, expr) do { *step = name; rc = (expr); if (R_FAILED(rc)) return rc; } while (0)
        u8 iMaker = 0, iProduct = 0, iSerial = 0;
        static const u16 langs[1] = { 0x0409 };
        YNX_TRY("dil", usbDsAddUsbLanguageStringDescriptor(NULL, langs, 1));
        YNX_TRY("ad", usbDsAddUsbStringDescriptor(&iMaker, "SertAy"));
        YNX_TRY("ad", usbDsAddUsbStringDescriptor(&iProduct, "YamaNX"));
        YNX_TRY("ad", usbDsAddUsbStringDescriptor(&iSerial, "YamaNX0001"));

        struct usb_device_descriptor dev = {};
        dev.bLength = USB_DT_DEVICE_SIZE;
        dev.bDescriptorType = USB_DT_DEVICE;
        dev.bcdUSB = 0x0110;
        dev.bMaxPacketSize0 = 0x40;
        dev.idVendor = VID;
        dev.idProduct = PID;
        dev.bcdDevice = 0x0100;
        dev.iManufacturer = iMaker;
        dev.iProduct = iProduct;
        dev.iSerialNumber = iSerial;
        dev.bNumConfigurations = 1;
        YNX_TRY("aygit FS", usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Full, &dev));
        dev.bcdUSB = 0x0200;
        YNX_TRY("aygit HS", usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, &dev));
        dev.bcdUSB = 0x0300;
        dev.bMaxPacketSize0 = 9;             // USB 3: 2^9
        YNX_TRY("aygit SS", usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, &dev));

        static const u8 bos[0x16] = {
            0x05, USB_DT_BOS, 0x16, 0x00, 0x02,
            0x07, USB_DT_DEVICE_CAPABILITY, 0x02, 0x02, 0x00, 0x00, 0x00,                       // USB 2.0 uzantısı
            0x0A, USB_DT_DEVICE_CAPABILITY, 0x03, 0x00, 0x0E, 0x00, 0x03, 0x00, 0x00, 0x00      // USB 3.0
        };
        YNX_TRY("bos", usbDsSetBinaryObjectStore(bos, sizeof(bos)));
        YNX_TRY("arayuz", usbDsRegisterInterface(&iface));

        struct usb_interface_descriptor idesc = {};
        idesc.bLength = USB_DT_INTERFACE_SIZE;
        idesc.bDescriptorType = USB_DT_INTERFACE;
        idesc.bInterfaceNumber = iface->interface_index;
        idesc.bNumEndpoints = 3;
        idesc.bInterfaceClass = 0x06;        // Görüntü aygıtı
        idesc.bInterfaceSubClass = 0x01;
        idesc.bInterfaceProtocol = 0x01;     // PTP

        const u8 n = (u8)(iface->interface_index + 1);
        struct usb_endpoint_descriptor in = endpoint((u8)(USB_ENDPOINT_IN | n), USB_TRANSFER_TYPE_BULK, 0);
        struct usb_endpoint_descriptor out = endpoint((u8)(USB_ENDPOINT_OUT | n), USB_TRANSFER_TYPE_BULK, 0);
        struct usb_endpoint_descriptor ev = endpoint((u8)(USB_ENDPOINT_IN | (n + 1)), USB_TRANSFER_TYPE_INTERRUPT, 0);
        ev.wMaxPacketSize = 0x1C;

        static const struct { UsbDeviceSpeed speed; u16 packet; u8 interval; } modes[3] = {
            { UsbDeviceSpeed_Full, 0x40, 16 }, { UsbDeviceSpeed_High, 0x200, 6 }, { UsbDeviceSpeed_Super, 0x400, 6 }
        };
        for (const auto& m : modes) {
            in.wMaxPacketSize = out.wMaxPacketSize = m.packet;
            ev.bInterval = m.interval;
            const bool ss = m.speed == UsbDeviceSpeed_Super;
            struct usb_ss_endpoint_companion_descriptor bulkC = {}, evC = {};
            bulkC.bLength = evC.bLength = USB_DT_SS_ENDPOINT_COMPANION_SIZE;
            bulkC.bDescriptorType = evC.bDescriptorType = USB_DT_SS_ENDPOINT_COMPANION;
            bulkC.bMaxBurst = 0x0F;
            evC.wBytesPerInterval = 0x1C;
            YNX_TRY("yapilandirma", usbDsInterface_AppendConfigurationData(iface, m.speed, &idesc, USB_DT_INTERFACE_SIZE));
            YNX_TRY("yapilandirma", usbDsInterface_AppendConfigurationData(iface, m.speed, &in, USB_DT_ENDPOINT_SIZE));
            if (ss) YNX_TRY("yapilandirma", usbDsInterface_AppendConfigurationData(iface, m.speed, &bulkC, USB_DT_SS_ENDPOINT_COMPANION_SIZE));
            YNX_TRY("yapilandirma", usbDsInterface_AppendConfigurationData(iface, m.speed, &out, USB_DT_ENDPOINT_SIZE));
            if (ss) YNX_TRY("yapilandirma", usbDsInterface_AppendConfigurationData(iface, m.speed, &bulkC, USB_DT_SS_ENDPOINT_COMPANION_SIZE));
            YNX_TRY("yapilandirma", usbDsInterface_AppendConfigurationData(iface, m.speed, &ev, USB_DT_ENDPOINT_SIZE));
            if (ss) YNX_TRY("yapilandirma", usbDsInterface_AppendConfigurationData(iface, m.speed, &evC, USB_DT_SS_ENDPOINT_COMPANION_SIZE));
        }
        YNX_TRY("uc nokta", usbDsInterface_RegisterEndpoint(iface, &epIn, in.bEndpointAddress));
        YNX_TRY("uc nokta", usbDsInterface_RegisterEndpoint(iface, &epOut, out.bEndpointAddress));
        YNX_TRY("uc nokta", usbDsInterface_RegisterEndpoint(iface, &epEvent, ev.bEndpointAddress));
        YNX_TRY("etkinlestirme", usbDsInterface_EnableInterface(iface));
        YNX_TRY("etkinlestirme", usbDsEnable());
#undef YNX_TRY
        *step = "";
        return 0;
    }

    static struct usb_endpoint_descriptor endpoint(u8 address, u8 attributes, u8 interval) {
        struct usb_endpoint_descriptor e = {};
        e.bLength = USB_DT_ENDPOINT_SIZE;
        e.bDescriptorType = USB_DT_ENDPOINT;
        e.bEndpointAddress = address;
        e.bmAttributes = attributes;
        e.bInterval = interval;
        return e;
    }

    // Aktarılan bayt sayısı; -1: bağlantı koptu ya da durdurma istendi
    int transfer(UsbDsEndpoint* ep, void* buf, size_t size) {
        if (!ready || stop || timedOut || state() != UsbState_Configured) return -1;
        u32 urb = 0;
        eventClear(&ep->CompletionEvent);
        if (R_FAILED(usbDsEndpoint_PostBufferAsync(ep, buf, size, &urb))) return -1;
        const u64 t0 = armGetSystemTick();
        for (;;) {
            s32 which = -1;
            Result rc = waitMulti(&which, 100000000ULL, waiterForEvent(&ep->CompletionEvent), waiterForEvent(&iface->SetupEvent));
            if (R_SUCCEEDED(rc) && which == 0) break;
            if (R_SUCCEEDED(rc) && which == 1) { pumpSetup(); continue; }
            UsbState s = state();
            if (ep == epOut && inMessage && armTicksToNs(armGetSystemTick() - t0) > MESSAGE_TIMEOUT_MS * 1000000ULL) timedOut = true;
            if (stop || timedOut || (s != UsbState_Configured && s != UsbState_Suspended)) {
                usbDsEndpoint_Cancel(ep);
                eventWait(&ep->CompletionEvent, 1000000000ULL);
                eventClear(&ep->CompletionEvent);
                return -1;
            }
        }
        eventClear(&ep->CompletionEvent);
        UsbDsReportData report;
        u32 done = 0;
        if (R_FAILED(usbDsEndpoint_GetReportData(ep, &report))) return -1;
        if (R_FAILED(usbDsParseReportData(&report, urb, NULL, &done))) return -1;
        return (int)done;
    }

    // PTP sınıfının denetim istekleri (durum sorma, iptal, sıfırlama)
    void pumpSetup() {
        if (!iface || R_FAILED(eventWait(&iface->SetupEvent, 0))) return;
        eventClear(&iface->SetupEvent);
        struct { u8 type, request; u16 value, index, length; } NX_PACKED p = {};
        if (R_FAILED(usbDsInterface_GetSetupPacket(iface, &p, sizeof(p)))) return;
        setupCount++;
        lastSetup = ((u32)p.type << 8) | p.request;
        if (p.type == 0xA1 && p.request == 0x67) {            // Durum: hazır
            const u8 ok[4] = { 0x04, 0x00, 0x01, 0x20 };
            memcpy(ctrl, ok, sizeof(ok));
            if (control(true, std::min<size_t>(sizeof(ok), p.length))) control(false, 0);
        } else if (p.type == 0x21 && p.request == 0x64) {     // İptal
            if (control(false, std::min<size_t>(p.length, 0x40))) control(true, 0);
        } else if (p.type == 0x21 && p.request == 0x66) {     // Sıfırlama
            control(true, 0);
        } else {
            usbDsInterface_StallCtrl(iface);
        }
    }

    bool control(bool in, size_t size) {
        Event* e = in ? &iface->CtrlInCompletionEvent : &iface->CtrlOutCompletionEvent;
        u32 urb = 0;
        eventClear(e);
        Result rc = in ? usbDsInterface_CtrlInPostBufferAsync(iface, ctrl, size, &urb)
                       : usbDsInterface_CtrlOutPostBufferAsync(iface, ctrl, size, &urb);
        if (R_FAILED(rc)) return false;
        rc = eventWait(e, 500000000ULL);
        eventClear(e);
        return R_SUCCEEDED(rc);
    }
};
