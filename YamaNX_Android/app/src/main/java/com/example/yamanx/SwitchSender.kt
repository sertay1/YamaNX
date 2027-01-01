package com.example.yamanx

import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.SystemClock
import java.io.File

/**
 * Yamayı kabloyla Switch'e gönderir: kabloyu bekler, izni alır, gönderir ve Switch kurana kadar izler.
 * Aksesuar bağlantısı açık tutulur; Android, kablo çıkmadan aynı bağlantının ikinci kez açılmasına izin vermeyebilir.
 */
object SwitchSender {
    private const val PERMISSION = "com.example.yamanx.USB_IZNI"
    private const val WAITING = "Switch bekleniyor. Switch'te YamaNX › Ayarlar › Kabloyla Yama Al ekranını aç ve telefonu kabloyla doğrudan bağla."
    private var accessory: AccessoryBulk? = null
    private var seenAt = 0L
    private var askedAt = 0L

    /** status(yüzde 0-100, yazı). Cihaz bulunamazsa iptal edilene kadar bekler */
    fun send(context: Context, titleId: String, name: String, file: File, cancelled: () -> Boolean, status: (Int, String) -> Unit) {
        val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager
        var failures = 0
        seenAt = 0L
        askedAt = 0L
        while (true) {
            if (cancelled()) throw CableCancelled()
            var bulk: CableBulk? = null
            try {
                bulk = connect(context, manager)
                if (bulk == null) {
                    status(0, if (seenAt != 0L) "Switch bulundu. Açılan pencerede izin ver." else WAITING)
                    Thread.sleep(300)
                    continue
                }
                val cable = SwitchCable(bulk)
                cable.open()
                transfer(cable, titleId, name, file, cancelled, status)
                return
            } catch (e: CableRefused) { throw e
            } catch (e: CableCancelled) { throw e
            } catch (e: CableException) {
                if (bulk != null && bulk === accessory) { bulk.close(); accessory = null }
                if (++failures >= 8) throw CableException("${e.message}. Kabloyu çıkarıp tak ve tekrar dene.")
                status(0, "Switch bağlantısı kuruluyor... Uzun sürerse kabloyu çıkarıp tak.")
                Thread.sleep(1500)
            } finally {
                if (bulk is UsbBulk) bulk.close()
            }
        }
    }

    fun transfer(cable: SwitchCable, titleId: String, name: String, file: File, cancelled: () -> Boolean, status: (Int, String) -> Unit) {
        val started = System.nanoTime()
        cable.sendPatch(titleId, name, file, { done, total ->
            val speed = done / 1048576.0 / maxOf(0.1, (System.nanoTime() - started) / 1e9)
            status((done * 75 / maxOf(1L, total)).toInt(), "Switch'e gönderiliyor: %.1f / %.1f MB  •  %.1f MB/sn".format(done / 1048576.0, total / 1048576.0, speed))
        }, { status(75 + it * 24 / 100, "Switch'e kuruluyor... %$it") }, cancelled)
    }

    private fun connect(context: Context, manager: UsbManager): CableBulk? {
        accessory?.let {
            if (it.alive) return it
            it.close()
            accessory = null
        }
        val acc = manager.accessoryList?.firstOrNull { SwitchCable.isSwitch(it) }
        val dev = if (acc == null) manager.deviceList.values.firstOrNull { SwitchCable.isSwitch(it) } else null
        if (acc == null && dev == null) { seenAt = 0L; return null }
        val allowed = if (acc != null) manager.hasPermission(acc) else manager.hasPermission(dev)
        if (allowed) return if (acc != null) AccessoryBulk.open(manager, acc).also { accessory = it } else UsbBulk.open(manager, dev!!)

        val now = SystemClock.elapsedRealtime()
        if (seenAt == 0L) seenAt = now
        // Android kabloyu takınca izni çoğunlukla kendisi sorar; sormadıysa biz sorarız
        if (now - seenAt > 3000 && (askedAt == 0L || now - askedAt > 30_000)) {
            askedAt = now
            val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) PendingIntent.FLAG_MUTABLE else 0
            val pi = PendingIntent.getBroadcast(context, 0, Intent(PERMISSION).setPackage(context.packageName), flags)
            if (acc != null) manager.requestPermission(acc, pi) else manager.requestPermission(dev, pi)
        }
        return null
    }
}
