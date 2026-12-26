# -*- coding: utf-8 -*-
"""
YamaNX PC - Modern Desktop Edition
Powered by Eel & Chromium / Edge WebView
Created with deep love for the Turkish Switch community by SertAy.
"""

import os
import sys
import re
import json
import time
import shutil
import hashlib
import urllib.request
import urllib.parse
import threading
import webbrowser
import requests
import signal
import socket
import subprocess
import ctypes

IS_MAC = sys.platform == "darwin"
if IS_MAC:
    # Paketlenmiş Python Mac'in sertifika deposunu bulamaz; güvenli bağlantılar için kendi listesini kullan
    import certifi
    os.environ.setdefault("SSL_CERT_FILE", certifi.where())

import eel
import webview

# Windows AppUserModelID for taskbar icon
try:
    ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID('sertay.yamanx.pc.v2')
except Exception:
    pass

import emulator_installer as ei
import fast_download
import switch_cable as sc

# ==============================================================================
# 1. AYARLAR VE DİZİN YAPILANDIRMASI
# ==============================================================================
CURRENT_VERSION = "2.6.0"

PLATFORM_NAME = "Mac" if IS_MAC else "PC"
SETTINGS_DIR = ei.get_settings_dir()
os.makedirs(SETTINGS_DIR, exist_ok=True)

FAVORITES_FILE = os.path.join(SETTINGS_DIR, "favorites.txt")
TEMP_DOWNLOAD_DIR = os.path.join(SETTINGS_DIR, "temp_downloads")
os.makedirs(TEMP_DOWNLOAD_DIR, exist_ok=True)
RESUME_DIR = os.path.join(SETTINGS_DIR, "indirme")   # Yarım kalan indirme burada bekler, sonra kaldığı yerden sürer
TARGET_FILE = os.path.join(SETTINGS_DIR, "hedef.txt")

GITHUB_YAMALAR_URL = "https://gist.githubusercontent.com/sertay1/fd1ba783e1b1c57ddb0c11e2e6bf1ea7/raw/yamalar.txt"
HD_COVERS_MAP_URL = "https://raw.githubusercontent.com/sertay1/YamaNX/main/docs/hd-covers.json"

# Yerel Kapak Fotoğrafları Dizini (HD ve Yedek önbellek ayrı tutulur! #15)
COVERS_DIR = os.path.join(SETTINGS_DIR, "Covers_HD")
COVERS_FALLBACK_DIR = os.path.join(SETTINGS_DIR, "Covers_Fallback")
os.makedirs(COVERS_DIR, exist_ok=True)
os.makedirs(COVERS_FALLBACK_DIR, exist_ok=True)

_hd_covers_lock = threading.Lock()
_hd_covers_map = None
_hd_covers_last_fail = 0.0
_server_port = 0

def get_hd_covers_map():
    global _hd_covers_map, _hd_covers_last_fail
    if _hd_covers_map is not None:
        return _hd_covers_map
    if _hd_covers_last_fail and (time.time() - _hd_covers_last_fail) < 60.0:
        return {}
    with _hd_covers_lock:
        if _hd_covers_map is not None:
            return _hd_covers_map
        if _hd_covers_last_fail and (time.time() - _hd_covers_last_fail) < 60.0:
            return {}
        try:
            req = urllib.request.Request(HD_COVERS_MAP_URL, headers={'User-Agent': 'Mozilla/5.0'})
            with urllib.request.urlopen(req, timeout=5) as resp:
                data = json.loads(resp.read().decode("utf-8", errors="ignore"))
                if isinstance(data, dict) and data:
                    _hd_covers_map = {str(k).upper(): str(v) for k, v in data.items() if v}
                    _hd_covers_last_fail = 0.0
                    return _hd_covers_map
        except Exception:
            pass
        _hd_covers_last_fail = time.time()
        return {}

threading.Thread(target=get_hd_covers_map, daemon=True).start()

# Web Assets Path (PyInstaller Frozen vs Dev)
if getattr(sys, "frozen", False):
    BASE_DIR = sys._MEIPASS
    WEB_DIR = os.path.join(BASE_DIR, "web")
else:
    BASE_DIR = os.path.dirname(os.path.abspath(__file__))
    WEB_DIR = os.path.join(BASE_DIR, "web")

eel.init(WEB_DIR)

# Origin denetimi: yabancı web sitelerinden yerel Eel sunucusuna istekleri engelle (#13)
@eel.btl.hook('before_request')
def _verify_local_origin():
    origin = eel.btl.request.headers.get('Origin')
    if origin and _server_port:
        allowed = (f"http://localhost:{_server_port}", f"http://127.0.0.1:{_server_port}")
        if origin.rstrip('/') not in allowed:
            eel.btl.abort(403, "Forbidden origin")

# Yerel Kapak Fotoğraflarını Anında Sunan HTTP Route (0ms loopback)
@eel.btl.route('/covers/<filename>')
def serve_cover(filename):
    safe_name = os.path.basename(filename)
    hd_file = os.path.join(COVERS_DIR, safe_name)
    if os.path.exists(hd_file) and os.path.getsize(hd_file) > 1000:
        return eel.btl.static_file(safe_name, root=COVERS_DIR, mimetype='image/jpeg')

    # Önce HD Nintendo eShop afişini dene ve sadece HD'yi Covers_HD içine kaydet
    tid = os.path.splitext(safe_name)[0].upper()
    hd_url = get_hd_covers_map().get(tid)
    if hd_url:
        try:
            req = urllib.request.Request(hd_url, headers={'User-Agent': 'Mozilla/5.0'})
            with urllib.request.urlopen(req, timeout=6) as resp:
                data = resp.read()
                if len(data) > 1000:
                    tmp_file = f"{hd_file}.{threading.get_ident()}.tmp"
                    with open(tmp_file, "wb") as f:
                        f.write(data)
                    os.replace(tmp_file, hd_file)
                    return eel.btl.static_file(safe_name, root=COVERS_DIR, mimetype='image/jpeg')
        except Exception:
            pass

    # Yedek kapağı Covers_Fallback'ten sun/kaydet (HD haritası gelince otomatik HD'ye yükselsin!)
    fb_file = os.path.join(COVERS_FALLBACK_DIR, safe_name)
    if os.path.exists(fb_file) and os.path.getsize(fb_file) > 1000:
        return eel.btl.static_file(safe_name, root=COVERS_FALLBACK_DIR, mimetype='image/jpeg')

    fb_url = f"https://raw.githubusercontent.com/sertay1/YamaNX-Covers/main/{safe_name}"
    try:
        req = urllib.request.Request(fb_url, headers={'User-Agent': 'Mozilla/5.0'})
        with urllib.request.urlopen(req, timeout=6) as resp:
            data = resp.read()
            if len(data) > 1000:
                tmp_file = f"{fb_file}.{threading.get_ident()}.tmp"
                with open(tmp_file, "wb") as f:
                    f.write(data)
                os.replace(tmp_file, fb_file)
                return eel.btl.static_file(safe_name, root=COVERS_FALLBACK_DIR, mimetype='image/jpeg')
    except Exception:
        pass

    return eel.btl.HTTPError(404, "Cover not found")

# ==============================================================================
# 2. VERİ YÖNETİMİ
# ==============================================================================
class Patch:
    def __init__(self, name, title_id, download_url, yapimci, patch_version, size="Bilinmiyor", original_index=0, description="", sha256=""):
        self.name = str(name).strip()
        self.title_id = str(title_id).strip().upper()
        self.download_url = str(download_url).strip()
        self.yapimci = str(yapimci).strip() if yapimci else "Bilinmiyor"
        self.patch_version = str(patch_version).strip() if patch_version else "v1.0"
        self.size = str(size).strip()
        self.description = str(description).strip() if description else ""
        self.sha256 = str(sha256).strip().lower() if sha256 else ""
        self.size_bytes = parse_size_to_bytes(self.size)
        self.original_index = original_index

    def to_dict(self):
        return {
            "name": self.name,
            "title_id": self.title_id,
            "download_url": self.download_url,
            "yapimci": self.yapimci,
            "patch_version": self.patch_version,
            "size": self.size,
            "description": self.description,
            "sha256": self.sha256,
            "size_bytes": self.size_bytes,
            "original_index": self.original_index,
        }

all_patches = []
favorites_set = set()
active_emulator = "Ryujinx"
target_mode = "emulator"   # "emulator" ya da "switch" (kabloyla)
_closing = False

# Her kurulum için izole iptal belirteci ve kurulum kimliği (#49, #50)
_install_lock = threading.Lock()
_active_install_id = 0
_active_cancel_event = None
_active_install_running = False
_worker_lock = threading.Lock()   # İptal edilen iş bitmeden yenisi aynı dosyalara dokunmasın

def _is_install_active():
    with _install_lock:
        return _active_install_running

def _cleanup_temp_downloads():
    try:
        for fn in os.listdir(TEMP_DOWNLOAD_DIR):
            fp = os.path.join(TEMP_DOWNLOAD_DIR, fn)
            try:
                if os.path.isfile(fp):
                    os.remove(fp)
                elif os.path.isdir(fp):
                    shutil.rmtree(fp, ignore_errors=True)
            except Exception:
                pass
    except Exception:
        pass

def _clean_resume_dir(keep=None, older_than=0.0):
    """Yarım kalan indirmeleri siler; keep: korunacak Title ID, older_than: yalnızca bu saniyeden eskiler"""
    try:
        for name in os.listdir(RESUME_DIR):
            path = os.path.join(RESUME_DIR, name)
            if name != keep and time.time() - os.path.getmtime(path) >= older_than:
                fast_download.clear(path)
    except OSError:
        pass

def load_target_mode():
    global target_mode
    try:
        with open(TARGET_FILE, encoding="utf-8") as f:
            target_mode = "switch" if f.read().strip() == "switch" else "emulator"
    except OSError:
        target_mode = "emulator"

def parse_size_to_bytes(size_str):
    if not size_str or size_str == "Bilinmiyor":
        return 0
    s = size_str.upper().strip().replace(",", ".")
    m = re.search(r"([0-9]+(?:\.[0-9]+)?)\s*([A-Z]+)?", s)
    if not m:
        return 0
    try:
        val = float(m.group(1))
    except Exception:
        return 0
    unit = m.group(2) or ""
    if "GB" in unit:
        return int(val * 1024 * 1024 * 1024)
    elif "MB" in unit:
        return int(val * 1024 * 1024)
    elif "KB" in unit:
        return int(val * 1024)
    return int(val)

def load_favorites():
    global favorites_set
    favorites_set = set()
    if os.path.exists(FAVORITES_FILE):
        try:
            with open(FAVORITES_FILE, "r", encoding="utf-8") as f:
                for line in f:
                    tid = line.strip().upper()
                    if tid:
                        favorites_set.add(tid)
        except Exception as e:
            print(f"Favoriler okunamadı: {e}")

def save_favorites():
    try:
        with open(FAVORITES_FILE, "w", encoding="utf-8") as f:
            for tid in sorted(favorites_set):
                f.write(f"{tid}\n")
    except Exception as e:
        print(f"Favoriler kaydedilemedi: {e}")

def load_patches_from_text(text_content):
    patches = []
    lines = text_content.strip().split("\n")
    for index, line in enumerate(lines):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split("|")
        if len(parts) >= 2:
            name = parts[0].strip()
            tid = re.sub(r"[^a-zA-Z0-9]", "", parts[1]).upper().strip()
            if not tid:
                continue
            url = parts[2].strip() if len(parts) > 2 else ""
            yap = parts[3].strip() if len(parts) > 3 else "Bilinmiyor"
            ver = "v1.0"
            size = "Bilinmiyor"
            desc = ""

            # Akıllı boyut, sürüm, açıklama ve opsiyonel SHA-256 ayrıştırma (#35)
            sha256 = ""
            if len(parts) >= 6:
                ver = parts[4].strip()
                size = parts[5].strip()
                if len(parts) >= 7:
                    tail = [p.strip() for p in parts[6:]]
                    last_c = tail[-1]
                    if last_c.lower().startswith("sha256:"):
                        last_c = last_c[7:].strip()
                    if re.fullmatch(r"[0-9a-fA-F]{64}", last_c):
                        sha256 = last_c.lower()
                        tail = tail[:-1]
                    desc = "|".join(tail).strip()
            elif len(parts) == 5:
                p4 = parts[4].strip()
                if "MB" in p4.upper() or "GB" in p4.upper() or "KB" in p4.upper():
                    size = p4
                else:
                    ver = p4
            elif len(parts) == 4:
                p3 = parts[3].strip()
                if "MB" in p3.upper() or "GB" in p3.upper() or "KB" in p3.upper():
                    size = p3
                    yap = "Bilinmiyor"

            # Eğer boyut hala bilinmiyorsa diğer alanlarda MB/GB ara
            if size == "Bilinmiyor":
                for p in reversed(parts[2:]):
                    if re.search(r"\b\d+(\.\d+)?\s*(MB|GB|KB)\b", p.upper()):
                        size = p.strip()
                        if p == yap:
                            yap = "Bilinmiyor"
                        break

            patches.append(Patch(name, tid, url, yap, ver, size, original_index=index, description=desc, sha256=sha256))
    return patches

def fetch_patches():
    global all_patches
    user_txt = os.path.join(SETTINGS_DIR, "yamalar.txt")
    bundled_txt = os.path.join(BASE_DIR, "yamalar.txt")
    cached_text = ""

    # 1. Yerel dosyadan hemen yükle (varsa güncel AppData önbelleğinden, yoksa paketli dosyadan)
    load_source = user_txt if (os.path.exists(user_txt) and os.path.getsize(user_txt) > 1000) else bundled_txt
    if os.path.exists(load_source):
        try:
            with open(load_source, "r", encoding="utf-8") as f:
                cached_text = f.read()
                all_patches = load_patches_from_text(cached_text)
        except Exception as e:
            print(f"Yerel yamalar.txt okuma hatası: {e}")

    # 2. GitHub Gist üzerinden arka planda güncelle: sayıyı değil İÇERİĞİ karşılaştır (#14)
    def _remote_fetch():
        global all_patches
        try:
            req = urllib.request.Request(GITHUB_YAMALAR_URL, headers={"User-Agent": "YamaNX-PC"})
            with urllib.request.urlopen(req, timeout=8) as response:
                content = response.read().decode("utf-8")
                remote_patches = load_patches_from_text(content)
                if len(remote_patches) > 0:
                    changed = (content.strip() != cached_text.strip())
                    all_patches = remote_patches
                    with open(user_txt, "w", encoding="utf-8") as f:
                        f.write(content)
                    if changed:
                        try:
                            eel.on_patches_refreshed([p.to_dict() for p in all_patches])()
                        except Exception:
                            pass
        except Exception as e:
            print(f"Gist güncelleme hatası: {e}")

    threading.Thread(target=_remote_fetch, daemon=True).start()

def scan_installed_ids(emulator_id):
    """Seçili emülatörde kurulu olan tüm yama Title ID'lerini döndürür (Ultra Hızlı - O(1) Dizin Taraması)."""
    mods_root = ei.resolve_mods_root(emulator_id)
    if not mods_root or not os.path.isdir(mods_root):
        return []

    installed = set()
    known_tids = {p.title_id.upper() for p in all_patches} if all_patches else None
    try:
        for entry in os.scandir(mods_root):
            if entry.is_dir():
                tid = entry.name.upper()
                if known_tids is not None and tid not in known_tids:
                    continue
                mod_dir = os.path.join(entry.path, ei.DEFAULT_MOD_NAME)
                if os.path.isdir(mod_dir):
                    has_romfs = os.path.isdir(os.path.join(mod_dir, "romfs"))
                    has_exefs = os.path.isdir(os.path.join(mod_dir, "exefs"))
                    if has_romfs or has_exefs:
                        installed.add(tid)
                        continue
                # Eski manifest uyumluluğu
                if os.path.isfile(os.path.join(entry.path, "YamaNX_manifest.txt")):
                    installed.add(tid)
    except Exception as e:
        print(f"Mod tarama hatası: {e}")
    return list(installed)

def get_emulators_status():
    status = {}
    for emu in ["Ryujinx", "Yuzu", "Citron", "Eden"]:
        droot = ei.resolve_data_root(emu)
        mroot = ei.resolve_mods_root(emu)
        is_detected = droot is not None and os.path.exists(droot)
        status[emu] = {
            "is_detected": is_detected,
            "data_root": droot or "Bulunamadı",
            "mods_root": mroot or "Bulunamadı"
        }
    return status

def init_active_emulator():
    global active_emulator
    saved = ei.get_saved_active_emulator()
    status = get_emulators_status()
    if saved and saved in status:
        active_emulator = saved
        return
    # Kayıtlı tercih yoksa sistemde kurulu olan ilk emülatörü otomatik seç
    for emu in ["Ryujinx", "Yuzu", "Citron", "Eden"]:
        if status.get(emu, {}).get("is_detected"):
            active_emulator = emu
            return
    active_emulator = "Ryujinx"

def choose_emulator_directory(emulator_id):
    """
    Önce PyWebView'in yerel Windows klasör seçicisini dener (ana pencereye bağlı modül olarak açılır),
    mümkün değilse Tkinter klasör seçicisine geri döner.
    """
    global main_window
    cfg = ei.get_emulator_config(emulator_id)
    if main_window is not None:
        try:
            dialog_cls = getattr(webview, "FileDialog", None)
            folder_mode = dialog_cls.FOLDER if (dialog_cls and hasattr(dialog_cls, "FOLDER")) else webview.FOLDER_DIALOG
            start_dir = ei.resolve_data_root(emulator_id) or os.path.expanduser("~")
            if not os.path.isdir(start_dir):
                start_dir = os.path.expanduser("~")
            result = main_window.create_file_dialog(folder_mode, directory=start_dir, allow_multiple=False)
            if result:
                chosen_path = result[0] if isinstance(result, (list, tuple)) else str(result)
                if chosen_path and os.path.isdir(chosen_path):
                    norm = os.path.normpath(chosen_path)
                    if cfg:
                        ei.save_emulator_path(cfg["id"], norm)
                    return norm
            return None
        except Exception as e:
            print(f"WebView klasör seçici uyarısı (Tkinter'a geçiliyor): {e}")

    return ei.select_folder_dialog(emulator_id)

def is_newer_version(remote_tag, current_ver):
    def parse_parts(v):
        clean = v.lower().replace("v", "").strip()
        parts = []
        for part in clean.split("."):
            digits = "".join(c for c in part if c.isdigit())
            if digits:
                parts.append(int(digits))
        return parts

    r_parts = parse_parts(remote_tag)
    c_parts = parse_parts(current_ver)
    max_len = max(len(r_parts), len(c_parts))
    for i in range(max_len):
        r = r_parts[i] if i < len(r_parts) else 0
        c = c_parts[i] if i < len(c_parts) else 0
        if r > c:
            return True
        if r < c:
            return False
    return False

# ==============================================================================
# 3. EEL KÖPRÜ METOTLARI (PYTHON <-> JAVASCRIPT)
# ==============================================================================
@eel.expose
def get_initial_data():
    load_favorites()
    init_active_emulator()
    installed = _shown_installed_ids()
    emus_status = get_emulators_status()

    return {
        "patches": [p.to_dict() for p in all_patches],
        "favorites": list(favorites_set),
        "installed_ids": installed,
        "emulators": emus_status,
        "active_emulator": active_emulator,
        "target_mode": target_mode,
        "version": CURRENT_VERSION,
        "platform": PLATFORM_NAME
    }

def _shown_installed_ids():
    # Switch'teki yamalar buradan görülemez; emülatördekiler de Switch'te kuruluymuş gibi görünmesin
    return [] if target_mode == "switch" else scan_installed_ids(active_emulator)

@eel.expose
def set_target_mode(mode):
    global target_mode
    target_mode = "switch" if mode == "switch" else "emulator"
    try:
        with open(TARGET_FILE, "w", encoding="utf-8") as f:
            f.write(target_mode)
    except OSError:
        pass
    return {"target_mode": target_mode, "installed_ids": _shown_installed_ids()}

_switch_state = {"connected": False, "error": ""}

@eel.expose
def get_switch_state():
    return _switch_state

def _watch_switch():
    """Switch hedefi seçiliyken kablonun takılı olup olmadığını izler (yalnızca bakar)"""
    global _switch_state
    sc.init_thread()
    while True:
        if target_mode == "switch" and not _is_install_active():
            try:
                _switch_state = {"connected": bool(sc.list_devices()), "error": ""}
            except Exception:
                _switch_state = {"connected": False, "error": sc.UNAVAILABLE}
        time.sleep(1.5)

@eel.expose
def set_active_emulator(emulator_id):
    global active_emulator
    cfg = ei.get_emulator_config(emulator_id)
    if cfg:
        active_emulator = cfg["name"]
        ei.save_active_emulator(active_emulator)
    installed = scan_installed_ids(active_emulator)
    return {
        "active_emulator": active_emulator,
        "installed_ids": installed
    }

@eel.expose
def toggle_favorite(title_id):
    tid = title_id.upper().strip()
    if tid in favorites_set:
        favorites_set.remove(tid)
    else:
        favorites_set.add(tid)
    save_favorites()
    return list(favorites_set)

def _open_folder(path):
    if IS_MAC:
        subprocess.Popen(["open", path])
    else:
        os.startfile(path)

@eel.expose
def open_emulator_folder(emulator_id):
    mroot = ei.resolve_mods_root(emulator_id)
    droot = ei.resolve_data_root(emulator_id)
    if mroot:
        if not os.path.exists(mroot) and droot and os.path.exists(droot):
            try:
                os.makedirs(mroot, exist_ok=True)
            except Exception:
                pass
        if os.path.exists(mroot):
            _open_folder(mroot)
            return True
    if droot and os.path.exists(droot):
        _open_folder(droot)
        return True
    return False

@eel.expose
def select_emulator_folder(emulator_id):
    global active_emulator
    chosen = choose_emulator_directory(emulator_id)
    if chosen:
        cfg = ei.get_emulator_config(emulator_id)
        if cfg:
            active_emulator = cfg["name"]
            ei.save_active_emulator(active_emulator)
    emus_status = get_emulators_status()
    installed = scan_installed_ids(active_emulator)
    return {
        "chosen": chosen is not None,
        "info": emus_status.get(emulator_id),
        "emulators": emus_status,
        "active_emulator": active_emulator,
        "installed_ids": installed
    }

@eel.expose
def open_mod_folder(emulator_id, title_id):
    target = ei.build_target_path(emulator_id, title_id)
    if target and os.path.exists(target):
        _open_folder(target)
        return True
    return False

_ALLOWED_EXTERNAL_HOSTS = {
    "sertay1.github.io",
    "github.com",
    "www.github.com",
    "discord.gg",
    "discord.com",
    "www.youtube.com",
    "youtube.com",
    "youtu.be",
    "www.instagram.com",
    "instagram.com",
    "www.tiktok.com",
    "tiktok.com",
    "linktr.ee",
}

@eel.expose
def open_external_url(url):
    """Yalnızca izin verilen HTTPS adreslerini tarayıcıda açar (#13)."""
    try:
        parsed = urllib.parse.urlparse(str(url).strip())
        host = (parsed.hostname or "").lower()
        if parsed.scheme != "https" or host not in _ALLOWED_EXTERNAL_HOSTS:
            return False
        webbrowser.open(str(url).strip())
        return True
    except Exception:
        return False

@eel.expose
def is_install_active():
    return _is_install_active()

@eel.expose
def cancel_download():
    with _install_lock:
        if _active_cancel_event is not None:
            _active_cancel_event.set()

@eel.expose
def uninstall_patch(title_id, emulator_id):
    res = ei.uninstall_patch(emulator_id, title_id)
    return res

@eel.expose
def check_for_updates(is_manual=False):
    threading.Thread(target=_check_updates_worker, args=(is_manual,), daemon=True).start()

def _is_my_asset(name):
    """Release dosyaları: YamaNX.PC.exe, YamaNX.Mac.AppleSilicon.dmg, YamaNX.Mac.Intel.dmg"""
    if IS_MAC:
        import platform
        return name.endswith(".dmg") and ("intel" in name) == (platform.machine() == "x86_64")
    return name.endswith(".exe") or "pc" in name

def _check_updates_worker(is_manual):
    try:
        url = "https://api.github.com/repos/sertay1/YamaNX/releases/latest"
        req = urllib.request.Request(url, headers={"User-Agent": "YamaNX-PC"})
        with urllib.request.urlopen(req, timeout=10) as r:
            data = json.loads(r.read().decode("utf-8"))

        tag_name = data.get("tag_name", "").strip()
        body = data.get("body", "").strip()
        assets = data.get("assets", [])
        download_url = data.get("html_url", "https://github.com/sertay1/YamaNX/releases")

        for asset in assets:
            aname = asset.get("name", "").lower()
            if _is_my_asset(aname):
                download_url = asset.get("browser_download_url", download_url)
                break

        has_update = is_newer_version(tag_name, CURRENT_VERSION)
        eel.on_update_check_result({
            "is_manual": is_manual,
            "has_update": has_update,
            "tag_name": tag_name,
            "current_version": CURRENT_VERSION,
            "release_notes": body,
            "download_url": download_url
        })
    except Exception as e:
        eel.on_update_check_result({
            "is_manual": is_manual,
            "error": str(e),
            "current_version": CURRENT_VERSION,
            "has_update": False
        })

@eel.expose
def start_install(title_id, emulator_id):
    global _active_install_id, _active_cancel_event, _active_install_running
    with _install_lock:
        if _active_cancel_event is not None:
            _active_cancel_event.set()
        _active_install_id += 1
        my_id = _active_install_id
        my_cancel = threading.Event()
        _active_cancel_event = my_cancel
        _active_install_running = True
    threading.Thread(target=_install_worker, args=(title_id, emulator_id, my_id, my_cancel), daemon=True).start()

def _download_patch(patch, cancel_event, emit, low, high):
    """Yamayı indirir, dosyanın yolunu döndürür. Yarım kalmışsa kaldığı yerden sürer"""
    folder = os.path.join(RESUME_DIR, patch.title_id)
    _clean_resume_dir(keep=patch.title_id)
    last = [None]

    def progress(done, total, speed, waiting):
        mb = 1024 * 1024
        pct = low + int(done * (high - low) / total) if total else low
        text = "Bağlantı bekleniyor: " if waiting else "İndiriliyor: "
        text += f"{done / mb:.1f} MB" + (f" / {total / mb:.1f} MB" if total else "")
        if speed > 0 and not waiting:
            text += f"  •  {speed / mb:.1f} MB/sn"
        if text != last[0]:
            last[0] = text
            emit(pct, text)

    emit(low, "Sunucuya bağlanılıyor...")
    try:
        path = fast_download.download(patch.download_url, folder, progress, cancel_event.is_set)
    except fast_download.DownloadCancelled:
        if not _closing:      # Program kapanıyorsa sakla, sonra kaldığı yerden sürsün
            fast_download.clear(folder)
        raise
    if patch.sha256:
        emit(high, "Dosya doğrulanıyor...")
        hasher = hashlib.sha256()
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(1024 * 1024), b""):
                hasher.update(chunk)
        if hasher.hexdigest().lower() != patch.sha256:
            fast_download.clear(folder)
            raise fast_download.DownloadError("Dosya bütünlüğü (SHA-256) doğrulanamadı! İndirme bozuk olabilir.")
    return path

def _send_to_switch(patch, path, cancel_event, emit):
    """Switch bağlanana kadar bekler, yamayı gönderir ve Switch kurana kadar durumu izler"""
    sc.init_thread()
    failures = 0
    waiting = "Switch bekleniyor. Switch'te YamaNX > Ayarlar > Kabloyla Yama Al ekranını aç ve kabloyu tak."
    mb = 1024 * 1024
    while True:
        if cancel_event.is_set():
            raise sc.CableCancelled("İptal edildi")
        try:
            devices = sc.list_devices()
        except sc.CableError:
            raise sc.CableRefused(sc.UNAVAILABLE)
        if not devices:
            emit(60, waiting)
            time.sleep(0.7)
            continue
        link = None
        started = time.time()

        def sending(done, total):
            speed = done / max(0.1, time.time() - started) / mb
            emit(60 + int(done * 30 / total), f"Switch'e gönderiliyor: {done / mb:.1f} MB / {total / mb:.1f} MB  •  {speed:.1f} MB/sn")

        try:
            link = sc.open_device(devices[0][0])
            sc.CableClient(link).send_patch(
                patch.title_id, patch.name, path, sending,
                lambda pct: emit(90 + pct * 9 // 100, f"Switch'e kuruluyor... %{pct}"), cancel_event.is_set)
            return
        except (sc.CableRefused, sc.CableCancelled):
            raise
        except sc.CableError as e:
            failures += 1
            if failures >= 8:
                raise sc.CableError(f"{e}. Kabloyu çıkarıp takın ve tekrar deneyin.")
            emit(60, "Switch bağlantısı kuruluyor...")
            time.sleep(1.5)
        finally:
            if link:
                link.close()

def _install_worker(title_id, emulator_id, install_id, cancel_event):
    with _worker_lock:
        _run_install(title_id, emulator_id, install_id, cancel_event)

def _run_install(title_id, emulator_id, install_id, cancel_event):
    global active_emulator, _active_install_running

    def _is_current():
        with _install_lock:
            return install_id == _active_install_id

    def _emit_progress(pct, msg):
        if _is_current():
            try:
                eel.on_install_progress(pct, msg)
            except Exception:
                pass

    def _emit_error(msg):
        if _is_current():
            try:
                eel.on_install_error(msg)
            except Exception:
                pass

    def _emit_complete(res):
        if _is_current():
            try:
                eel.on_install_complete(res)
            except Exception:
                pass

    try:
        patch = next((p for p in all_patches if p.title_id.upper() == title_id.upper()), None)
        if not patch:
            _emit_error("Yama veritabanında bulunamadı!")
            return

        folder = os.path.join(RESUME_DIR, patch.title_id)
        if emulator_id == "Switch":
            path = _download_patch(patch, cancel_event, _emit_progress, 3, 60)
            _send_to_switch(patch, path, cancel_event, _emit_progress)
            fast_download.clear(folder)
            _emit_complete({"switch": True, "title_id": title_id})
            return

        cfg = ei.get_emulator_config(emulator_id) or ei.get_emulator_config(active_emulator)
        if not cfg:
            _emit_error(f"Geçersiz emülatör seçimi: {emulator_id}")
            return
        target_emu_name = cfg["name"]

        # Emülatör klasör kontrolü
        mods_root = ei.resolve_mods_root(target_emu_name)
        if not mods_root:
            _emit_progress(2, f"Lütfen {target_emu_name} klasörünü seçin...")
            chosen = choose_emulator_directory(target_emu_name)
            if not chosen:
                _emit_error(f"{target_emu_name} mod klasörü seçilmedi.")
                return
            mods_root = ei.resolve_mods_root(target_emu_name)

        # Disk boş alan kontrolü (#54)
        est_need = max(patch.size_bytes * 2 + 20 * 1024 * 1024, 32 * 1024 * 1024) if patch.size_bytes > 0 else 32 * 1024 * 1024
        try:
            free_tmp = shutil.disk_usage(TEMP_DOWNLOAD_DIR).free
            check_target = mods_root if (mods_root and os.path.exists(mods_root)) else os.path.dirname(mods_root or TEMP_DOWNLOAD_DIR)
            free_dst = shutil.disk_usage(check_target).free if os.path.exists(check_target) else free_tmp
            if free_tmp < est_need or free_dst < est_need:
                min_free_mb = min(free_tmp, free_dst) // (1024 * 1024)
                need_mb = (est_need + 1048575) // (1024 * 1024)
                _emit_error(f"Diskte yeterli boş alan yok! ({min_free_mb} MB boş, yaklaşık {need_mb} MB gerekli)")
                return
        except Exception:
            pass

        temp_zip = _download_patch(patch, cancel_event, _emit_progress, 5, 85)

        _emit_progress(86, f"Arşiv ayıklanıyor ve {target_emu_name} mod klasörüne kuruluyor...")

        last_extract_pct = 86
        def _on_extract_progress(copied, total, rel_dest):
            nonlocal last_extract_pct
            if total > 0:
                pct = 86 + int((copied / total) * 13)
                pct = max(86, min(99, pct))
                if pct != last_extract_pct or copied == total:
                    last_extract_pct = pct
                    _emit_progress(
                        pct,
                        f"Dosyalar çıkartılıyor ({copied}/{total}): {os.path.basename(rel_dest)}"
                    )

        install_res = ei.install_patch(
            patch_source=temp_zip,
            emulator_key=target_emu_name,
            title_id=title_id,
            progress_callback=_on_extract_progress,
            cancel_check=cancel_event.is_set
        )

        fast_download.clear(folder)
        if install_res.get("success"):
            install_res["title_id"] = title_id
            install_res["emulators"] = get_emulators_status()
            install_res["active_emulator"] = target_emu_name
            _emit_complete(install_res)
        else:
            err = install_res.get("error", "Bilinmeyen kurulum hatası oluştu.")
            _emit_error(err)

    except sc.CableCancelled:
        if not _closing:
            _clean_resume_dir()
        _emit_error("Kurulum iptal edildi.")
    except (fast_download.DownloadError, sc.CableError) as e:
        if getattr(e, "reason", 0) == sc.R_INSTALL:
            _clean_resume_dir()   # Dosya bozuk olabilir, tekrar denenirse baştan insin
        _emit_error(str(e))       # Diğer hatalarda indirilen dosya durur, yeniden inmez
    except Exception as e:
        _emit_error(f"İndirme veya kurulum hatası: {str(e)}")
    finally:
        with _install_lock:
            if install_id == _active_install_id:
                _active_install_running = False

# ==============================================================================
# 4. PENCERE VE ÇERÇEVESİZ BAŞLIK YÖNETİMİ
# ==============================================================================
main_window = None
main_hwnd = None
is_window_maximized = False

@eel.expose
def window_minimize():
    global main_window
    if main_window:
        try:
            main_window.minimize()
        except Exception:
            pass

@eel.expose
def window_toggle_maximize():
    global main_window, is_window_maximized
    if main_window:
        try:
            if is_window_maximized:
                main_window.restore()
                is_window_maximized = False
            else:
                main_window.maximize()
                is_window_maximized = True
            try:
                eel.on_window_state_changed(is_window_maximized)()
            except Exception:
                pass
        except Exception as e:
            print("Maximize toggle error:", e)

@eel.expose
def window_close():
    global main_window
    cancel_download()
    if main_window:
        try:
            main_window.destroy()
        except Exception:
            pass

@eel.expose
def window_start_drag():
    global main_hwnd
    if main_hwnd:
        try:
            ctypes.windll.user32.ReleaseCapture()
            ctypes.windll.user32.SendMessageW(main_hwnd, 0x0112, 0xF012, 0)
        except Exception:
            pass

def _confirm_close():
    text = "Şu anda bir yama kurulumu devam ediyor. Kapatırsanız kurulum iptal edilecek.\nYine de kapatılsın mı?"
    if IS_MAC:
        script = 'display dialog "%s" with title "YamaNX" buttons {"Vazgeç", "Kapat"} default button "Vazgeç" with icon caution' % text.replace("\n", " ")
        try:
            return "Kapat" in subprocess.run(["osascript", "-e", script], capture_output=True, text=True).stdout
        except OSError:
            return True
    res = ctypes.windll.user32.MessageBoxW(main_hwnd or 0, text, "YamaNX PC - Kurulum Devam Ediyor", 0x00000004 | 0x00000030)  # MB_YESNO | MB_ICONWARNING
    return res == 6  # IDYES

def _end_process():
    """Arka planda takılan bir iş parçacığı programı açık tutmasın."""
    os.kill(os.getpid(), signal.SIGTERM)

def _finish_and_exit(grace=0.0):
    # İptal edilen kurulum geçici dosyalarını silebilsin diye kısa süre bekle
    deadline = time.time() + 10
    while _is_install_active() and time.time() < deadline:
        time.sleep(0.1)
    time.sleep(grace)
    _end_process()

def find_free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(('localhost', 0))
    port = s.getsockname()[1]
    s.close()
    return port

# ==============================================================================
# 5. UYGULAMA BAŞLANGICI
# ==============================================================================
def main():
    global main_window, main_hwnd, _server_port
    _cleanup_temp_downloads()  # Eski sürümlerin bıraktığı geçici zip'leri temizle (#50)
    _clean_resume_dir(older_than=7 * 86400)
    load_target_mode()
    threading.Thread(target=_watch_switch, daemon=True).start()
    fetch_patches()
    load_favorites()
    init_active_emulator()

    port = find_free_port()
    _server_port = port

    # 1. Eel sunucusunu ayrı bir iş parçacığında (thread) başlat
    def run_server():
        try:
            eel.start(
                "index.html",
                mode=False,
                block=True,
                port=port,
                host="localhost"
            )
        except Exception as e:
            print(f"Eel server error: {e}")

    server_thread = threading.Thread(target=run_server, daemon=True)
    server_thread.start()

    # Sunucunun bağlanıp dinlemeye geçmesini bekle (en fazla 3 saniye)
    for _ in range(30):
        try:
            with socket.create_connection(('localhost', port), timeout=0.1):
                break
        except Exception:
            time.sleep(0.1)

    # 2. Modern Çerçevesiz (Frameless) WebView2 Penceresi Oluştur
    try:
        main_window = webview.create_window(
            title=f"YamaNX {PLATFORM_NAME}",
            url=f"http://localhost:{port}/index.html" + ("?mac" if IS_MAC else ""),
            frameless=not IS_MAC,       # Mac'te sistemin kendi pencere başlığı kullanılır
            width=1280,
            height=820,
            min_size=(1024, 680),
            background_color="#0E0E18",
            easy_drag=False,
            shadow=True,
            resizable=True
        )

        def on_window_shown():
            global main_hwnd
            icon_file = os.path.join(WEB_DIR, "favicon.ico")
            if not os.path.exists(icon_file):
                icon_file = os.path.join(BASE_DIR, "icon.ico")

            try:
                main_hwnd = int(main_window.native.Handle.ToInt64())
                # Görev çubuğu ve pencere ikonu için doğrudan Win32 WM_SETICON
                if os.path.exists(icon_file):
                    IMAGE_ICON = 1
                    LR_LOADFROMFILE = 0x00000010
                    LR_DEFAULTSIZE = 0x00000040
                    hIcon = ctypes.windll.user32.LoadImageW(None, icon_file, IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE)
                    if hIcon:
                        ctypes.windll.user32.SendMessageW(main_hwnd, 0x0080, 0, hIcon)
                        ctypes.windll.user32.SendMessageW(main_hwnd, 0x0080, 1, hIcon)
            except Exception:
                pass

        def on_window_closing():
            global _closing
            if _is_install_active():
                # Alt+F4 / görev çubuğundan kapatmada Windows onay penceresi (#50)
                if not _confirm_close():
                    return False
                _closing = True
                cancel_download()
            # Pencere kapanır ama program takılırsa yine de sonlansın
            threading.Thread(target=_finish_and_exit, args=(4.0,), daemon=True).start()
            return True

        main_window.events.shown += on_window_shown
        main_window.events.closing += on_window_closing
        webview.start()

    except Exception as e:
        print(f"PyWebView hatası: {e}, varsayılan Edge moduna geçiliyor...")
        try:
            eel.start(
                "index.html",
                mode="default" if IS_MAC else "edge",
                size=(1280, 820),
                cmdline_args=[] if IS_MAC else [
                    "--disable-features=Translate",
                    "--window-position=center",
                    "--app-id=YamaNX.PC"
                ]
            )
        except Exception as e2:
            print(f"Edge başlatma hatası: {e2}")

def self_test():
    """Paketin eksiksiz olduğunu denetler (--sinama). Mac sürümü GitHub'da derlenirken kullanılır"""
    results = {}

    def expired():
        print(f"HATA takıldı, bitenler: {results}", flush=True)
        os._exit(2)
    guard = threading.Timer(90, expired)
    guard.daemon = True
    guard.start()

    def check(name, work):
        try:
            results[name] = work()
        except Exception as e:
            results[name] = f"HATA {type(e).__name__}: {e}"
        print(f"{name}: {results[name]}", flush=True)

    def cable():
        import switch_cable_mac as m
        from Foundation import NSDate, NSRunLoop
        found = []

        def look():
            try:
                found.append(m.list_devices())
            except Exception as e:
                found.append(f"HATA {e}")
        threading.Thread(target=look, daemon=True).start()
        end = time.time() + 15        # Komutlar ana iş parçacığında çalışır; pencere yokken döngüyü burada çeviriyoruz
        while not found and time.time() < end:
            NSRunLoop.currentRunLoop().runUntilDate_(NSDate.dateWithTimeIntervalSinceNow_(0.1))
            time.sleep(0.01)
        browsing = m._browser is not None and bool(m._browser.isBrowsing())
        return f"arama={browsing} cihaz={found}" if browsing and found == [[]] else f"HATA arama={browsing} {found}"

    def patches():
        fetch_patches()
        return len(all_patches) if len(all_patches) > 100 else f"HATA {len(all_patches)} yama"

    check("arayuz", lambda: os.path.getsize(os.path.join(WEB_DIR, "index.html")))
    check("liste (urllib/requests)", patches)
    check("kapaklar", lambda: len(get_hd_covers_map()) or "HATA bos")
    check("klasor", lambda: SETTINGS_DIR)
    if IS_MAC:
        check("kablo", cable)
    return 1 if any("HATA" in str(v) for v in results.values()) else 0

if __name__ == "__main__":
    if "--sinama" in sys.argv:
        code = self_test()
        sys.stdout.flush()
        os._exit(code)
    main()
    _finish_and_exit()
