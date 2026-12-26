"""YamaNX hızlı indirme: dosyayı aynı anda 4 bağlantıyla parça parça indirir.

Bağlantı kopunca bekleyip sürer; program kapansa bile sonraki denemede kaldığı yerden devam eder.
Sunucu parçalı indirmeyi desteklemiyorsa tek bağlantıyla indirir.
"""
import json
import os
import shutil
import threading
import time

import requests

CONNECTIONS = 4
PIECE = 4 * 1024 * 1024
CHUNK = 8 * 1024         # Küçük tutulur ki sürünen bağlantı geç fark edilmesin
GIVE_UP = 60.0          # Bu kadar saniye hiç veri gelmezse vazgeç
SLOW_WINDOW = 8.0       # Takılan bağlantıyı bu sürede fark et
DATA, STATE = "yama.zip", "durum.json"


class DownloadError(Exception):
    pass


class DownloadCancelled(DownloadError):
    pass


class _Changed(Exception):
    """Sunucudaki dosya indirme sürerken değişti"""


class _NoRanges(Exception):
    pass


def clear(folder):
    shutil.rmtree(folder, ignore_errors=True)


def _load(folder, url):
    try:
        with open(os.path.join(folder, STATE), encoding="utf-8") as f:
            s = json.load(f)
        total, piece = int(s["total"]), int(s["piece"])
        count = (total + piece - 1) // piece
        done = {int(i) for i in s["done"]}
        if s["url"] != url or total <= 0 or piece <= 0 or not s["tag"] or not all(0 <= i < count for i in done):
            return None
        if os.path.getsize(os.path.join(folder, DATA)) != total:
            return None
        return {"url": url, "total": total, "piece": piece, "tag": s["tag"], "done": done}
    except Exception:
        return None


def resumable_bytes(folder, url):
    s = _load(folder, url)
    return min(s["total"], len(s["done"]) * s["piece"]) if s else 0


class _Job:
    def __init__(self, url, folder, progress, cancelled, connections, give_up):
        self.url, self.folder = url, folder
        self.progress, self.cancelled = progress, cancelled or (lambda: False)
        self.connections, self.give_up = connections, give_up
        self.path = os.path.join(folder, DATA)
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.error = None
        self.state = None
        self.partial = {}            # parça -> bu çalışmada yazılan bayt (yarıda kopan parça baştan inmesin)
        self.busy = set()
        self.live = connections      # Sunucu "çok istek" derse azalır
        self.last_data = time.monotonic()
        self.waiting = 0
        self.speed_marks = []
        self.speed = self.best = 0
        self.dropped = {}            # parça -> yavaşlık yüzünden kaç kez bırakıldı
        self.direct = url            # Yönlendirmenin son adresi; her parçada yeniden sorulmasın

    # ── Ortak ──────────────────────────────────────────────────────────────
    def check(self):
        if self.cancelled():
            raise DownloadCancelled("İndirme iptal edildi.")

    def piece_size(self, i):
        s = self.state
        return min(s["piece"], s["total"] - i * s["piece"])

    def received(self):
        return sum(self.piece_size(i) for i in self.state["done"]) + sum(self.partial.values())

    def report(self, done, total):
        now = time.monotonic()
        self.speed_marks.append((now, done))
        while len(self.speed_marks) > 2 and now - self.speed_marks[0][0] > 5:
            self.speed_marks.pop(0)
        t0, d0 = self.speed_marks[0]
        self.speed = max(0, (done - d0) / (now - t0)) if now - t0 > 0.5 else 0
        self.best = max(self.best, self.speed)
        if self.progress:
            self.progress(done, total, self.speed, now - self.last_data > 3)

    def save(self, handle):
        with self.lock:
            s = dict(self.state, done=sorted(self.state["done"]))
        handle.flush()
        os.fsync(handle.fileno())    # Önce veri, sonra durum: elektrik kesilse de durum veriden ileride olmasın
        tmp = os.path.join(self.folder, STATE + ".tmp")
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(s, f)
        os.replace(tmp, os.path.join(self.folder, STATE))

    # ── Sunucuyu tanıma ─────────────────────────────────────────────────────
    def probe(self):
        """(toplam boy, değişmezlik etiketi) — parçalı indirme yoksa _NoRanges"""
        started, wait = time.monotonic(), 1.0
        while True:
            self.check()
            try:
                with requests.get(self.url, headers={"Range": "bytes=0-0", "Accept-Encoding": "identity"}, stream=True, timeout=(15, 20)) as r:
                    self.check_address(r)
                    if r.status_code == 206:
                        self.direct = r.url
                        total = int(r.headers.get("Content-Range", "/0").rsplit("/", 1)[1])
                        tag = r.headers.get("ETag", "")
                        if tag.startswith("W/"):
                            tag = ""
                        tag = tag or r.headers.get("Last-Modified", "")
                        if total > 0 and tag:
                            return total, tag
                        raise _NoRanges()
                    if r.status_code == 200:
                        raise _NoRanges()
                    if r.status_code not in (408, 429) and r.status_code < 500:
                        raise DownloadError("Yama sunucuda bulunamadı (%d)" % r.status_code)
            except requests.exceptions.SSLError:
                raise DownloadError("Güvenli bağlantı kurulamadı. Bilgisayarın tarih ve saatini kontrol edin.")
            except (requests.RequestException, ValueError):
                pass
            if time.monotonic() - started > self.give_up:
                raise DownloadError("Sunucuya bağlanılamadı. İnternetinizi kontrol edip tekrar deneyin.")
            self.sleep(wait)
            wait = min(wait * 2, 10)

    def check_address(self, r):
        if self.url.startswith("https:") and not r.url.startswith("https:"):
            raise DownloadError("Sunucu güvensiz bir adrese yönlendirdi, indirme durduruldu.")

    def sleep(self, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end and not self.stop.is_set():
            self.check()
            time.sleep(0.1)

    # ── Parçalı indirme ─────────────────────────────────────────────────────
    def next_piece(self, worker):
        with self.lock:
            if worker >= self.live:
                return None
            s = self.state
            for i in range((s["total"] + s["piece"] - 1) // s["piece"]):
                if i not in s["done"] and i not in self.busy:
                    self.busy.add(i)
                    return i
        return None

    def finished(self):
        with self.lock:
            return len(self.state["done"]) * self.state["piece"] >= self.state["total"]

    def worker(self, number):
        session, wait = requests.Session(), 1.0
        try:
            with open(self.path, "r+b") as out:
                while not self.stop.is_set() and not self.finished():
                    i = self.next_piece(number)
                    if i is None:
                        self.stop.wait(0.2)
                        continue
                    try:
                        ok = self.fetch(session, out, i)
                    finally:
                        with self.lock:
                            self.busy.discard(i)
                    if ok:
                        wait = 1.0
                    else:
                        self.stop.wait(wait)
                        wait = min(wait * 2, 10)
        except OSError:
            self.fail(DownloadError("Diske yazılamadı. Disk dolu olabilir."))
        except (DownloadError, _Changed) as e:
            self.fail(e)
        except Exception as e:
            self.fail(DownloadError("Beklenmeyen indirme hatası: %s" % e))
        finally:
            session.close()

    def fail(self, e):
        with self.lock:
            self.error = self.error or e
        self.stop.set()

    def fetch(self, session, out, i):
        s = self.state
        start, size = i * s["piece"], self.piece_size(i)
        have = self.partial.get(i, 0)
        headers = {"Range": "bytes=%d-%d" % (start + have, start + size - 1), "If-Range": s["tag"], "Accept-Encoding": "identity"}
        address = self.direct
        try:
            r = session.get(address, headers=headers, stream=True, timeout=(15, 15))
        except requests.RequestException:
            self.direct = self.url
            return False
        with r:
            self.check_address(r)
            if r.status_code in (200, 412, 416):
                raise _Changed()
            if r.status_code in (429, 503):
                with self.lock:
                    self.live = max(1, self.live - 1)
                return False
            if r.status_code != 206:
                self.direct = self.url
                if address == self.url and r.status_code in (403, 404, 410):
                    raise DownloadError("Yama sunucuda bulunamadı (%d)" % r.status_code)
                return False
            if r.headers.get("Content-Range", "") != "bytes %d-%d/%d" % (start + have, start + size - 1, s["total"]):
                raise _Changed()
            chunks = r.iter_content(CHUNK)
            mark, at_mark = time.monotonic(), have
            while have < size:
                if self.stop.is_set():
                    return False
                try:
                    data = next(chunks, None)
                except requests.RequestException:
                    data = None
                if not data:
                    return False
                data = data[:size - have]
                out.seek(start + have)
                out.write(data)
                have += len(data)
                with self.lock:
                    self.partial[i] = have
                    self.last_data = time.monotonic()
                if self.last_data - mark > SLOW_WINDOW:
                    mine = (have - at_mark) / (self.last_data - mark)
                    if mine * self.live * 8 < self.best and self.dropped.get(i, 0) < 3:
                        self.dropped[i] = self.dropped.get(i, 0) + 1
                        return False         # Çok yavaşladı: bırak, kaldığı yerden yeni bağlantıyla sürsün
                    mark, at_mark = self.last_data, have
        out.flush()
        with self.lock:
            self.partial.pop(i, None)
            s["done"].add(i)
        return True

    def ranged(self, total, tag):
        s = _load(self.folder, self.url)
        if not s or s["total"] != total or s["tag"] != tag:
            clear(self.folder)
            os.makedirs(self.folder, exist_ok=True)
            s = {"url": self.url, "total": total, "piece": PIECE, "tag": tag, "done": set()}
            with open(self.path, "wb") as f:
                f.truncate(total)
        self.state = s
        self.last_data = time.monotonic()
        threads = [threading.Thread(target=self.worker, args=(n,), daemon=True) for n in range(self.connections)]
        with open(self.path, "r+b") as handle:
            for t in threads:
                t.start()
            saved = time.monotonic()
            try:
                while not self.finished() and not self.stop.is_set():
                    self.check()
                    with self.lock:
                        done = self.received()
                    self.report(done, total)
                    if time.monotonic() - self.last_data > self.give_up:
                        raise DownloadError("Bağlantı koptu. Tekrar denerseniz kaldığı yerden sürer.")
                    if time.monotonic() - saved > 3:
                        self.save(handle)
                        saved = time.monotonic()
                    time.sleep(0.1)
            finally:
                self.stop.set()
                for t in threads:
                    t.join(20)
                if any(t.is_alive() for t in threads):
                    self.error = self.error or DownloadError("İndirme durdurulamadı, tekrar deneyin.")
                else:
                    self.save(handle)
        if self.error:
            raise self.error
        self.report(total, total)

    # ── Tek bağlantı ────────────────────────────────────────────────────────
    def single(self):
        clear(self.folder)
        os.makedirs(self.folder, exist_ok=True)
        deadline = time.monotonic() + self.give_up
        while True:
            self.check()
            done = 0
            try:
                with requests.get(self.url, headers={"Accept-Encoding": "identity"}, stream=True, timeout=(15, 20)) as r:
                    if r.status_code != 200:
                        if r.status_code not in (408, 429) and r.status_code < 500:
                            raise DownloadError("Yama sunucuda bulunamadı (%d)" % r.status_code)
                        raise requests.ConnectionError()
                    total = int(r.headers.get("Content-Length", 0))
                    with open(self.path, "wb") as f:
                        for data in r.iter_content(CHUNK):
                            self.check()
                            f.write(data)
                            done += len(data)
                            self.last_data = time.monotonic()
                            deadline = self.last_data + self.give_up
                            self.report(done, total)
                if total and done != total:
                    raise requests.ConnectionError()
                return
            except requests.RequestException:
                if time.monotonic() > deadline:
                    raise DownloadError("Bağlantı koptu. Lütfen tekrar deneyin.")
                self.sleep(2)
            except OSError:
                raise DownloadError("Diske yazılamadı. Disk dolu olabilir.")

    def run(self):
        for _ in range(3):
            try:
                total, tag = self.probe()
                self.stop.clear()
                self.error = None
                self.partial.clear()
                self.busy.clear()
                self.speed_marks = []
                free = shutil.disk_usage(os.path.dirname(self.folder)).free
                # Yarım indirmenin yeri baştan ayrılmıştır, bir daha istenmez
                if not _load(self.folder, self.url) and free < total + 16 * 1024 * 1024:
                    raise DownloadError("Diskte yeterli boş alan yok! Lütfen yer açıp tekrar deneyin.")
                self.ranged(total, tag)
                return self.path
            except _NoRanges:
                self.single()
                return self.path
            except _Changed:
                clear(self.folder)
                self.direct = self.url
            except OSError:
                raise DownloadError("Diske yazılamadı. Disk dolu olabilir.")
        raise DownloadError("Dosya sunucuda değişiyor. Biraz sonra tekrar deneyin.")


def download(url, folder, progress=None, cancelled=None, connections=CONNECTIONS, give_up=GIVE_UP):
    """İndirilen dosyanın yolunu döndürür. progress(inen, toplam, bayt/sn, bağlantı bekleniyor mu)"""
    os.makedirs(os.path.dirname(os.path.abspath(folder)), exist_ok=True)
    return _Job(url, os.path.abspath(folder), progress, cancelled, connections, give_up).run()
