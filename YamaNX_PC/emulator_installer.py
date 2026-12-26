"""
YamaNX PC - Emulator Mod Path Resolver and Installer
Desteklenen Emülatörler: Ryujinx, Yuzu, Citron, Eden
Hedef İşletim Sistemi: Windows, macOS
"""

import os
import sys
import json
import shutil
import stat
import zipfile
import re

# ==============================================================================
# 1. EMULATOR DEFINITIONS (Yapılandırma Tek Bir Yerde)
# ==============================================================================
EMULATOR_CONFIGS = [
    {
        "id": "ryujinx",
        "name": "Ryujinx",
        "appdata_dir": r"%APPDATA%\Ryujinx",
        "mods_root_relative": r"mods\contents",
        "portable_dir_name": "portable",
        "title_id_case": "lower",
        "verified": True,
        "post_install_hint": "Ryujinx'i tamamen kapatıp yeniden başlatın. Oyuna sağ tıklayın > 'Modları Yönet' (Manage Mods) seçeneğinden 'Turkce_Yama' modunun etkin olduğunu kontrol edin."
    },
    {
        "id": "yuzu",
        "name": "Yuzu",
        "appdata_dir": r"%APPDATA%\yuzu",
        "mods_root_relative": "load",
        "portable_dir_name": "user",
        "title_id_case": "upper",
        "verified": True,
        "post_install_hint": "Yuzu'yu tamamen kapatıp yeniden başlatın (Yuzu RomFS'i önbelleğe alır). Oyuna sağ tıklayın > 'Özellikler' (Properties) > 'Eklentiler' (Add-Ons) sekmesinden 'Turkce_Yama' modunun işaretli olduğunu kontrol edin."
    },
    {
        "id": "citron",
        "name": "Citron",
        "appdata_dir": r"%APPDATA%\citron",
        "mods_root_relative": "load",
        "portable_dir_name": "user",
        "title_id_case": "upper",
        "verified": True,
        "post_install_hint": "Citron'u tamamen kapatıp yeniden başlatın. Oyuna sağ tıklayın > 'Özellikler' (Properties) > 'Eklentiler' (Add-Ons) sekmesinden 'Turkce_Yama' modunun işaretli olduğunu kontrol edin."
    },
    {
        "id": "eden",
        "name": "Eden",
        "appdata_dir": r"%APPDATA%\Eden",
        "mods_root_relative": "load",
        "portable_dir_name": "user",
        "title_id_case": "upper",
        "verified": True,
        "post_install_hint": "Eden'ı tamamen kapatıp yeniden başlatın. Oyuna sağ tıklayın > 'Özellikler' (Properties) > 'Eklentiler' (Add-Ons) sekmesinden 'Turkce_Yama' modunun işaretli olduğunu kontrol edin."
    }
]

IS_MAC = sys.platform == "darwin"
# Mac'te Ryujinx sistemin uygulama klasörünü, Yuzu ailesi ise Linux'taki gibi ~/.local/share klasörünü kullanır
MAC_DATA_DIRS = ["~/Library/Application Support/{0}", "~/.local/share/{0}"]
MAC_CONFIG_DIR = "~/.config/{0}"

DEFAULT_MOD_NAME = "Turkce_Yama"
_HEX16_RE = re.compile(r"^[0-9a-fA-F]{16}$")

def get_emulator_config(emulator_key):
    """
    Emülatör tanımını id veya isme göre bulur (büyük/küçük harf duyarsız).
    """
    if not emulator_key:
        return None
    k = str(emulator_key).strip().lower()
    for cfg in EMULATOR_CONFIGS:
        if cfg["id"].lower() == k or cfg["name"].lower() == k:
            return cfg
    return None

# ==============================================================================
# 2. AYARLAR VE ÖZEL KLASÖR PERSISTENCE (emulator_paths.json)
# ==============================================================================
def get_settings_dir():
    appdata = os.path.expanduser("~/Library/Application Support") if IS_MAC else os.environ.get("APPDATA", "")
    if not appdata:
        appdata = os.path.expanduser("~")
    path = os.path.join(appdata, "YamaNX")
    os.makedirs(path, exist_ok=True)
    return path

def get_saved_paths_file():
    return os.path.join(get_settings_dir(), "emulator_paths.json")

def load_saved_paths():
    p = get_saved_paths_file()
    if os.path.exists(p):
        try:
            with open(p, "r", encoding="utf-8") as f:
                data = json.load(f)
                return data if isinstance(data, dict) else {}
        except Exception:
            return {}
    return {}

def save_emulator_path(emulator_key, custom_path):
    cfg = get_emulator_config(emulator_key)
    if not cfg or not custom_path:
        return False
    paths = load_saved_paths()
    paths[cfg["id"]] = os.path.normpath(custom_path)
    try:
        with open(get_saved_paths_file(), "w", encoding="utf-8") as f:
            json.dump(paths, f, indent=2, ensure_ascii=False)
        return True
    except Exception:
        return False

def get_saved_active_emulator():
    paths = load_saved_paths()
    saved = paths.get("_active_emulator")
    cfg = get_emulator_config(saved)
    return cfg["name"] if cfg else None

def save_active_emulator(emulator_key):
    cfg = get_emulator_config(emulator_key)
    if not cfg:
        return False
    paths = load_saved_paths()
    paths["_active_emulator"] = cfg["name"]
    try:
        with open(get_saved_paths_file(), "w", encoding="utf-8") as f:
            json.dump(paths, f, indent=2, ensure_ascii=False)
        return True
    except Exception:
        return False

def select_folder_dialog(emulator_key=None, parent_title=None):
    """
    Tkinter filedialog kullanarak kullanıcıdan klasör seçmesini ister ve kaydeder.
    """
    if IS_MAC:
        return None      # Mac'te pencerenin kendi klasör seçicisi kullanılır
    try:
        import tkinter as tk
        from tkinter import filedialog
    except ImportError:
        return None

    cfg = get_emulator_config(emulator_key) if emulator_key else None
    emu_name = cfg["name"] if cfg else "Emülatör"

    title = parent_title or f"Lütfen {emu_name} Veri (Data/Portable) veya Mod Klasörünü Seçin"

    root = tk.Tk()
    root.withdraw()
    root.attributes("-topmost", True)
    try:
        folder = filedialog.askdirectory(title=title)
        root.destroy()
        if folder and os.path.isdir(folder):
            norm = os.path.normpath(folder)
            if cfg:
                save_emulator_path(cfg["id"], norm)
            return norm
    except Exception:
        try:
            root.destroy()
        except Exception:
            pass
    return None

SD_PREFIX = "SD:"

# ==============================================================================
# 3. DATA ROOT VE MODS ROOT ÇÖZÜMLEME
# ==============================================================================
def parse_qt_config_load_directory(data_root, key="load_directory"):
    """
    Yuzu ailesi için <data_root>/config/qt-config.ini dosyasındaki klasör ayarını (load_directory, sdmc_directory) okur.
    """
    if not data_root or not os.path.isdir(data_root):
        return None

    ini_path = os.path.join(data_root, "config", "qt-config.ini")
    if IS_MAC and not os.path.isfile(ini_path):
        ini_path = os.path.join(os.path.expanduser(MAC_CONFIG_DIR.format(os.path.basename(data_root).lower())), "qt-config.ini")
    if not os.path.isfile(ini_path):
        return None

    try:
        with open(ini_path, "r", encoding="utf-8", errors="ignore") as f:
            for line in f:
                line = line.strip()
                if line.startswith(key + "="):
                    val = line.split("=", 1)[1].strip().strip('"').strip("'")
                    if not val or val.startswith("@"):
                        continue
                    # Qt ini dosyalarında ters bölü işaretleri çift (\\) yazılabilir
                    val = val.replace("\\\\", "\\")
                    norm = os.path.normpath(val)
                    if os.path.isabs(norm) and (os.path.isdir(norm) or os.path.isdir(os.path.dirname(norm))):
                        return norm
    except Exception:
        pass
    return None

def resolve_data_root(emulator_key, exe_dir=None, prompt_if_missing=False):
    """
    Emülatörün data root klasörünü sırasıyla çözer:
    1. Kullanıcının Ayarlar'dan seçip kaydettiği özel yol (emulator_paths.json) — EN YÜKSEK ÖNCELİK
    2. Portable: <exe_dir>/<portable_dir_name>
    3. Default: %APPDATA%/<emulator_folder> (veya %LOCALAPPDATA%/<emulator_folder>)
    4. Bulunamazsa isteğe bağlı klasör seçici (prompt_if_missing)
    """
    cfg = get_emulator_config(emulator_key)
    if not cfg:
        return None

    # 1. Kullanıcının Manuel Seçtiği Klasör (En Yüksek Öncelik)
    saved = load_saved_paths().get(cfg["id"])
    if saved and os.path.isdir(saved):
        return os.path.normpath(saved)

    # 2. Portable Kontrolü
    if exe_dir and os.path.isdir(exe_dir):
        portable_path = os.path.join(exe_dir, cfg["portable_dir_name"])
        if os.path.isdir(portable_path):
            return os.path.normpath(portable_path)

    if IS_MAC:
        for pattern in MAC_DATA_DIRS:
            for folder in (cfg["name"], cfg["id"]):
                candidate = os.path.expanduser(pattern.format(folder))
                if os.path.isdir(candidate):
                    return os.path.normpath(candidate)
        return None

    # 3. Standart AppData / LocalAppData Kontrolü
    raw_appdata = cfg.get("appdata_dir", "")
    expanded_appdata = os.path.expandvars(raw_appdata)
    if expanded_appdata and os.path.isdir(expanded_appdata):
        return os.path.normpath(expanded_appdata)

    local_appdata = os.environ.get("LOCALAPPDATA", "")
    if local_appdata:
        folder_name = os.path.basename(expanded_appdata) or cfg["name"]
        local_candidate = os.path.join(local_appdata, folder_name)
        if os.path.isdir(local_candidate):
            return os.path.normpath(local_candidate)

    # 4. Kullanıcıya Sorma (Opsiyonel)
    if prompt_if_missing:
        chosen = select_folder_dialog(cfg["id"])
        if chosen and os.path.isdir(chosen):
            return chosen

    return None

def resolve_mods_root(emulator_key, exe_dir=None, prompt_if_missing=False):
    """
    Emülatörün mod kök klasörünü (mods/contents veya load) akıllıca çözer.
    Kullanıcı emülatörün ana klasörünü, portable/user klasörünü, mods klasörünü,
    load/contents klasörünü veya yanlışlıkla bir TitleID alt klasörünü seçmiş olsa bile
    doğru mod kök dizinini bulur.
    """
    cfg = get_emulator_config(emulator_key)
    if not cfg:
        return None

    data_root = resolve_data_root(cfg["id"], exe_dir=exe_dir, prompt_if_missing=prompt_if_missing)
    if not data_root:
        return None

    cur = os.path.normpath(data_root)
    base_lower = os.path.basename(cur).lower()

    # Kullanıcı yanlışlıkla Turkce_Yama veya romfs/exefs seçtiyse yukarı çık
    if base_lower in ("romfs", "exefs"):
        cur = os.path.dirname(cur)
        base_lower = os.path.basename(cur).lower()
    if base_lower == DEFAULT_MOD_NAME.lower():
        cur = os.path.dirname(cur)
        base_lower = os.path.basename(cur).lower()

    # Kullanıcı yanlışlıkla 16 haneli bir TitleID klasörü seçtiyse bir üst dizin mods_root'tur
    if _HEX16_RE.match(base_lower):
        return os.path.dirname(cur)

    low_cur = cur.lower().replace("/", "\\")

    # Kullanıcı doğrudan 'load', 'mods\contents' veya 'atmosphere\contents' seçmişse direkt kullan
    if (
        base_lower == "load"
        or low_cur.endswith(r"\mods\contents")
        or low_cur.endswith(r"\atmosphere\contents")
        or base_lower == "contents"
    ):
        return cur

    # Kullanıcı 'mods' klasörünü seçmişse (örn. Ryujinx\mods), içine 'contents' ekle
    if base_lower == "mods":
        return os.path.normpath(os.path.join(cur, "contents"))

    # Kullanıcı emülatörün EXE dizinini seçtiyse ve içinde 'portable' veya 'user' varsa oraya gir
    portable_sub = os.path.join(cur, cfg["portable_dir_name"])
    if os.path.isdir(portable_sub):
        cur = os.path.normpath(portable_sub)

    # Kullanıcının seçtiği klasörde halihazırda mods\contents varsa
    if cfg["id"] == "ryujinx":
        existing_mc = os.path.join(cur, "mods", "contents")
        if os.path.isdir(existing_mc):
            return os.path.normpath(existing_mc)

    # Yuzu ailesi için qt-config.ini içindeki özel load_directory kontrolü
    if cfg["id"] in ("yuzu", "citron", "eden"):
        custom_load = parse_qt_config_load_directory(cur)
        if custom_load:
            return custom_load

    return os.path.normpath(os.path.join(cur, *cfg["mods_root_relative"].split("\\")))

def resolve_sd_root(emulator_key, exe_dir=None):
    """Emülatörün sanal SD kart klasörü (Ryujinx: sdcard, Yuzu ailesi: sdmc)."""
    cfg = get_emulator_config(emulator_key)
    mods_root = resolve_mods_root(emulator_key, exe_dir=exe_dir)
    if not cfg or not mods_root:
        return None
    low = mods_root.lower().replace("/", "\\")
    if low.endswith(r"\atmosphere\contents"):
        return os.path.dirname(os.path.dirname(mods_root))
    if cfg["id"] == "ryujinx":
        return os.path.join(os.path.dirname(os.path.dirname(mods_root)), "sdcard")
    if os.path.basename(low) == "load":
        base = os.path.dirname(mods_root)
    else:
        base = resolve_data_root(cfg["id"], exe_dir=exe_dir)
        sub = os.path.join(base, cfg["portable_dir_name"])
        if os.path.isdir(sub):
            base = sub
    return parse_qt_config_load_directory(base, "sdmc_directory") or os.path.join(base, "sdmc")

def format_title_id(title_id, emulator_key):
    """
    Title ID'yi temizler ve emülatörün beklediği harf boyutuna çevirir.
    Ryujinx: küçük harf (lower)
    Yuzu / Citron / Eden: büyük harf (upper)
    """
    clean_tid = "".join(c for c in str(title_id) if c.isalnum())
    cfg = get_emulator_config(emulator_key)
    if cfg and cfg.get("title_id_case") == "lower":
        return clean_tid.lower()
    return clean_tid.upper()

def build_target_path(emulator_key, title_id, mod_name=DEFAULT_MOD_NAME, exe_dir=None, prompt_if_missing=False):
    """
    Hedef mod klasör yolunu oluşturur:
    <mods_root>/<TitleID>/<ModName>/
    """
    mods_root = resolve_mods_root(emulator_key, exe_dir=exe_dir, prompt_if_missing=prompt_if_missing)
    if not mods_root:
        return None
    tid_formatted = format_title_id(title_id, emulator_key)
    return os.path.normpath(os.path.join(mods_root, tid_formatted, mod_name))

# ==============================================================================
# 4. YÜKLÜ EMÜLATÖRLERİ TESPİT ETME VE KURULUM KONTROLÜ
# ==============================================================================
def detect_installed_emulators():
    """
    Tanımlı 4 emülatörü kontrol eder ve sistemde bulunanları listeler.
    """
    results = []
    for cfg in EMULATOR_CONFIGS:
        droot = resolve_data_root(cfg["id"])
        mroot = resolve_mods_root(cfg["id"]) if droot else None
        results.append({
            "id": cfg["id"],
            "name": cfg["name"],
            "installed": droot is not None,
            "data_root": droot,
            "mods_root": mroot,
            "verified": cfg["verified"]
        })
    return results

def check_patch_installed(emulator_key, title_id, mod_name=DEFAULT_MOD_NAME, exe_dir=None):
    """
    Belirtilen oyun yamasının kurulu olup olmadığını denetler.
    Turkce_Yama klasöründe en az bir romfs veya exefs dosyası bulunmalıdır.
    """
    target_path = build_target_path(emulator_key, title_id, mod_name=mod_name, exe_dir=exe_dir)
    if not target_path or not os.path.isdir(target_path):
        # Eski YamaNX manifest dosyası uyumluluk kontrolü
        mods_root = resolve_mods_root(emulator_key, exe_dir=exe_dir)
        if mods_root:
            tid_formatted = format_title_id(title_id, emulator_key)
            legacy_manifest = os.path.join(mods_root, tid_formatted, "YamaNX_manifest.txt")
            if os.path.isfile(legacy_manifest):
                return True
        return False

    for sub in ("romfs", "exefs"):
        sub_dir = os.path.join(target_path, sub)
        if os.path.isdir(sub_dir):
            for _, _, files in os.walk(sub_dir):
                if files:
                    return True

    return False

# ==============================================================================
# 5. TEMİZLEME VE DOSYA BULMA YARDIMCILARI
# ==============================================================================
def remove_readonly(func, path, exc_info):
    """
    Salt okunur dosyalarda shutil.rmtree'nin PermissionError vermesini önler.
    """
    try:
        os.chmod(path, stat.S_IWRITE)
        func(path)
    except Exception:
        pass

def clean_reinstall(target_dir):
    """
    Mevcut Turkce_Yama klasörünü tamamen silerek temiz kurulum sağlar.
    """
    if os.path.exists(target_dir):
        shutil.rmtree(target_dir, onerror=remove_readonly)

def _norm_path(p):
    p = p.replace("\\", "/")
    while p.startswith("/"):
        p = p[1:]
    while p.startswith("./"):
        p = p[2:]
    return p

def _is_safe_rel_path(rel_path):
    """Zip Slip koruması: '..', kök yolu veya sürücü harfi içeren yolları reddeder (#3)."""
    if not rel_path or rel_path.startswith(("/", "\\")) or ":" in rel_path or "\x00" in rel_path:
        return False
    parts = rel_path.replace("\\", "/").split("/")
    return all(p not in ("..", ".") for p in parts if p)

def _extract_rel_dest(parts, parts_lower):
    if any(p in ("..", ".") or ":" in p or "\x00" in p for p in parts):
        return None
    idx_romfs = parts_lower.index("romfs") if "romfs" in parts_lower else -1
    idx_exefs_patches = parts_lower.index("exefs_patches") if "exefs_patches" in parts_lower else -1
    idx_exefs = parts_lower.index("exefs") if "exefs" in parts_lower else -1

    # exefs_patches içindeki .ips / .pchtxt dosyaları emülatörlerde doğrudan exefs/<dosya_adı> altına kurulmalıdır
    if idx_exefs_patches != -1 and (idx_romfs == -1 or idx_exefs_patches < idx_romfs):
        if len(parts) > idx_exefs_patches + 1:
            filename = parts[-1]
            if filename and not filename.startswith("."):
                return f"exefs/{filename}"

    if idx_romfs != -1 and (idx_exefs == -1 or idx_romfs < idx_exefs):
        if len(parts) > idx_romfs + 1:
            return "/".join(["romfs"] + parts[idx_romfs + 1:])
    elif idx_exefs != -1:
        if len(parts) > idx_exefs + 1:
            filename = parts[-1]
            if filename.lower().endswith((".ips", ".ips32", ".pchtxt")):
                return f"exefs/{filename}"
            return "/".join(["exefs"] + parts[idx_exefs + 1:])
    return None

# Bazı yamalar (exefs/subsdk eklentisi olanlar) dosyalarını SD karttaki
# atmosphere/contents/<TitleID>/<klasör> yolundan okur. Bunların hedefi "SD:<TitleID>/<klasör>" diye taşınır.
def _extract_sd_entry(parts, parts_lower):
    """Dönen: (hedef, klasör içindeki yol) veya None"""
    if any(p in ("..", ".") or ":" in p or "\x00" in p for p in parts):
        return None
    if any(p in ("romfs", "exefs", "exefs_patches") for p in parts_lower):
        return None
    for i, seg in enumerate(parts_lower[:-2]):
        if _HEX16_RE.match(seg):
            return f"{SD_PREFIX}{parts[i]}/{parts[i + 1]}", "/".join(parts[i + 2:])
    return None

def _target_key(entry_tid, primary_tid):
    tid = entry_tid or primary_tid
    return tid if tid.startswith(SD_PREFIX) else tid.upper()

def _build_target(emulator_key, key, mod_name, exe_dir=None):
    if not key.startswith(SD_PREFIX):
        return build_target_path(emulator_key, key, mod_name=mod_name, exe_dir=exe_dir)
    sd_root = resolve_sd_root(emulator_key, exe_dir=exe_dir)
    if not sd_root:
        return None
    return os.path.normpath(os.path.join(sd_root, "atmosphere", "contents", *key[len(SD_PREFIX):].split("/")))

def _extract_entry_title_id(parts_lower):
    # Son parça dosya adıdır; sadece klasör adlarında romfs/exefs öncesindeki ilk 16 haneli hex Title ID'yi bul
    for seg in parts_lower[:-1]:
        if seg in ("romfs", "exefs", "exefs_patches"):
            break
        if _HEX16_RE.match(seg):
            return seg.upper()
    return None

def _get_linked_tids_file():
    return os.path.join(get_settings_dir(), "installed_links.json")

def _load_linked_tids():
    p = _get_linked_tids_file()
    if os.path.exists(p):
        try:
            with open(p, "r", encoding="utf-8") as f:
                data = json.load(f)
                return data if isinstance(data, dict) else {}
        except Exception:
            return {}
    return {}

def _save_linked_tids(emu_id, primary_tid, extra_tids):
    data = _load_linked_tids()
    key = f"{emu_id.lower()}:{str(primary_tid).upper()}"
    if extra_tids:
        data[key] = sorted(set(t if t.startswith(SD_PREFIX) else t.upper() for t in extra_tids))
    else:
        data.pop(key, None)
    try:
        with open(_get_linked_tids_file(), "w", encoding="utf-8") as f:
            json.dump(data, f, indent=2, ensure_ascii=False)
    except Exception:
        pass

def _pop_linked_tids(emu_id, primary_tid):
    data = _load_linked_tids()
    key = f"{emu_id.lower()}:{str(primary_tid).upper()}"
    extras = data.pop(key, [])
    try:
        with open(_get_linked_tids_file(), "w", encoding="utf-8") as f:
            json.dump(data, f, indent=2, ensure_ascii=False)
    except Exception:
        pass
    return extras if isinstance(extras, list) else []

def discover_patch_files(patch_source, title_id=None):
    """
    Bir ZIP arşivi veya klasör içerisindeki 'romfs', 'exefs' ve 'exefs_patches' dosyalarını
    çoklu Title ID (Ana Oyun + DLC) desteğiyle tespit eder.
    Dönen liste elemanları:
      (source_ref, target_title_id, relative_dest_path, file_size)
    """
    primary_tid = str(title_id).upper().strip() if title_id else None
    raw_items = []
    sd_items = []
    discovered_tids = set()

    # ZIP ARŞİVİ
    if os.path.isfile(patch_source) and zipfile.is_zipfile(patch_source):
        with zipfile.ZipFile(patch_source, "r") as zf:
            for info in zf.infolist():
                if info.is_dir() or info.filename.endswith("/"):
                    continue

                norm = _norm_path(info.filename)
                parts = [p for p in norm.split("/") if p]
                parts_lower = [p.lower() for p in parts]

                if "__macosx" in parts_lower or parts_lower[-1] == ".ds_store":
                    continue

                rel_dest = _extract_rel_dest(parts, parts_lower)
                if not rel_dest:
                    sd = _extract_sd_entry(parts, parts_lower)
                    if sd:
                        sd_items.append((info, sd[0], sd[1], info.file_size))
                    continue

                entry_tid = _extract_entry_title_id(parts_lower)
                if entry_tid:
                    discovered_tids.add(entry_tid)

                raw_items.append((info, entry_tid, rel_dest, info.file_size))

    # KLASÖR
    elif os.path.isdir(patch_source):
        for root, dirs, files in os.walk(patch_source):
            for file_name in files:
                full_path = os.path.join(root, file_name)
                rel_from_source = _norm_path(os.path.relpath(full_path, patch_source))
                parts = [p for p in rel_from_source.split("/") if p]
                parts_lower = [p.lower() for p in parts]

                if "__macosx" in parts_lower or parts_lower[-1] == ".ds_store":
                    continue

                rel_dest = _extract_rel_dest(parts, parts_lower)
                if not rel_dest:
                    sd = _extract_sd_entry(parts, parts_lower)
                    if sd:
                        sd_items.append((full_path, sd[0], sd[1], os.path.getsize(full_path)))
                    continue

                size = os.path.getsize(full_path)
                entry_tid = _extract_entry_title_id(parts_lower)
                if entry_tid:
                    discovered_tids.add(entry_tid)

                raw_items.append((full_path, entry_tid, rel_dest, size))

    if not raw_items:
        return []

    # Eğer arşivde yalnızca 1 adet farklı bölge/update Title ID varsa, ana oyunun Title ID'sine yönlendir.
    # Birden fazla Title ID varsa (Ana Oyun + DLC'ler), her biri kendi Title ID klasörüne kurulsun!
    single_remap = (len(discovered_tids) == 1 and primary_tid and primary_tid not in discovered_tids)

    resolved = []
    for src_ref, entry_tid, rel_dest, size in raw_items:
        if single_remap or not entry_tid:
            target_tid = primary_tid or entry_tid
        else:
            target_tid = entry_tid
        resolved.append((src_ref, target_tid, rel_dest, size))

    # SD kart dosyaları yalnızca onları okuyacak eklenti (exefs/subsdk) varsa kurulur
    loader_tids = {t for _, t, rel, _ in raw_items if t and rel.lower().startswith("exefs/subsdk")}
    resolved.extend(i for i in sd_items if i[1][len(SD_PREFIX):].split("/")[0].upper() in loader_tids)

    return resolved

# ==============================================================================
# 6. YAMA KURULUMU (INSTALL PATCH)
# ==============================================================================
def install_patch(
    patch_source,
    emulator_key,
    title_id,
    mod_name=DEFAULT_MOD_NAME,
    exe_dir=None,
    prompt_if_missing=False,
    progress_callback=None,
    cancel_check=None
):
    """
    Yamayı hedef emülatörün ilgili klasörüne (çoklu Title ID / Ana Oyun + DLC desteğiyle) kurar.
    Hem (patch_source, emulator_key, title_id) hem de eski (emulator_key, title_id, patch_source)
    çağrı sıralamasını otomatik algılar ve destekler.
    """
    # Otomatik parametre sırası koruması:
    if get_emulator_config(patch_source) is not None and get_emulator_config(emulator_key) is None:
        actual_emulator_key = patch_source
        actual_title_id = emulator_key
        actual_patch_source = title_id
        patch_source = actual_patch_source
        emulator_key = actual_emulator_key
        title_id = actual_title_id

    cfg = get_emulator_config(emulator_key)
    if not cfg:
        return {
            "success": False,
            "error": f"Bilinmeyen emülatör seçimi: {emulator_key}",
            "post_install_hint": ""
        }

    primary_tid_upper = str(title_id).upper().strip()
    primary_target_dir = build_target_path(cfg["id"], primary_tid_upper, mod_name=mod_name, exe_dir=exe_dir, prompt_if_missing=prompt_if_missing)
    if not primary_target_dir:
        return {
            "success": False,
            "error": f"{cfg['name']} veri klasörü veya mod yolu tespit edilemedi. Lütfen Ayarlar sekmesinden klasörü seçin.",
            "post_install_hint": ""
        }

    # 1. Dosyaları tespit et (tüm Title ID'ler dahil)
    try:
        discovered_files = discover_patch_files(patch_source, title_id=primary_tid_upper)
    except Exception as e:
        return {
            "success": False,
            "error": f"Yama paketi okunamadı: {e}",
            "post_install_hint": ""
        }

    if not discovered_files:
        return {
            "success": False,
            "error": "HATA: Yama paketinde 'romfs' veya 'exefs' klasörü bulunamadı!",
            "post_install_hint": ""
        }

    # Kurulacak tüm hedef klasörleri hazırla
    target_dirs_map = {}
    for _, entry_tid, _, _ in discovered_files:
        tid_key = _target_key(entry_tid, primary_tid_upper)
        if tid_key not in target_dirs_map:
            tdir = _build_target(cfg["id"], tid_key, mod_name, exe_dir=exe_dir)
            if tdir:
                target_dirs_map[tid_key] = tdir

    # Gerçek açılmış boyuta göre alan kontrolü (indirilen ZIP zaten diskte)
    need = sum(size for _, _, _, size in discovered_files) + 16 * 1024 * 1024
    try:
        probe = primary_target_dir
        while not os.path.isdir(probe) and os.path.dirname(probe) != probe:
            probe = os.path.dirname(probe)
        free = shutil.disk_usage(probe).free
    except OSError:
        free = need
    if free < need:
        return {
            "success": False,
            "error": f"Diskte yeterli boş alan yok! ({free // (1024 * 1024)} MB boş, yaklaşık {need // (1024 * 1024) + 1} MB gerekli)",
            "post_install_hint": ""
        }

    # 2. Atomik geçici klasöre kurulum (yarım kalırsa eski yama zarar görmez! #16)
    stage_dirs_map = {}
    for tid_key, td in target_dirs_map.items():
        stage_dirs_map[tid_key] = td + ".__yamanx_tmp__"

    def _cleanup_stages():
        for sd in stage_dirs_map.values():
            try:
                clean_reinstall(sd)
            except Exception:
                pass

    try:
        for sd in stage_dirs_map.values():
            clean_reinstall(sd)
            os.makedirs(sd, exist_ok=True)
    except Exception as e:
        _cleanup_stages()
        return {
            "success": False,
            "error": f"Geçici kurulum klasörü oluşturulamadı: {e}",
            "post_install_hint": ""
        }

    total_files = len(discovered_files)
    copied_count = 0
    is_zip = os.path.isfile(patch_source) and zipfile.is_zipfile(patch_source)

    try:
        if is_zip:
            with zipfile.ZipFile(patch_source, "r") as zf:
                for idx, (info_obj, entry_tid, rel_dest, _) in enumerate(discovered_files):
                    if cancel_check and cancel_check():
                        _cleanup_stages()
                        return {"success": False, "error": "Kurulum kullanıcı tarafından iptal edildi.", "post_install_hint": ""}

                    if not _is_safe_rel_path(rel_dest):
                        _cleanup_stages()
                        return {"success": False, "error": "Güvenlik hatası: Arşivde geçersiz dosya yolu tespit edildi.", "post_install_hint": ""}

                    sd = stage_dirs_map[_target_key(entry_tid, primary_tid_upper)]
                    sd_real = os.path.realpath(sd)
                    dest_file_path = os.path.realpath(os.path.join(sd_real, rel_dest))
                    if os.path.commonpath([sd_real, dest_file_path]) != sd_real:
                        _cleanup_stages()
                        return {"success": False, "error": "Güvenlik hatası: Hedef klasör dışına yazma engellendi.", "post_install_hint": ""}

                    os.makedirs(os.path.dirname(dest_file_path), exist_ok=True)
                    with zf.open(info_obj) as src_f, open(dest_file_path, "wb") as dst_f:
                        shutil.copyfileobj(src_f, dst_f, length=1024 * 1024)

                    copied_count += 1
                    if progress_callback:
                        progress_callback(copied_count, total_files, rel_dest)
        else:
            for idx, (src_full_path, entry_tid, rel_dest, _) in enumerate(discovered_files):
                if cancel_check and cancel_check():
                    _cleanup_stages()
                    return {"success": False, "error": "Kurulum kullanıcı tarafından iptal edildi.", "post_install_hint": ""}

                if not _is_safe_rel_path(rel_dest):
                    _cleanup_stages()
                    return {"success": False, "error": "Güvenlik hatası: Geçersiz dosya yolu tespit edildi.", "post_install_hint": ""}

                sd = stage_dirs_map[_target_key(entry_tid, primary_tid_upper)]
                sd_real = os.path.realpath(sd)
                dest_file_path = os.path.realpath(os.path.join(sd_real, rel_dest))
                if os.path.commonpath([sd_real, dest_file_path]) != sd_real:
                    _cleanup_stages()
                    return {"success": False, "error": "Güvenlik hatası: Hedef klasör dışına yazma engellendi.", "post_install_hint": ""}

                os.makedirs(os.path.dirname(dest_file_path), exist_ok=True)
                shutil.copy2(src_full_path, dest_file_path)

                copied_count += 1
                if progress_callback:
                    progress_callback(copied_count, total_files, rel_dest)

    except PermissionError as pe:
        _cleanup_stages()
        return {
            "success": False,
            "error": f"HATA: Erişim reddedildi! Emülatörün açık olmadığından emin olun. ({pe})",
            "post_install_hint": ""
        }
    except Exception as e:
        _cleanup_stages()
        return {
            "success": False,
            "error": f"Dosyalar kopyalanırken hata oluştu: {e}",
            "post_install_hint": ""
        }

    # 3. Geçici klasörde Doğrulama (Verification)
    verified_files = 0
    has_romfs = False
    has_exefs = False

    for sd in stage_dirs_map.values():
        for root, dirs, files in os.walk(sd):
            rel_root = _norm_path(os.path.relpath(root, sd)).lower()
            if rel_root.startswith("romfs") and files:
                has_romfs = True
            if rel_root.startswith("exefs") and files:
                has_exefs = True
            verified_files += len(files)

    if not (has_romfs or has_exefs) or verified_files == 0:
        _cleanup_stages()
        return {
            "success": False,
            "error": "HATA: Doğrulama başarısız! Hedefte 'romfs' veya 'exefs' dosyaları oluşturulamadı.",
            "post_install_hint": ""
        }

    # 4. Atomik Yer Değiştirme (Eski yamayı yedekle -> yeniyi taşı -> eskiyi sil)
    swapped = []
    try:
        for tid_key, td in target_dirs_map.items():
            sd = stage_dirs_map[tid_key]
            backup = td + ".__yamanx_old__"
            clean_reinstall(backup)
            had_old = os.path.exists(td)
            if had_old:
                os.replace(td, backup)
            os.replace(sd, td)
            swapped.append((td, backup, had_old))
        for _, backup, had_old in swapped:
            if had_old and os.path.exists(backup):
                clean_reinstall(backup)
    except Exception as e:
        # Geri al: önceki çalışan yamayı kurtar
        for td, backup, had_old in reversed(swapped):
            try:
                clean_reinstall(td)
                if had_old and os.path.exists(backup):
                    os.replace(backup, td)
            except Exception:
                pass
        _cleanup_stages()
        return {
            "success": False,
            "error": f"HATA: Eski yama ile yer değiştirilemedi (emülatör açık olabilir): {e}",
            "post_install_hint": ""
        }

    # Bağlı ek DLC Title ID'lerini kaldırma sırasında temizlemek üzere kaydet
    extra_tids = [t for t in target_dirs_map.keys() if t != primary_tid_upper]
    _save_linked_tids(cfg["id"], primary_tid_upper, extra_tids)

    # Başarılı kurulum
    return {
        "success": True,
        "target_dir": primary_target_dir,
        "installed_title_ids": sorted(k for k in target_dirs_map if not k.startswith(SD_PREFIX)),
        "files_copied": verified_files,
        "message": f"Yama başarıyla kuruldu! ({verified_files} dosya)",
        "post_install_hint": cfg["post_install_hint"],
        "error": None
    }

# ==============================================================================
# 7. YAMA KALDIRMA (UNINSTALL PATCH)
# ==============================================================================
def uninstall_patch(emulator_key, title_id, mod_name=DEFAULT_MOD_NAME, exe_dir=None):
    """
    Ana oyunun ve varsa bağlı DLC Title ID'lerinin <TitleID>/Turkce_Yama klasörünü siler.
    Başka hiçbir mod dosyasına veya ana klasöre zarar vermez.
    Eğer <TitleID> klasörü tamamen boş kalırsa temizler.
    """
    cfg = get_emulator_config(emulator_key)
    if not cfg:
        return {"success": False, "error": f"Bilinmeyen emülatör: {emulator_key}"}

    mods_root = resolve_mods_root(cfg["id"], exe_dir=exe_dir)
    if not mods_root:
        return {"success": False, "error": f"{cfg['name']} mod yolu bulunamadı."}

    primary_tid_upper = str(title_id).upper().strip()
    extra_tids = _pop_linked_tids(cfg["id"], primary_tid_upper)
    all_tids = [primary_tid_upper] + [t for t in extra_tids if t != primary_tid_upper]

    removed = False

    try:
        for tid in all_tids:
            if tid.startswith(SD_PREFIX):
                sd_dir = _build_target(cfg["id"], tid, mod_name, exe_dir=exe_dir)
                if sd_dir and os.path.exists(sd_dir):
                    clean_reinstall(sd_dir)
                    removed = True
                    try:
                        os.rmdir(os.path.dirname(sd_dir))  # Yalnızca boşsa silinir
                    except OSError:
                        pass
                continue
            target_dir = build_target_path(cfg["id"], tid, mod_name=mod_name, exe_dir=exe_dir)
            tid_formatted = format_title_id(tid, cfg["id"])
            title_dir = os.path.join(mods_root, tid_formatted)

            if target_dir and os.path.exists(target_dir):
                shutil.rmtree(target_dir, onerror=remove_readonly)
                if os.path.exists(target_dir):
                    return {
                        "success": False,
                        "error": "Yama klasörü tamamen silinemedi! Emülatörün kapalı olduğundan emin olup tekrar deneyin."
                    }
                removed = True

            if title_dir and os.path.isdir(title_dir):
                legacy_manifest = os.path.join(title_dir, "YamaNX_manifest.txt")
                if os.path.isfile(legacy_manifest):
                    still_locked = False
                    try:
                        with open(legacy_manifest, "r", encoding="utf-8") as f:
                            for l in f:
                                fpath = l.strip()
                                if fpath and os.path.isfile(fpath):
                                    try:
                                        os.chmod(fpath, stat.S_IWRITE)
                                        os.remove(fpath)
                                    except Exception:
                                        still_locked = True
                        if still_locked:
                            return {
                                "success": False,
                                "error": "Bazı yama dosyaları kilitli olduğu için silinemedi! Emülatörü kapatıp tekrar deneyin."
                            }
                        os.remove(legacy_manifest)
                        removed = True
                    except Exception as e:
                        return {"success": False, "error": f"Manifest temizlenemedi: {e}"}

                try:
                    if os.path.isdir(title_dir) and not os.listdir(title_dir):
                        os.rmdir(title_dir)
                except Exception:
                    pass

        if not removed:
            return {"success": True, "message": "Yama zaten kurulu değil."}

        return {"success": True, "message": "Yama başarıyla kaldırıldı."}

    except Exception as e:
        return {"success": False, "error": f"Kaldırma sırasında hata oluştu: {e}"}
