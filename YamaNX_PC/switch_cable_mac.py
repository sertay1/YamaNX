"""YamaNX kablo bağlantısı (Mac tarafı).

Mac'in kendi kamera arayüzünü (ImageCaptureCore) kullanır; sürücü ya da yönetici izni gerekmez.
Apple'ın nesneleri ana iş parçacığında çalışır, buradaki komutlar ise arka plandan çağrılıp sonucu bekler.
"""
import struct
import threading
import time

import objc
import ImageCaptureCore as IC
from Foundation import NSData, NSObject
from PyObjCTools import AppHelper

from switch_cable import CableError

VID, PID = 0x057E, 0x594E
COMMAND, RESPONSE = 1, 3
SEND_TIMEOUT = 30.0

_lock = threading.Lock()
_browser = None
_delegate = None
_cameras = {}            # kimlik -> kamera nesnesi
_opened = {}             # kimlik -> oturum olayı
_ready = {}              # kimlik -> cihaz hazır olayı
_open_error = {}
_gone = {}               # kimlik -> kablo çıktı olayı


def _is_switch(dev):
    try:
        if dev.usbVendorID() == VID and dev.usbProductID() == PID:
            return True
    except Exception:
        pass
    return "YamaNX" in str(dev.name() or "")


def _on_main(work):
    """İşi ana iş parçacığında çalıştırır, sonucunu döndürür"""
    if threading.current_thread() is threading.main_thread():
        return work()
    done, box = threading.Event(), {}

    def run():
        try:
            box["value"] = work()
        except Exception as e:
            box["error"] = e
        finally:
            done.set()
    AppHelper.callAfter(run)
    if not done.wait(10):
        raise CableError("Mac aygıt hizmeti yanıt vermedi")
    if "error" in box:
        raise CableError("Mac aygıt hizmeti hatası: %s" % box["error"])
    return box["value"]


class YamaNXCableDelegate(NSObject):
    # ── Cihaz arama ──
    def deviceBrowser_didAddDevice_moreComing_(self, browser, device, more):
        if not _is_switch(device):
            return
        key = objc.pyobjc_id(device)
        with _lock:
            _cameras[key] = device
            _opened[key], _ready[key], _gone[key] = threading.Event(), threading.Event(), threading.Event()
        device.setDelegate_(self)

    def deviceBrowser_didRemoveDevice_moreGoing_(self, browser, device, more):
        _forget(device)

    # ── Cihaz ──
    def didRemoveDevice_(self, device):
        _forget(device)

    def device_didOpenSessionWithError_(self, device, error):
        key = objc.pyobjc_id(device)
        _open_error[key] = error
        if key in _opened:
            _opened[key].set()

    def device_didCloseSessionWithError_(self, device, error):
        key = objc.pyobjc_id(device)
        if key in _opened:
            _opened[key].clear()
            _ready[key].clear()

    def deviceDidBecomeReady_(self, device):
        if objc.pyobjc_id(device) in _ready:
            _ready[objc.pyobjc_id(device)].set()

    def deviceDidBecomeReadyWithCompleteContentCatalog_(self, device):
        if objc.pyobjc_id(device) in _ready:
            _ready[objc.pyobjc_id(device)].set()

    # ── Kamera bildirimleri: YamaNX dosya listelemediği için kullanılmaz ──
    def cameraDevice_didAddItems_(self, camera, items): pass
    def cameraDevice_didRemoveItems_(self, camera, items): pass
    def cameraDevice_didRenameItems_(self, camera, items): pass
    def cameraDevice_didReceivePTPEvent_(self, camera, data): pass
    def cameraDevice_didReceiveMetadata_forItem_error_(self, camera, data, item, error): pass
    def cameraDevice_didReceiveThumbnail_forItem_error_(self, camera, image, item, error): pass
    def cameraDeviceDidChangeCapability_(self, camera): pass
    def cameraDeviceDidEnableAccessRestriction_(self, camera): pass
    def cameraDeviceDidRemoveAccessRestriction_(self, camera): pass


def _forget(device):
    key = objc.pyobjc_id(device)
    with _lock:
        _cameras.pop(key, None)
        gone = _gone.get(key)
    if gone:
        gone.set()


def _start():
    global _browser, _delegate
    if _browser is None:
        _delegate = YamaNXCableDelegate.alloc().init()
        browser = IC.ICDeviceBrowser.alloc().init()
        browser.setDelegate_(_delegate)
        browser.setBrowsedDeviceTypeMask_(IC.ICDeviceTypeMaskCamera | IC.ICDeviceLocationTypeMaskLocal)
        browser.start()
        _browser = browser


def init_thread():
    pass


def list_devices(only_switch=True):
    """[(kimlik, ad)] — kabloyla bağlı Switch"""
    if _browser is None:
        _on_main(_start)
    with _lock:
        return [(k, str(d.name() or "")) for k, d in _cameras.items()]


def command_container(op, tid, params):
    return struct.pack("<IHHI%dI" % len(params), 12 + 4 * len(params), COMMAND, op, tid, *params)


def parse_response(*parts):
    """Yanıtı içeren parçayı bulur: (kod, parametreler) ya da None. Apple'ın verdiği sıraya güvenilmez"""
    for part in parts:
        if part and len(part) >= 12:
            n, kind, code, _ = struct.unpack_from("<IHHI", part)
            if kind == RESPONSE and 12 <= n <= len(part):
                count = (n - 12) // 4
                return code, list(struct.unpack_from("<%dI" % count, part, 12))
    return None


class MacTransport:
    max_block = 1024 * 1024      # Veri Apple'ın hizmetine kopyalandığı için büyük bloklar belleği boşuna şişirir

    def __init__(self, key):
        self.key = key
        self.tid = 0
        with _lock:
            self.device = _cameras.get(key)
        if self.device is None:
            raise CableError("Switch bağlantısı kesildi")
        opened, self.gone = _opened[key], _gone[key]
        if not _on_main(self.device.hasOpenSession):
            opened.clear()
            _on_main(self.device.requestOpenSession)
        else:
            opened.set()
        self._wait(opened, 15, "Switch oturumu açılamadı")
        error = _open_error.get(key)
        if error is not None:
            raise CableError("Switch oturumu açılamadı (%s)" % error.code())
        end = time.time() + 4        # Hazır bildirimi gelmezse de komutlar çoğunlukla kabul edilir
        while not _ready[key].is_set() and not self.gone.is_set() and time.time() < end:
            time.sleep(0.05)

    def _wait(self, event, seconds, what):
        end = time.time() + seconds
        while not event.wait(0.1):
            if self.gone.is_set():
                raise CableError("Switch bağlantısı kesildi")
            if time.time() > end:
                raise CableError(what)

    def close(self):
        pass                          # Oturum açık kalır; sonraki yama aynı bağlantıyı kullanır

    def command(self, op, params, data=None):
        self.tid += 1
        raw = command_container(op, self.tid, params)
        done, box = threading.Event(), {}

        def finished(first, second, error):
            box["parts"] = [bytes(x) if x is not None else b"" for x in (first, second)]
            box["error"] = error
            done.set()

        def send():
            head = NSData.dataWithBytes_length_(raw, len(raw))
            body = NSData.dataWithBytes_length_(data, len(data)) if data is not None else None
            self.device.requestSendPTPCommand_outData_completion_(head, body, finished)
        _on_main(send)
        self._wait(done, SEND_TIMEOUT, "Switch yanıt vermedi")
        if box["error"] is not None:
            raise CableError("Mac komutu gönderemedi (%s)" % box["error"].code())
        answer = parse_response(*box["parts"])
        if answer is None:
            raise CableError("Switch'ten anlaşılmayan yanıt geldi")
        return answer
