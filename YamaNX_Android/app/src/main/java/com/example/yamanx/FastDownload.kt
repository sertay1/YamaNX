package com.example.yamanx

import okhttp3.OkHttpClient
import okhttp3.Protocol
import okhttp3.Request
import okhttp3.Response
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.RandomAccessFile
import java.util.concurrent.TimeUnit
import javax.net.ssl.SSLHandshakeException
import javax.net.ssl.SSLPeerUnverifiedException

open class DownloadException(message: String) : IOException(message)
class DownloadCancelled : DownloadException("İndirme iptal edildi.")

/**
 * Dosyayı aynı anda 4 bağlantıyla parça parça indirir. Bağlantı kopunca bekleyip sürer; uygulama kapansa bile
 * sonraki denemede kaldığı yerden devam eder. Sunucu parçalı indirmeyi desteklemiyorsa tek bağlantı kullanır.
 */
class FastDownload(
    private val url: String,
    private val folder: File,
    private val connections: Int = 4,
    private val giveUpMs: Long = 60_000,
    private val slowWindowMs: Long = 8_000,
    private val freeBytes: () -> Long = { Long.MAX_VALUE },
    private val cancelled: () -> Boolean = { false },
    /** inen, toplam (bilinmiyorsa 0), bayt/sn, bağlantı bekleniyor mu */
    private val progress: (Long, Long, Double, Boolean) -> Unit = { _, _, _, _ -> }
) {
    private class Changed : IOException()
    private class NoRanges : IOException()
    private class DiskException : IOException()
    private class State(val total: Long, val piece: Long, val tag: String, val done: MutableSet<Int>) {
        val count get() = ((total + piece - 1) / piece).toInt()
        fun size(i: Int) = minOf(piece, total - i * piece)
    }

    companion object {
        private const val PIECE = 4L * 1024 * 1024
        private const val DATA = "yama.zip"
        private const val STATE = "durum.txt"

        fun clear(folder: File) { folder.deleteRecursively() }

        private fun load(folder: File, url: String): State? = try {
            // Satırlar: adres, toplam, parça boyu, değişmezlik etiketi, inen parçalar, "son"
            val f = File(folder, STATE).readLines()
            val s = State(f[1].toLong(), f[2].toLong(), f[3], f[4].split(',').filter { it.isNotEmpty() }.map { it.toInt() }.toMutableSet())
            val ok = f[0] == url && f[5] == "son" && s.total > 0 && s.piece > 0 && s.tag.isNotEmpty() &&
                s.done.all { it in 0 until s.count } && File(folder, DATA).length() == s.total
            if (ok) s else null
        } catch (_: Exception) { null }

        fun resumableBytes(folder: File, url: String): Long = load(folder, url)?.let { s -> s.done.sumOf { s.size(it) } } ?: 0L
    }

    // HTTP/2 bütün istekleri tek bağlantıya toplar; ayrı bağlantı için HTTP/1.1 gerekir
    private val client = OkHttpClient.Builder()
        .protocols(listOf(Protocol.HTTP_1_1))
        .followSslRedirects(false)      // https'ten http'ye düşürülmesin
        .retryOnConnectionFailure(true)
        .connectTimeout(15, TimeUnit.SECONDS)
        .readTimeout(15, TimeUnit.SECONDS)
        .build()

    private val data = File(folder, DATA)
    private val lock = Object()
    @Volatile private var stop = false
    @Volatile private var error: IOException? = null
    @Volatile private var direct = url          // Yönlendirmenin son adresi
    @Volatile private var lastData = now()
    @Volatile private var best = 0.0
    private lateinit var state: State
    private val partial = HashMap<Int, Long>()
    private val dropped = HashMap<Int, Int>()
    private val busy = HashSet<Int>()
    private val calls = HashSet<okhttp3.Call>()
    private var live = connections
    private val marks = ArrayDeque<Pair<Long, Long>>()

    private fun now() = System.nanoTime() / 1_000_000

    private fun check() { if (cancelled()) throw DownloadCancelled() }

    private fun pause(ms: Long) {
        val end = now() + ms
        while (now() < end && !stop) { check(); Thread.sleep(50) }
    }

    private fun open(address: String, range: String?, tag: String?): Response {
        val b = Request.Builder().url(address).header("Accept-Encoding", "identity")
        if (range != null) b.header("Range", range)
        if (tag != null) b.header("If-Range", tag)
        val call = client.newCall(b.build())
        synchronized(lock) { calls.add(call) }
        try { return call.execute() } finally { synchronized(lock) { calls.remove(call) } }
    }

    private fun report(done: Long, total: Long) {
        val t = now()
        marks.addLast(t to done)
        while (marks.size > 2 && t - marks.first().first > 5000) marks.removeFirst()
        val (t0, d0) = marks.first()
        val speed = if (t - t0 > 500) maxOf(0.0, (done - d0) * 1000.0 / (t - t0)) else 0.0
        best = maxOf(best, speed)
        progress(done, total, speed, t - lastData > 3000)
    }

    fun run(): File {
        folder.parentFile?.mkdirs()
        repeat(3) {
            try {
                val (total, tag) = probe()
                stop = false; error = null; best = 0.0
                partial.clear(); dropped.clear(); busy.clear(); marks.clear()
                if (freeBytes() < total - resumableBytes(folder, url) + 16L * 1024 * 1024) throw DownloadException("Depolamada yeterli boş alan yok!")
                ranged(total, tag)
                return data
            } catch (_: NoRanges) {
                single()
                return data
            } catch (_: Changed) {
                clear(folder)
                direct = url
            } catch (_: DiskException) {
                throw DownloadException("Depolamaya yazılamadı. Yer dolmuş olabilir.")
            }
        }
        throw DownloadException("Dosya sunucuda değişiyor. Biraz sonra tekrar dene.")
    }

    private fun probe(): Pair<Long, String> {
        val started = now()
        var wait = 1000L
        while (true) {
            check()
            try {
                open(url, "bytes=0-0", null).use { r ->
                    when {
                        r.code == 206 -> {
                            direct = r.request.url.toString()
                            val total = r.header("Content-Range")?.substringAfterLast('/')?.toLongOrNull() ?: 0L
                            val tag = r.header("ETag")?.takeUnless { it.startsWith("W/") } ?: r.header("Last-Modified") ?: ""
                            if (total <= 0 || tag.isEmpty()) throw NoRanges()
                            return total to tag
                        }
                        r.code == 200 -> throw NoRanges()
                        r.code < 500 && r.code != 408 && r.code != 429 -> throw DownloadException("Yama sunucuda bulunamadı (HTTP ${r.code})")
                    }
                }
            } catch (e: NoRanges) { throw e
            } catch (e: DownloadException) { throw e
            } catch (e: SSLHandshakeException) { throw DownloadException("Güvenli bağlantı kurulamadı. Telefonun tarih ve saatini kontrol et.")
            } catch (e: SSLPeerUnverifiedException) { throw DownloadException("Güvenli bağlantı kurulamadı.")
            } catch (_: IOException) { }
            if (now() - started > giveUpMs) throw DownloadException("Sunucuya bağlanılamadı. İnternetini kontrol edip tekrar dene.")
            pause(wait)
            wait = minOf(wait * 2, 10_000)
        }
    }

    private fun save(out: RandomAccessFile) {
        val text = synchronized(lock) { listOf(url, state.total, state.piece, state.tag, state.done.sorted().joinToString(","), "son").joinToString("\n") }
        try {
            out.fd.sync()       // Önce veri, sonra durum: kapanma olursa durum veriden ileride olmasın
            val tmp = File(folder, "$STATE.tmp")
            FileOutputStream(tmp).use { it.write(text.toByteArray()); it.fd.sync() }
            tmp.renameTo(File(folder, STATE))
        } catch (_: IOException) { throw DiskException() }
    }

    private fun finished() = synchronized(lock) { state.done.size == state.count }

    private fun nextPiece(worker: Int): Int? = synchronized(lock) {
        if (worker >= live) null
        else (0 until state.count).firstOrNull { it !in state.done && it !in busy }?.also { busy.add(it) }
    }

    private fun ranged(total: Long, tag: String) {
        state = load(folder, url)?.takeIf { it.total == total && it.tag == tag } ?: run {
            clear(folder)
            folder.mkdirs()
            try { RandomAccessFile(data, "rw").use { it.setLength(total) } } catch (_: IOException) { throw DiskException() }
            State(total, PIECE, tag, mutableSetOf())
        }
        lastData = now()
        val threads = (0 until connections).map { n -> Thread { work(n) }.apply { isDaemon = true; name = "YamaNX-indirme-$n" } }
        RandomAccessFile(data, "rw").use { out ->
            threads.forEach { it.start() }
            var saved = now()
            try {
                while (!finished() && !stop) {
                    check()
                    report(synchronized(lock) { state.done.sumOf { state.size(it) } + partial.values.sum() }, total)
                    if (now() - lastData > giveUpMs) throw DownloadException("Bağlantı koptu. Tekrar denersen kaldığı yerden sürer.")
                    if (now() - saved > 3000) { save(out); saved = now() }
                    Thread.sleep(100)
                }
            } finally {
                stop = true
                synchronized(lock) { calls.toList() }.forEach { it.cancel() }
                threads.forEach { it.join(20_000) }
                if (threads.none { it.isAlive }) save(out)
            }
        }
        error?.let { throw it }
        if (!data.exists()) throw DownloadException("Depolama dolmak üzere olduğu için indirilen dosya silindi. Yer açıp tekrar dene.")
        report(total, total)
    }

    private fun work(number: Int) {
        var wait = 1000L
        try {
            RandomAccessFile(data, "rw").use { out ->
                while (!stop && !finished()) {
                    val i = nextPiece(number)
                    if (i == null) { Thread.sleep(200); continue }
                    val ok = try { fetch(out, i) } finally { synchronized(lock) { busy.remove(i) } }
                    if (ok) wait = 1000L
                    else {
                        val end = now() + wait
                        while (!stop && now() < end) Thread.sleep(50)
                        wait = minOf(wait * 2, 10_000)
                    }
                }
            }
        } catch (e: IOException) { fail(if (e is Changed || e is DownloadException) e else DiskException())
        } catch (e: Exception) { fail(DownloadException("Beklenmeyen indirme hatası: ${e.message}")) }
    }

    private fun fail(e: IOException) {
        synchronized(lock) { if (error == null) error = e }
        stop = true
    }

    /** true: parça tamam, false: biraz bekleyip kaldığı yerden yeniden dene */
    private fun fetch(out: RandomAccessFile, i: Int): Boolean {
        val start = i * state.piece
        val size = state.size(i)
        var have = synchronized(lock) { partial[i] ?: 0L }
        val address = direct
        val r = try { open(address, "bytes=${start + have}-${start + size - 1}", state.tag) } catch (_: IOException) { direct = url; return false }
        r.use {
            if (r.code == 200 || r.code == 412 || r.code == 416) throw Changed()
            if (r.code == 429 || r.code == 503) { synchronized(lock) { live = maxOf(1, live - 1) }; return false }
            if (r.code != 206) {
                direct = url
                if (address == url && r.code in listOf(403, 404, 410)) throw DownloadException("Yama sunucuda bulunamadı (HTTP ${r.code})")
                return false
            }
            if (r.header("Content-Range") != "bytes ${start + have}-${start + size - 1}/${state.total}") throw Changed()
            val body = r.body?.byteStream() ?: return false
            val buf = ByteArray(32 * 1024)
            var mark = now()
            var atMark = have
            while (have < size) {
                if (stop) return false
                val n = try { body.read(buf, 0, minOf(buf.size.toLong(), size - have).toInt()) } catch (_: IOException) { -1 }
                if (n <= 0) return false
                out.seek(start + have)
                out.write(buf, 0, n)
                have += n
                lastData = now()
                synchronized(lock) { partial[i] = have }
                if (lastData - mark > slowWindowMs) {
                    val mine = (have - atMark) * 1000.0 / (lastData - mark)
                    val drops = synchronized(lock) { dropped[i] ?: 0 }
                    if (mine * live * 8 < best && drops < 3) {   // Çok yavaşladı: bırak, yeni bağlantıyla sürsün
                        synchronized(lock) { dropped[i] = drops + 1 }
                        return false
                    }
                    mark = lastData
                    atMark = have
                }
            }
        }
        synchronized(lock) { partial.remove(i); state.done.add(i) }
        return true
    }

    private fun single() {
        clear(folder)
        folder.mkdirs()
        var deadline = now() + giveUpMs
        while (true) {
            check()
            try {
                open(url, null, null).use { r ->
                    if (r.code != 200) {
                        if (r.code < 500 && r.code != 408 && r.code != 429) throw DownloadException("Yama sunucuda bulunamadı (HTTP ${r.code})")
                        throw IOException()
                    }
                    val body = r.body ?: throw IOException()
                    val total = maxOf(0L, body.contentLength())
                    var done = 0L
                    val out = try { FileOutputStream(data) } catch (_: IOException) { throw DiskException() }
                    out.use {
                        val buf = ByteArray(64 * 1024)
                        val input = body.byteStream()
                        while (true) {
                            check()
                            val n = input.read(buf)
                            if (n < 0) break
                            try { out.write(buf, 0, n) } catch (_: IOException) { throw DiskException() }
                            done += n
                            lastData = now()
                            deadline = lastData + giveUpMs
                            report(done, total)
                        }
                    }
                    if (total > 0 && done != total) throw IOException()
                    return
                }
            } catch (e: DownloadException) { throw e
            } catch (e: DiskException) { throw e
            } catch (_: IOException) {
                if (now() > deadline) throw DownloadException("Bağlantı koptu. Lütfen tekrar dene.")
                pause(2000)
            }
        }
    }
}
