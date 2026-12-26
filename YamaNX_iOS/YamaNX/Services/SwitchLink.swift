import Foundation
import ImageCaptureCore

/// Kabloyla bağlı Switch'i bulur ve ona komut gönderir. iOS'un kendi kamera arayüzünü kullanır;
/// Switch'teki YamaNX kendini bu yüzden kamera türü bir USB aygıtı olarak tanıtır.
/// Apple nesneleri yalnızca ana iş parçacığında kullanılır, komutlar arka plandan çağrılır.
final class SwitchLink: NSObject, CableTransport {
    static let shared = SwitchLink()

    private let browser = ICDeviceBrowser()
    private var started = false
    private var denied = false
    private var camera: ICCameraDevice?
    private var sessionOpen = false
    private var sessionReady = false
    private var sessionError: Error?
    private var commandId: UInt32 = 0

    // MARK: - Durum (arka plandan)

    enum Presence { case none, denied, found }

    func presence() -> Presence {
        DispatchQueue.main.sync {
            start()
            if camera != nil { return .found }
            return denied ? .denied : .none
        }
    }

    /// Oturumu açar; açıksa bir şey yapmaz
    func open() throws {
        let present: Bool = DispatchQueue.main.sync {
            guard let camera = camera else { return false }
            if !camera.hasOpenSession {
                sessionOpen = false
                sessionReady = false
                sessionError = nil
                camera.requestOpenSession()
            } else {
                sessionOpen = true
            }
            return true
        }
        guard present else { throw CableError.link("Switch bağlantısı kesildi") }
        try wait(15, "Switch oturumu açılamadı") { self.sessionOpen || self.sessionError != nil }
        if let error = DispatchQueue.main.sync(execute: { sessionError }) {
            throw CableError.link("Switch oturumu açılamadı (\((error as NSError).code))")
        }
        // Hazır bildirimi gelmezse de komutlar çoğunlukla kabul edilir
        try? wait(4, "") { self.sessionReady }
    }

    private func wait(_ seconds: TimeInterval, _ what: String, until done: @escaping () -> Bool) throws {
        let end = Date().addingTimeInterval(seconds)
        while true {
            let state: (done: Bool, present: Bool) = DispatchQueue.main.sync { (done(), camera != nil) }
            if state.done { return }
            if !state.present { throw CableError.link("Switch bağlantısı kesildi") }
            if Date() > end { throw CableError.link(what) }
            Thread.sleep(forTimeInterval: 0.05)
        }
    }

    // MARK: - Komut

    private final class Answer: @unchecked Sendable {
        private let lock = NSLock()
        private var parts: [Data] = []
        private var failure: Error?
        let arrived = DispatchSemaphore(value: 0)

        func set(_ first: Data, _ second: Data, _ error: Error?) {
            lock.lock()
            parts = [first, second]
            failure = error
            lock.unlock()
            arrived.signal()
        }

        func get() -> (parts: [Data], error: Error?) {
            lock.lock()
            defer { lock.unlock() }
            return (parts, failure)
        }
    }

    func command(_ op: UInt16, _ params: [UInt32], _ data: Data?) throws -> (code: UInt16, params: [UInt32]) {
        let answer = Answer()
        let present: Bool = DispatchQueue.main.sync {
            guard let camera = camera else { return false }
            commandId += 1
            let head = CableContainer.command(op, id: commandId, params: params)
            camera.requestSendPTPCommand(head, outData: data) { first, second, error in
                answer.set(first, second, error)
            }
            return true
        }
        guard present else { throw CableError.link("Switch bağlantısı kesildi") }

        let end = Date().addingTimeInterval(30)
        while answer.arrived.wait(timeout: .now() + 0.2) == .timedOut {
            if DispatchQueue.main.sync(execute: { camera == nil }) { throw CableError.link("Switch bağlantısı kesildi") }
            if Date() > end { throw CableError.link("Switch yanıt vermedi") }
        }
        let result = answer.get()
        if let error = result.error {
            let code = (error as NSError).code
            if code == -21249 {
                throw CableError.refused("iOS, YamaNX'in Switch'e komut göndermesine izin vermedi (\(code)). Ayarlar › YamaNX'ten izinleri kontrol et.", 0)
            }
            throw CableError.link("Komut gönderilemedi (\(code))")
        }
        guard let parsed = CableContainer.response(in: result.parts) else {
            throw CableError.link("Switch'ten anlaşılmayan yanıt geldi")
        }
        return parsed
    }

    // MARK: - Arama (ana iş parçacığı)

    private func start() {
        guard !started else { return }
        started = true
        browser.delegate = self
        browser.requestContentsAuthorization { [weak self] contents in
            DispatchQueue.main.async {
                guard let self = self else { return }
                self.browser.requestControlAuthorization { [weak self] control in
                    DispatchQueue.main.async {
                        guard let self = self else { return }
                        self.denied = contents == .denied || control == .denied
                        if !self.browser.isBrowsing { self.browser.start() }
                    }
                }
            }
        }
        // Bazı iOS sürümlerinde izin cevabı hiç gelmiyor; aramayı yine de başlat
        DispatchQueue.main.asyncAfter(deadline: .now() + 15) { [weak self] in
            guard let self = self, !self.browser.isBrowsing else { return }
            self.browser.start()
        }
    }

    private func isSwitch(_ device: ICDevice) -> Bool {
        (device.usbVendorID == 0x057E && device.usbProductID == 0x594E) || (device.name ?? "").contains("YamaNX")
    }

    private func forget(_ device: ICDevice) {
        guard device === camera else { return }
        camera = nil
        sessionOpen = false
        sessionReady = false
    }
}

extension SwitchLink: ICDeviceBrowserDelegate {
    func deviceBrowser(_ browser: ICDeviceBrowser, didAdd device: ICDevice, moreComing: Bool) {
        guard let found = device as? ICCameraDevice, isSwitch(found) else { return }
        camera = found
        sessionOpen = false
        sessionReady = false
        sessionError = nil
        found.delegate = self
    }

    func deviceBrowser(_ browser: ICDeviceBrowser, didRemove device: ICDevice, moreGoing: Bool) {
        forget(device)
    }
}

extension SwitchLink: ICCameraDeviceDelegate {
    func didRemove(_ device: ICDevice) { forget(device) }

    func device(_ device: ICDevice, didOpenSessionWithError error: Error?) {
        sessionError = error
        sessionOpen = error == nil
    }

    func device(_ device: ICDevice, didCloseSessionWithError error: Error?) {
        sessionOpen = false
        sessionReady = false
    }

    func deviceDidBecomeReady(_ device: ICDevice) { sessionReady = true }
    func deviceDidBecomeReady(withCompleteContentCatalog device: ICCameraDevice) { sessionReady = true }

    // YamaNX dosya listelemediği için aşağıdakiler kullanılmaz
    func cameraDevice(_ camera: ICCameraDevice, didAdd items: [ICCameraItem]) {}
    func cameraDevice(_ camera: ICCameraDevice, didRemove items: [ICCameraItem]) {}
    func cameraDevice(_ camera: ICCameraDevice, didRenameItems items: [ICCameraItem]) {}
    func cameraDevice(_ camera: ICCameraDevice, didReceiveMetadata metadata: [AnyHashable: Any]?, for item: ICCameraItem, error: Error?) {}
    func cameraDevice(_ camera: ICCameraDevice, didReceiveThumbnail thumbnail: CGImage?, for item: ICCameraItem, error: Error?) {}
    func cameraDevice(_ camera: ICCameraDevice, didReceivePTPEvent eventData: Data) {}
    func cameraDeviceDidChangeCapability(_ camera: ICCameraDevice) {}
    func cameraDeviceDidEnableAccessRestriction(_ device: ICDevice) {}
    func cameraDeviceDidRemoveAccessRestriction(_ device: ICDevice) {}
}

/// Switch bağlanana kadar bekler, yamayı gönderir ve kurulumu izler. Arka planda çağrılmalı
enum SwitchSender {
    private static let waiting = "Switch bekleniyor. Switch'te YamaNX › Ayarlar › Kabloyla Yama Al ekranını aç ve iPhone'u kabloyla doğrudan bağla."

    static func send(titleId: String, name: String, file: URL, cancelled: () -> Bool, status: (Double, String) -> Void) throws {
        var failures = 0
        while true {
            if cancelled() { throw CableError.cancelled }
            switch SwitchLink.shared.presence() {
            case .denied:
                throw CableError.refused("Switch'e bağlanma izni kapalı. iPhone'un Ayarlar › YamaNX bölümünden izin ver.", 0)
            case .none:
                status(0, waiting)
                Thread.sleep(forTimeInterval: 0.4)
                continue
            case .found:
                break
            }
            do {
                status(0, "Switch bağlantısı kuruluyor...")
                try SwitchLink.shared.open()
                let started = Date()
                try CableClient(SwitchLink.shared).sendPatch(
                    titleId: titleId, name: name, file: file, cancelled: cancelled,
                    onSent: { done, total in
                        let mb = 1048576.0
                        let speed = Double(done) / mb / max(0.1, Date().timeIntervalSince(started))
                        status(0.75 * Double(done) / Double(max(total, 1)),
                               String(format: "Switch'e gönderiliyor: %.1f / %.1f MB • %.1f MB/sn", Double(done) / mb, Double(total) / mb, speed))
                    },
                    onInstall: { percent in status(0.75 + 0.24 * Double(percent) / 100, "Switch'e kuruluyor... %\(percent)") }
                )
                return
            } catch CableError.link(let text) {
                failures += 1
                if failures >= 8 { throw CableError.link("\(text). Kabloyu çıkarıp tak ve tekrar dene.") }
                Thread.sleep(forTimeInterval: 1.5)
            }
        }
    }
}
