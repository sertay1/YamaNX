"""YamaNX kablo bağlantısı (bilgisayar tarafı).

Switch'teki YamaNX'e USB kablosuyla yama gönderir. Windows'ta sistemin kendi MTP sürücüsünü (WPD),
Mac'te kamera arayüzünü (switch_cable_mac.py) kullanır; ek sürücü gerekmez. Mesajların Switch tarafı: source/cable_protocol.hpp
"""
import ctypes
import sys
import time
import zlib
from ctypes import POINTER, byref, c_int32, c_uint8, c_uint16, c_uint32, c_uint64, c_void_p, c_wchar_p

USB_ID = "vid_057e&pid_594e"
MAGIC = 0x31584E59
OP_HELLO, OP_BEGIN, OP_BLOCK, OP_FINISH, OP_CANCEL, OP_STATUS = 0x9E01, 0x9E02, 0x9E03, 0x9E04, 0x9E05, 0x9E06
RC_OK, RC_BUSY = 0x2001, 0x2019
RC_BAD_CRC, RC_BAD_ORDER, RC_NOT_STARTED, RC_REFUSED = 0xA101, 0xA102, 0xA103, 0xA104


ST_WAITING, ST_RECEIVING, ST_INSTALLING, ST_DONE, ST_FAILED = range(5)
REASONS = {
    1: "Switch yama bilgisini kabul etmedi",
    2: "Switch'in SD kartında yeterli boş alan yok",
    3: "Switch'in SD kartına yazılamadı",
    4: "Switch başka bir yamayla meşgul",
    5: "Dosya Switch'e eksik ulaştı",
    6: "Yama kurulamadı. Sebebi Switch ekranında yazıyor",
    7: "Switch'te iptal edildi",
}


class CableError(Exception):
    """Bağlantı sorunu; kablo yeniden takılınca denenebilir"""


class CableCancelled(CableError):
    pass


class CableRefused(CableError):
    """Switch'in kesin cevabı; yeniden denemek sonucu değiştirmez"""

    def __init__(self, message, reason=0):
        super().__init__(message)
        self.reason = reason


R_INSTALL = 6


def _check(code, params, what):
    if code == RC_REFUSED:
        reason = params[0] if params else 0
        raise CableRefused(REASONS.get(reason, "Switch yamayı kabul etmedi"), reason)
    if code != RC_OK:
        raise CableError("%s (0x%04X)" % (what, code))


def safe_length(n):
    """USB'de paket boyuna (512/1024) tam bölünen aktarımın bittiği belirsiz kalabilir; o boylardan kaçın."""
    return n if n <= 1 or (n % 512 and (n + 12) % 512) else safe_length(n - 1)


class CableClient:
    """transport.command(op, params, data) -> (yanıt kodu, yanıt parametreleri)"""

    def __init__(self, transport):
        self.t = transport
        self.max_block = 0

    def hello(self):
        code, p = self.t.command(OP_HELLO, [1])
        if code != RC_OK or len(p) < 3 or p[0] != MAGIC:
            raise CableError("Karşıdaki cihaz YamaNX değil (0x%04X)" % code)
        self.max_block = safe_length(min(p[2], getattr(self.t, "max_block", p[2])))
        return p

    def begin(self, meta):
        data = meta.encode("utf-8")
        while safe_length(len(data)) != len(data):
            data += b"\n"
        code, p = self.t.command(OP_BEGIN, [], data)
        _check(code, p, "Switch aktarımı kabul etmedi")

    def send_block(self, index, data, crc=None):
        crc = zlib.crc32(data) if crc is None else crc
        return self.t.command(OP_BLOCK, [index, crc], data)

    def send(self, meta, read, progress=None, cancelled=None):
        """read(n): en çok n bayt verir, bitince boş döner. Gönderilen bayt sayısını döndürür."""
        if not self.max_block:
            self.hello()
        self.begin(meta)
        index = sent = 0
        rest = b""
        while True:
            if cancelled and cancelled():
                self.cancel()
                raise CableCancelled("İptal edildi")
            chunk = rest + read(self.max_block - len(rest))
            if not chunk:
                break
            n = safe_length(len(chunk))
            chunk, rest = chunk[:n], chunk[n:]
            for _ in range(4):
                code, p = self.send_block(index, chunk)
                if code != RC_BAD_CRC:
                    break
            _check(code, p, "Blok gönderilemedi")
            index += 1
            sent += len(chunk)
            if progress:
                progress(sent)
        code, p = self.t.command(OP_FINISH, [index])
        _check(code, p, "Switch aktarımı tamamlayamadı")
        return sent

    def status(self):
        """(durum, yüzde, sebep)"""
        code, p = self.t.command(OP_STATUS, [])
        if code != RC_OK or len(p) < 3:
            raise CableError("Switch durumunu bildirmedi (0x%04X)" % code)
        return p[0], p[1], p[2]

    def send_patch(self, title_id, name, path, progress=None, installing=None, cancelled=None):
        """Yamayı gönderir ve Switch kurana kadar bekler. progress(gönderilen, toplam), installing(yüzde)"""
        import os
        total = os.path.getsize(path)
        meta = "title_id=%s\nname=%s\nsize=%d\n" % (title_id, " ".join(name.split()), total)
        with open(path, "rb") as f:
            self.send(meta, f.read, (lambda n: progress(n, total)) if progress else None, cancelled)
        asked = False
        while True:
            if not asked and cancelled and cancelled():
                asked = True          # Kurulum bitmek üzereyse yine de tamamlanabilir; sonucu Switch söyler
                self.cancel()
            try:
                state, percent, reason = self.status()
            except CableError:
                raise CableRefused("Yama gönderildi ama kablo bağlantısı koptu. Sonuç Switch ekranında yazıyor")
            if state == ST_DONE:
                return
            if state != ST_INSTALLING:
                if asked:
                    raise CableCancelled("İptal edildi")
                raise CableRefused(REASONS.get(reason, "Yama kurulamadı"), reason)
            if installing:
                installing(percent)
            time.sleep(0.25)

    def cancel(self):
        self.t.command(OP_CANCEL, [])


# ── Windows Taşınabilir Aygıtlar (WPD) ──────────────────────────────────────────
class GUID(ctypes.Structure):
    _fields_ = [("a", c_uint32), ("b", c_uint16), ("c", c_uint16), ("d", c_uint8 * 8)]

    @classmethod
    def of(cls, text):
        import uuid
        return cls.from_buffer_copy(uuid.UUID(text).bytes_le)


class PROPERTYKEY(ctypes.Structure):
    _fields_ = [("fmtid", GUID), ("pid", c_uint32)]


class PROPVARIANT(ctypes.Structure):
    _fields_ = [("vt", c_uint16), ("r1", c_uint16), ("r2", c_uint16), ("r3", c_uint16), ("value", c_uint64), ("extra", c_uint64)]


def _key(guid, pid):
    return PROPERTYKEY(GUID.of(guid), pid)


_MTP = "4d545058-1a2e-4106-a357-771e0819fc56"
_COMMON = "f0422a9c-5dc8-4440-b5bd-5df28835658a"
_CLIENT = "204d9f0c-2292-4080-9f42-40664e70f859"
K_CATEGORY, K_ID, K_HRESULT = _key(_COMMON, 1001), _key(_COMMON, 1002), _key(_COMMON, 1003)
K_OPCODE, K_PARAMS, K_RESPONSE, K_RESPONSE_PARAMS = (_key(_MTP, i) for i in (1001, 1002, 1003, 1004))
K_CONTEXT, K_TOTAL, K_TO_WRITE, K_WRITTEN, K_DATA, K_OPTIMAL = (_key(_MTP, i) for i in (1006, 1007, 1010, 1011, 1012, 1013))
CMD_NO_DATA, CMD_WRITE, CMD_WRITE_DATA, CMD_END = 12, 14, 16, 17
VT_UI4 = 19
E_BUSY = 0x800700AA
_CLIENT_KEYS = [_key(_CLIENT, i) for i in (2, 3, 4, 5, 9)]


def _hr(value, what):
    if value < 0:
        raise CableError("%s (0x%08X)" % (what, value & 0xFFFFFFFF))
    return value


class _Com:
    """COM nesnesine tablo sırasıyla çağrı yapar (ek kütüphane gerektirmez)."""

    def __init__(self, ptr):
        self.p = ptr if isinstance(ptr, c_void_p) else c_void_p(ptr)

    def call(self, index, *args):
        table = ctypes.cast(self.p, POINTER(POINTER(c_void_p))).contents
        types = [type(a) if not hasattr(a, "_obj") else c_void_p for a in args]
        return ctypes.WINFUNCTYPE(c_int32, c_void_p, *types)(table[index])(self.p, *args)

    def release(self):
        if self.p:
            self.call(2)
            self.p = c_void_p()

    def __del__(self):
        try:
            self.release()
        except Exception:
            pass


def _create(clsid, iid):
    out = c_void_p()
    _hr(ctypes.windll.ole32.CoCreateInstance(byref(GUID.of(clsid)), None, 1, byref(GUID.of(iid)), byref(out)), "Windows aygıt hizmeti açılamadı")
    return _Com(out)


class _Values(_Com):
    @classmethod
    def new(cls):
        c = _create("0c15d503-d017-47ce-9016-7b3f978721cc", "6848f6f2-3155-4f86-b6f5-263eeeab3143")
        v = cls(c.p)
        c.p = c_void_p()
        return v

    def set_str(self, k, s): _hr(self.call(7, byref(k), c_wchar_p(s)), "SetString")
    def set_u32(self, k, n): _hr(self.call(9, byref(k), c_uint32(n)), "SetUI4")
    def set_u64(self, k, n): _hr(self.call(13, byref(k), c_uint64(n)), "SetUI8")
    def set_guid(self, k, g): _hr(self.call(27, byref(k), byref(g)), "SetGuid")
    def set_buffer(self, k, addr, n): _hr(self.call(29, byref(k), c_void_p(addr), c_uint32(n)), "SetBuffer")
    def set_collection(self, k, c): _hr(self.call(33, byref(k), c.p), "SetCollection")

    def u32(self, k, default=None):
        n = c_uint32()
        return n.value if self.call(10, byref(k), byref(n)) >= 0 else default

    def error(self, k):
        n = c_int32()
        return n.value if self.call(20, byref(k), byref(n)) >= 0 else 0

    def text(self, k):
        s = c_void_p()
        if self.call(8, byref(k), byref(s)) < 0 or not s:
            return None
        try:
            return ctypes.wstring_at(s)
        finally:
            ctypes.windll.ole32.CoTaskMemFree(s)

    def u32_list(self, k):
        out = c_void_p()
        if self.call(34, byref(k), byref(out)) < 0 or not out:
            return []
        c, n, res = _Com(out), c_uint32(), []
        c.call(3, byref(n))
        for i in range(n.value):
            v = PROPVARIANT()
            if c.call(4, c_uint32(i), byref(v)) >= 0:
                res.append(v.value & 0xFFFFFFFF)
                ctypes.windll.ole32.PropVariantClear(byref(v))
        return res


def _u32_collection(items):
    c = _create("08a99e2f-6d6d-4b80-af5a-baf2bcbe4cb9", "89b2e422-4f1b-4316-bcef-a44afea83eb3")
    for x in items:
        _hr(c.call(5, byref(PROPVARIANT(vt=VT_UI4, value=x))), "Add")
    return c


def init_thread():
    """Bu modülü kullanan her iş parçacığında bir kez çağrılmalı."""
    ctypes.windll.ole32.CoInitializeEx(None, 0)


def list_devices(only_switch=True):
    """[(kimlik, ad)] — bağlı taşınabilir aygıtlar"""
    m = _create("0af10cec-2ecd-4b92-9581-34f6ae0637f3", "a1567595-4c2f-4574-a6fa-ecef917b9a40")
    m.call(4)
    n = c_uint32()
    _hr(m.call(3, c_void_p(), byref(n)), "Aygıtlar listelenemedi")
    if not n.value:
        return []
    ids = (c_void_p * n.value)()
    _hr(m.call(3, ctypes.cast(ids, c_void_p), byref(n)), "Aygıtlar listelenemedi")
    res = []
    for i in range(n.value):
        dev = ctypes.wstring_at(ids[i])
        ctypes.windll.ole32.CoTaskMemFree(c_void_p(ids[i]))
        if only_switch and USB_ID not in dev.lower():
            continue
        size, name = c_uint32(256), ctypes.create_unicode_buffer(256)
        ok = m.call(5, c_wchar_p(dev), ctypes.cast(name, c_void_p), byref(size)) >= 0
        res.append((dev, name.value if ok else ""))
    return res


class WpdTransport:
    def __init__(self, device_id):
        self.dev = _create("f7c0039a-4762-488a-b4b3-760ef9a1ba9b", "625e2df8-6392-4cf0-9ad1-3cfa5f17775c")
        info = _Values.new()
        info.set_str(_CLIENT_KEYS[0], "YamaNX")
        for k, v in zip(_CLIENT_KEYS[1:], (1, 0, 0, 0xC0000000)):
            info.set_u32(k, v)
        _hr(self.dev.call(3, c_wchar_p(device_id), info.p), "Switch'e bağlanılamadı")
        self.optimal = 0

    def close(self):
        if self.dev.p:
            self.dev.call(8)
            self.dev.release()

    def _send(self, command, fill):
        v = _Values.new()
        v.set_guid(K_CATEGORY, GUID.of(_MTP))
        v.set_u32(K_ID, command)
        fill(v)
        out = c_void_p()
        _hr(self.dev.call(4, c_uint32(0), v.p, byref(out)), "Switch'e komut gönderilemedi")
        r = _Values(out)
        _hr(r.error(K_HRESULT), "Switch bağlantısı kesildi")
        return r

    def command(self, op, params, data=None):
        coll = _u32_collection(params)

        def head(v):
            v.set_u32(K_OPCODE, op)
            v.set_collection(K_PARAMS, coll)
            if data is not None:
                v.set_u64(K_TOTAL, len(data))

        if data is None:
            r = self._send(CMD_NO_DATA, head)
        else:
            r = self._send(CMD_WRITE, head)
            context = r.text(K_CONTEXT) or ""
            self.optimal = r.u32(K_OPTIMAL, 0) or 262144
            buf = (c_uint8 * len(data)).from_buffer_copy(data)
            base, at = ctypes.addressof(buf), 0
            while at < len(data):
                n = min(self.optimal, len(data) - at)

                def part(v):
                    v.set_str(K_CONTEXT, context)
                    v.set_u32(K_TO_WRITE, n)
                    v.set_buffer(K_DATA, base + at, n)
                w = self._send(CMD_WRITE_DATA, part).u32(K_WRITTEN, 0)
                if not w:
                    raise CableError("Switch veri almayı bıraktı")
                at += w
            r = self._send(CMD_END, lambda v: v.set_str(K_CONTEXT, context))
        return r.u32(K_RESPONSE, 0), r.u32_list(K_RESPONSE_PARAMS)


def open_device(device_id):
    return WpdTransport(device_id)


UNAVAILABLE = "Windows'un taşınabilir aygıt desteği açılamadı (Windows N sürümünde Medya Özellik Paketi gerekir)"

if sys.platform == "darwin":
    UNAVAILABLE = "Mac'in kamera hizmetine ulaşılamadı. Kabloyu çıkarıp takın, olmazsa Mac'i yeniden başlatın"

    def init_thread():
        pass

    def list_devices(only_switch=True):
        import switch_cable_mac
        return switch_cable_mac.list_devices(only_switch)

    def open_device(device_id):
        import switch_cable_mac
        return switch_cable_mac.MacTransport(device_id)
