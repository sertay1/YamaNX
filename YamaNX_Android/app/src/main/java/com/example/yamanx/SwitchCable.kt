package com.example.yamanx

import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbEndpoint
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager
import android.os.ParcelFileDescriptor
import java.io.Closeable
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.zip.CRC32

// YamaNX kablo bağlantısı (Android tarafı). Switch tarafı: source/cable_protocol.hpp

/** Bağlantı sorunu; kablo yeniden takılınca denenebilir */
open class CableException(message: String) : IOException(message)

/** Switch'in kesin cevabı; yeniden denemek sonucu değiştirmez */
class CableRefused(message: String, val reason: Int = 0) : CableException(message)

class CableCancelled : CableException("İptal edildi")

/** Ham USB okuma/yazma. read: 0 boş paket, eksi değer hata */
interface CableBulk : Closeable {
    fun write(buf: ByteArray, offset: Int, length: Int): Boolean
    fun read(buf: ByteArray): Int
}

class SwitchCable(private val bulk: CableBulk) {
    class Reply(val code: Int, val params: IntArray)

    companion object {
        const val VID = 0x057E
        const val PID = 0x594E
        const val MAGIC = 0x31584E59
        const val OP_HELLO = 0x9E01
        const val OP_BEGIN = 0x9E02
        const val OP_BLOCK = 0x9E03
        const val OP_FINISH = 0x9E04
        const val OP_CANCEL = 0x9E05
        const val OP_STATUS = 0x9E06
        const val REASON_INSTALL = 6
        const val ST_INSTALLING = 2
        const val ST_DONE = 3
        const val RC_OK = 0x2001
        const val RC_SESSION_OPEN = 0x201E
        const val RC_BAD_CRC = 0xA101
        const val RC_BAD_ORDER = 0xA102
        const val RC_NOT_STARTED = 0xA103
        const val RC_REFUSED = 0xA104
        private const val HEADER = 12

        fun reasonText(reason: Int) = when (reason) {
            1 -> "Switch yama bilgisini kabul etmedi"
            2 -> "Switch'in SD kartında yeterli boş alan yok"
            3 -> "Switch'in SD kartına yazılamadı"
            4 -> "Switch başka bir yamayla meşgul"
            5 -> "Dosya Switch'e eksik ulaştı"
            6 -> "Yama kurulamadı. Sebebi Switch ekranında yazıyor"
            7 -> "Switch'te iptal edildi"
            else -> "Switch yamayı kabul etmedi"
        }

        /** Switch telefonu aksesuar moduna aldıysa (kablo doğrudan takılı, OTG yok) */
        fun isSwitch(a: UsbAccessory) = a.manufacturer == "SertAy" && a.model == "YamaNX"

        fun isSwitch(d: UsbDevice) = d.vendorId == VID && d.productId == PID

        /** Paket boyuna tam bölünen aktarımın bittiği belirsiz kalabilir; o boylardan kaçın */
        fun safeLength(n: Int): Int {
            var k = n
            while (k > 1 && (k % 512 == 0 || (k + HEADER) % 512 == 0)) k--
            return k
        }

        fun crc(data: ByteArray, length: Int): Int = CRC32().apply { update(data, 0, length) }.value.toInt()
    }

    // Rastgele başlar: önceki bağlantıdan kalmış bir yanıt yenisi sanılmasın
    private var transaction = kotlin.random.Random.nextInt(1, 0x3FFFFFFF)
    private var out = ByteArray(64 * 1024)
    private val input = ByteArray(16 * 1024)
    var maxBlock = 0
        private set

    fun open() {
        val r = command(0x1002, intArrayOf(1))
        if (r.code != RC_OK && r.code != RC_SESSION_OPEN) throw CableException("Oturum açılamadı (0x%04X)".format(r.code))
        val h = command(OP_HELLO, intArrayOf(1))
        if (h.code != RC_OK || h.params.size < 3 || h.params[0] != MAGIC) throw CableException("Karşıdaki cihaz YamaNX değil (0x%04X)".format(h.code))
        maxBlock = safeLength(h.params[2])
    }

    fun close() {
        try { command(0x1003, IntArray(0)) } catch (_: IOException) { }
    }

    private fun put(type: Int, op: Int, body: ByteArray?, length: Int) {
        val total = HEADER + length
        if (out.size < total) out = ByteArray(total)
        ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN).putInt(total).putShort(type.toShort()).putShort(op.toShort()).putInt(transaction)
        if (body != null) System.arraycopy(body, 0, out, HEADER, length)
        if (!bulk.write(out, 0, total)) throw CableException("Switch'e gönderilemedi, bağlantı koptu")
    }

    fun command(op: Int, params: IntArray, data: ByteArray? = null, length: Int = data?.size ?: 0): Reply {
        transaction++
        val p = ByteBuffer.allocate(params.size * 4).order(ByteOrder.LITTLE_ENDIAN)
        params.forEach { p.putInt(it) }
        put(1, op, p.array(), params.size * 4)
        if (data != null) put(2, op, data, length)
        repeat(16) {   // Önceki bağlantıdan kalmış yanıtları atla
            val n = bulk.read(input)
            if (n < 0) throw CableException("Switch yanıt vermedi")
            if (n >= HEADER) {
                val b = ByteBuffer.wrap(input, 0, n).order(ByteOrder.LITTLE_ENDIAN)
                val total = b.int
                val type = b.short.toInt()
                val code = b.short.toInt() and 0xFFFF
                val id = b.int
                if (type == 3 && id == transaction && total in HEADER..n) return Reply(code, IntArray((total - HEADER) / 4) { b.int })
            }
        }
        throw CableException("Switch'ten anlaşılmayan yanıt geldi")
    }

    fun begin(meta: String) {
        var data = meta.toByteArray(Charsets.UTF_8)
        while (safeLength(data.size) != data.size) data += '\n'.code.toByte()
        check(command(OP_BEGIN, IntArray(0), data), "Switch aktarımı kabul etmedi")
    }

    private fun check(r: Reply, what: String) {
        if (r.code == RC_REFUSED) (r.params.firstOrNull() ?: 0).let { throw CableRefused(reasonText(it), it) }
        if (r.code != RC_OK) throw CableException("%s (0x%04X)".format(what, r.code))
    }

    fun sendBlock(index: Int, data: ByteArray, length: Int, crc: Int = crc(data, length)) = command(OP_BLOCK, intArrayOf(index, crc), data, length)

    fun cancel() { command(OP_CANCEL, IntArray(0)) }

    /** read(buf, offset, max): okunan bayt, bitince 0 ya da eksi. Gönderilen bayt sayısını döndürür */
    fun send(meta: String, read: (ByteArray, Int, Int) -> Int, progress: (Long) -> Unit = {}, cancelled: () -> Boolean = { false }): Long {
        if (maxBlock == 0) open()
        begin(meta)
        val buf = ByteArray(maxBlock)
        var have = 0
        var sent = 0L
        var index = 0
        var end = false
        while (true) {
            if (cancelled()) { cancel(); throw CableCancelled() }
            while (!end && have < buf.size) {
                val n = read(buf, have, buf.size - have)
                if (n <= 0) end = true else have += n
            }
            if (have == 0) break
            val n = safeLength(have)
            var r: Reply
            var tries = 0
            do { r = sendBlock(index, buf, n) } while (r.code == RC_BAD_CRC && ++tries < 4)
            check(r, "Blok gönderilemedi")
            System.arraycopy(buf, n, buf, 0, have - n)
            have -= n
            sent += n
            index++
            progress(sent)
        }
        check(command(OP_FINISH, intArrayOf(index)), "Switch aktarımı tamamlayamadı")
        return sent
    }

    /** Yamayı gönderir ve Switch kurana kadar bekler. progress(gönderilen, toplam), installing(yüzde) */
    fun sendPatch(
        titleId: String, name: String, file: File,
        progress: (Long, Long) -> Unit = { _, _ -> }, installing: (Int) -> Unit = {}, cancelled: () -> Boolean = { false }
    ) {
        val total = file.length()
        val meta = "title_id=$titleId\nname=${name.replace(Regex("\\s+"), " ").trim()}\nsize=$total\n"
        file.inputStream().use { inp -> send(meta, { b, o, n -> inp.read(b, o, n) }, { progress(it, total) }, cancelled) }
        var asked = false
        while (true) {
            val r: Reply
            try {
                if (!asked && cancelled()) { asked = true; cancel() }   // Kurulum bitmek üzereyse yine de tamamlanabilir
                r = command(OP_STATUS, IntArray(0))
                if (r.code != RC_OK || r.params.size < 3) throw CableException("durum")
            } catch (_: IOException) {
                throw CableRefused("Yama gönderildi ama kablo bağlantısı koptu. Sonuç Switch ekranında yazıyor")
            }
            when (r.params[0]) {
                ST_DONE -> return
                ST_INSTALLING -> { installing(r.params[1]); Thread.sleep(250) }
                else -> throw if (asked) CableCancelled() else CableRefused(reasonText(r.params[2]), r.params[2])
            }
        }
    }
}

/**
 * Switch'in yönettiği bağlantı (Android aksesuar modu). OTG gerekmez.
 * Çekirdekteki sürücü okurken en az 16 KB'lık tampon ister ve okuma zaman aşımına uğramaz;
 * bu yüzden okuma ayrı iş parçacığında yapılır.
 */
class AccessoryBulk(private val input: InputStream, private val output: OutputStream, private val onClose: () -> Unit = {}) : CableBulk {
    private val packets = LinkedBlockingQueue<ByteArray>()
    @Volatile private var closed = false

    /** false: Switch bağlantıyı kapattı ya da kablo çıktı */
    @Volatile var alive = true
        private set

    companion object {
        private const val CHUNK = 16 * 1024
        private const val TIMEOUT = 15L
        private val END = ByteArray(0)

        fun open(manager: UsbManager, accessory: UsbAccessory): AccessoryBulk {
            val fd: ParcelFileDescriptor = manager.openAccessory(accessory) ?: throw CableException("Switch bağlantısı açılamadı, kabloyu çıkarıp tak")
            return AccessoryBulk(ParcelFileDescriptor.AutoCloseInputStream(fd), java.io.FileOutputStream(fd.fileDescriptor)) { fd.close() }
        }
    }

    init {
        Thread {
            val buf = ByteArray(CHUNK)
            try {
                while (!closed) {
                    val n = input.read(buf)
                    if (n < 0) break
                    if (n > 0) packets.put(buf.copyOf(n))
                }
            } catch (_: IOException) { }
            alive = false
            packets.put(END)
        }.apply { isDaemon = true; name = "YamaNX-kablo" }.start()
    }

    override fun write(buf: ByteArray, offset: Int, length: Int): Boolean = try {
        var at = 0
        while (at < length) {
            val n = minOf(CHUNK, length - at)
            output.write(buf, offset + at, n)
            at += n
        }
        output.flush()
        true
    } catch (_: IOException) { false }

    override fun read(buf: ByteArray): Int {
        val p = packets.poll(TIMEOUT, TimeUnit.SECONDS) ?: return -1
        if (p === END) { packets.put(END); return -1 }
        p.copyInto(buf)
        return p.size
    }

    override fun close() {
        closed = true
        try { onClose() } catch (_: IOException) { }
    }
}

/** Telefonun yönettiği bağlantı (OTG). Cihaz izni önceden alınmış olmalı */
class UsbBulk private constructor(
    private val connection: UsbDeviceConnection,
    private val iface: UsbInterface,
    private val epIn: UsbEndpoint,
    private val epOut: UsbEndpoint
) : CableBulk {
    var chunk = if (android.os.Build.VERSION.SDK_INT >= 28) 256 * 1024 else 16 * 1024
        private set

    companion object {
        private const val TIMEOUT = 10_000

        fun open(manager: UsbManager, device: UsbDevice): UsbBulk {
            val iface = (0 until device.interfaceCount).map { device.getInterface(it) }.firstOrNull { it.interfaceClass == UsbConstants.USB_CLASS_STILL_IMAGE }
                ?: throw CableException("Switch'te YamaNX bağlantısı bulunamadı")
            val bulks = (0 until iface.endpointCount).map { iface.getEndpoint(it) }.filter { it.type == UsbConstants.USB_ENDPOINT_XFER_BULK }
            val epIn = bulks.firstOrNull { it.direction == UsbConstants.USB_DIR_IN }
            val epOut = bulks.firstOrNull { it.direction == UsbConstants.USB_DIR_OUT }
            if (epIn == null || epOut == null) throw CableException("Switch'in USB uçları bulunamadı")
            val c = manager.openDevice(device) ?: throw CableException("USB cihazı açılamadı")
            if (!c.claimInterface(iface, true)) { c.close(); throw CableException("Başka bir uygulama Switch'i kullanıyor") }
            return UsbBulk(c, iface, epIn, epOut)
        }
    }

    override fun write(buf: ByteArray, offset: Int, length: Int): Boolean {
        var at = 0
        while (at < length) {
            val want = minOf(chunk, length - at)
            val n = connection.bulkTransfer(epOut, buf, offset + at, want, TIMEOUT)
            if (n <= 0) {
                // Bazı telefonlar büyük aktarımı daha başlamadan reddeder; yalnızca ilk denemede küçült
                if (at == 0 && want > 16 * 1024) { chunk = 16 * 1024; continue }
                return false
            }
            at += n
        }
        return true
    }

    override fun read(buf: ByteArray): Int = connection.bulkTransfer(epIn, buf, buf.size, TIMEOUT)

    override fun close() {
        connection.releaseInterface(iface)
        connection.close()
    }
}
