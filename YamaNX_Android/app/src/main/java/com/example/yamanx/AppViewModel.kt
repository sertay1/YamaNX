package com.example.yamanx

import android.app.Application
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.StatFs
import android.provider.Settings
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import androidx.documentfile.provider.DocumentFile
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import coil.ImageLoader
import coil.disk.DiskCache
import coil.memory.MemoryCache
import com.example.yamanx.data.Patch
import com.example.yamanx.data.PatchReview
import com.example.yamanx.data.UpdateNote
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import net.lingala.zip4j.ZipFile
import okhttp3.OkHttpClient
import okhttp3.Request
import org.json.JSONObject
import java.io.File
import java.security.MessageDigest
import java.text.Collator
import java.text.Normalizer
import java.util.Locale
import java.util.concurrent.TimeUnit

/** Yamanın kurulacağı yer */
enum class InstallTarget { EMULATOR, SWITCH }

enum class SortMode(val label: String, val shortLabel: String) {
    NAME_ASC("İsim (A - Z)", "A - Z"),
    NAME_DESC("İsim (Z - A)", "Z - A"),
    NEWEST("Yeniden Eskiye", "Yeniden Eskiye"),
    OLDEST("Eskiden Yeniye", "Eskiden Yeniye"),
    SIZE_DESC("Boyut (Büyükten Küçüğe)", "Boyut (Büyük)"),
    SIZE_ASC("Boyut (Küçükten Büyüğe)", "Boyut (Küçük)"),
    RATING_DESC("Puan (Yüksekten Düşüğe)", "Puan")
}

class AppViewModel(application: Application) : AndroidViewModel(application) {

    val currentAppVersion = "2.6.0"

    val allPatches = mutableStateListOf<Patch>()
    val isLoading = mutableStateOf(true)
    val errorMessage = mutableStateOf<String?>(null)

    val gameFolderUri = mutableStateOf<Uri?>(null)

    // The root directory for all patches
    val yamaNxDir: File
        get() = File(Environment.getExternalStorageDirectory(), "YamaNX")

    val downloadProgress = mutableStateOf(0f)
    val isDownloading = mutableStateOf(false)
    val downloadStatus = mutableStateOf("")
    val downloadFinished = mutableStateOf(false)
    val downloadPatchName = mutableStateOf("")

    // Favorites & Sort Mode
    val favorites = mutableStateListOf<String>()
    val currentSortMode = mutableStateOf(SortMode.NAME_ASC)
    val installTarget = mutableStateOf(InstallTarget.EMULATOR)

    /** Güncelleme notları (notlar.json): Title ID -> notlar, en yenisi başta */
    val updateNotes = mutableStateOf<Map<String, List<UpdateNote>>>(emptyMap())

    // GitHub Updater States
    val isUpdateAvailable = mutableStateOf(false)
    val showUpdatePromptDialog = mutableStateOf(false)
    val updateTagName = mutableStateOf("")
    val updateReleaseNotes = mutableStateOf("")
    val updateDownloadUrl = mutableStateOf("")
    val isCheckingUpdate = mutableStateOf(false)
    val isDownloadingUpdate = mutableStateOf(false)
    val updateDownloadProgress = mutableStateOf(0f)
    val updateStatusText = mutableStateOf("")
    val updateToastMessage = mutableStateOf<String?>(null)

    val scrollToTopEvents = kotlinx.coroutines.flow.MutableSharedFlow<String>(extraBufferCapacity = 1)

    fun requestScrollToTop(route: String) {
        scrollToTopEvents.tryEmit(route)
    }

    private val prefs = application.getSharedPreferences("yamanx_prefs", Context.MODE_PRIVATE)
    private val client = OkHttpClient.Builder()
        .connectTimeout(30, TimeUnit.SECONDS)
        .readTimeout(120, TimeUnit.SECONDS)
        .build()

    // Shared Coil ImageLoader with disk cache (hidden from gallery)
    val imageLoader: ImageLoader by lazy {
        ImageLoader.Builder(application)
            .memoryCache {
                MemoryCache.Builder(application)
                    .maxSizePercent(0.20)
                    .build()
            }
            .diskCache {
                DiskCache.Builder()
                    .directory(File(application.cacheDir, "coil_covers"))
                    .maxSizeBytes(150L * 1024 * 1024)
                    .build()
            }
            .respectCacheHeaders(false)
            .build()
    }

    // Direct File API path
    val edenLoadDir: File
        get() = File(
            Environment.getExternalStorageDirectory(),
            "Android/data/dev.eden.eden_emulator/files/load"
        )

    init {
        loadFavorites()
        loadSortMode()
        if (prefs.getString("install_target", null) == InstallTarget.SWITCH.name) installTarget.value = InstallTarget.SWITCH
        prefs.getString("game_folder_uri", null)?.let {
            gameFolderUri.value = Uri.parse(it)
        }
        checkLoadFolderAccess()
        fetchPatches()
        fetchCommunityData()
        checkForUpdates(isManual = false)
    }

    private val firebaseDbUrl = "https://yamanx-sertay-default-rtdb.europe-west1.firebasedatabase.app"
    private val ratingsCache = java.util.concurrent.ConcurrentHashMap<String, Map<String, Int>>()
    private val profilesCache = java.util.concurrent.ConcurrentHashMap<String, Pair<String, Boolean>>()

    fun fetchCommunityData() {
        viewModelScope.launch(Dispatchers.IO) {
            try {
                val rReq = Request.Builder().url("$firebaseDbUrl/ratings.json").build()
                client.newCall(rReq).execute().use { resp ->
                    if (resp.isSuccessful) {
                        val raw = resp.body?.string()?.trim()
                        if (!raw.isNullOrEmpty() && raw != "null") {
                            val root = JSONObject(raw)
                            val keys = root.keys()
                            while (keys.hasNext()) {
                                val tid = keys.next().uppercase(Locale.US)
                                val byUser = root.optJSONObject(tid) ?: continue
                                val m = HashMap<String, Int>()
                                val uKeys = byUser.keys()
                                while (uKeys.hasNext()) {
                                    val uid = uKeys.next()
                                    val v = byUser.optInt(uid, 0)
                                    if (v in 1..5) m[uid] = v
                                }
                                ratingsCache[tid] = m
                            }
                        }
                    }
                }
            } catch (_: Exception) {}

            try {
                val pReq = Request.Builder().url("$firebaseDbUrl/profiles.json").build()
                client.newCall(pReq).execute().use { resp ->
                    if (resp.isSuccessful) {
                        val raw = resp.body?.string()?.trim()
                        if (!raw.isNullOrEmpty() && raw != "null") {
                            val root = JSONObject(raw)
                            val keys = root.keys()
                            while (keys.hasNext()) {
                                val uid = keys.next()
                                val obj = root.optJSONObject(uid) ?: continue
                                val name = obj.optString("name", "").trim()
                                val staff = obj.optBoolean("staff", false)
                                if (name.isNotEmpty()) profilesCache[uid] = name to staff
                            }
                        }
                    }
                }
            } catch (_: Exception) {}

            applyRatingsToPatches()
        }
    }

    private fun fetchUpdateNotes() {
        viewModelScope.launch(Dispatchers.IO) {
            try {
                val req = Request.Builder()
                    .url("https://gist.githubusercontent.com/sertay1/fd1ba783e1b1c57ddb0c11e2e6bf1ea7/raw/notlar.json")
                    .build()
                val raw = client.newCall(req).execute().use { resp ->
                    if (resp.isSuccessful) resp.body?.string() else null // Hiç not yoksa dosya da yoktur
                } ?: return@launch
                val root = JSONObject(raw)
                val map = HashMap<String, List<UpdateNote>>()
                for (tid in root.keys()) {
                    val arr = root.optJSONArray(tid) ?: continue
                    val list = (0 until arr.length()).mapNotNull { i ->
                        val o = arr.optJSONObject(i) ?: return@mapNotNull null
                        val text = (o.opt("n") as? String)?.trim().orEmpty()
                        if (text.isEmpty()) null
                        else UpdateNote((o.opt("v") as? String)?.trim().orEmpty(), o.optLong("t", 0L), text)
                    }.sortedByDescending { it.ts }
                    if (list.isNotEmpty()) map[tid.uppercase(Locale.US)] = list
                }
                withContext(Dispatchers.Main) { updateNotes.value = map }
            } catch (_: Exception) {}
        }
    }

    private suspend fun applyRatingsToPatches() {
        val snap = allPatches.toList()
        if (snap.isEmpty() || ratingsCache.isEmpty()) return
        withContext(Dispatchers.Main) {
            snap.forEach { patch ->
                val map = ratingsCache[patch.titleId]
                if (map != null && map.isNotEmpty()) {
                    patch.ratingCount = map.size
                    patch.ratingAvg = map.values.sum().toDouble() / map.size
                } else {
                    patch.ratingCount = 0
                    patch.ratingAvg = 0.0
                }
            }
        }
    }

    fun loadReviewsForPatch(titleId: String, onResult: (List<PatchReview>) -> Unit) {
        val tid = titleId.uppercase(Locale.US)
        viewModelScope.launch(Dispatchers.IO) {
            val cmtsObj = try {
                val req = Request.Builder().url("$firebaseDbUrl/comments/$tid.json").build()
                client.newCall(req).execute().use { resp ->
                    val raw = if (resp.isSuccessful) resp.body?.string()?.trim() else null
                    if (!raw.isNullOrEmpty() && raw != "null") JSONObject(raw) else null
                }
            } catch (_: Exception) { null }

            val ratingMap = ratingsCache[tid] ?: emptyMap()
            val uids = LinkedHashSet<String>()
            if (cmtsObj != null) {
                val k = cmtsObj.keys()
                while (k.hasNext()) {
                    val u = k.next()
                    val c = cmtsObj.optJSONObject(u)
                    if (c != null && c.optString("text", "").isNotBlank()) uids.add(u)
                }
            }
            uids.addAll(ratingMap.keys)

            val list = uids.map { uid ->
                val c = cmtsObj?.optJSONObject(uid)
                val text = c?.optString("text", "")?.trim() ?: ""
                val stars = ratingMap[uid] ?: 0
                val prof = profilesCache[uid]
                val isStaff = (prof?.second == true)
                val name = c?.optString("name", "")?.trim()?.ifEmpty { null } ?: prof?.first ?: "Oyuncu"
                val ts = c?.optLong("ts", 0L) ?: 0L
                PatchReview(uid = uid, name = name, text = text, stars = stars, ts = ts, isStaff = isStaff)
            }.sortedWith(
                compareByDescending<PatchReview> { if (it.isStaff) 1 else 0 }
                    .thenByDescending { if (it.text.isNotEmpty()) 1 else 0 }
                    .thenByDescending { it.ts }
                    .thenByDescending { it.stars }
            )

            withContext(Dispatchers.Main) {
                onResult(list)
            }
        }
    }

    private val turkishCollator: Collator = Collator.getInstance(Locale.forLanguageTag("tr-TR"))

    private fun loadFavorites() {
        val hasPurgedDefaultAgatha = prefs.getBoolean("agatha_fav_cleared_v1", false)
        val rawSaved = prefs.getStringSet("favorites", emptySet()) ?: emptySet()
        val saved = if (!hasPurgedDefaultAgatha) {
            val agathaIds = setOf(
                "0100C22021B48000", "010000F012936000",
                "01002FD01A24C000", "0100218017CD8000", "010087C011C4E000"
            )
            val cleaned = rawSaved.filterNot { agathaIds.contains(it.uppercase(Locale.ROOT)) }.toSet()
            prefs.edit().putStringSet("favorites", cleaned).putBoolean("agatha_fav_cleared_v1", true).apply()
            cleaned
        } else {
            rawSaved
        }
        favorites.clear()
        favorites.addAll(saved)
    }

    fun isFavorite(titleId: String): Boolean {
        return favorites.contains(titleId.uppercase(Locale.ROOT))
    }

    fun toggleFavorite(patch: Patch) {
        val tid = patch.titleId.uppercase(Locale.ROOT)
        if (favorites.contains(tid)) {
            favorites.remove(tid)
            patch.isFavorited = false
        } else {
            favorites.add(tid)
            patch.isFavorited = true
        }
        prefs.edit().putStringSet("favorites", favorites.toSet()).apply()
    }

    private fun loadSortMode() {
        val ord = prefs.getInt("sort_mode", 0)
        currentSortMode.value = SortMode.entries.getOrElse(ord) { SortMode.NAME_ASC }
    }

    fun setInstallTarget(target: InstallTarget) {
        installTarget.value = target
        prefs.edit().putString("install_target", target.name).apply()
    }

    fun setSortMode(mode: SortMode) {
        currentSortMode.value = mode
        prefs.edit().putInt("sort_mode", mode.ordinal).apply()
        requestScrollToTop("discover")
        requestScrollToTop("favorites")
    }

    fun sortPatches(list: List<Patch>, mode: SortMode = currentSortMode.value): List<Patch> {
        return when (mode) {
            SortMode.NAME_ASC -> list.sortedWith { a, b -> turkishCollator.compare(a.name, b.name) }
            SortMode.NAME_DESC -> list.sortedWith { a, b -> turkishCollator.compare(b.name, a.name) }
            SortMode.NEWEST -> list.sortedByDescending { it.originalIndex }
            SortMode.OLDEST -> list.sortedBy { it.originalIndex }
            SortMode.SIZE_DESC -> list.sortedWith(
                compareByDescending<Patch> { if (it.sizeBytes <= 0L) -1L else it.sizeBytes }
                    .thenBy(turkishCollator) { it.name }
            )
            SortMode.SIZE_ASC -> list.sortedWith(
                compareBy<Patch> { if (it.sizeBytes <= 0L) Long.MAX_VALUE else it.sizeBytes }
                    .thenBy(turkishCollator) { it.name }
            )
            SortMode.RATING_DESC -> list.sortedWith(
                compareByDescending<Patch> { it.ratingAvg }
                    .thenByDescending { it.ratingCount }
                    .thenBy(turkishCollator) { it.name }
            )
        }
    }

    private fun isSizeString(s: String): Boolean {
        val up = s.uppercase(Locale.US)
        return up.contains("MB") || up.contains("GB") || up.contains("KB") || up.contains(" B")
    }

    fun parseSizeToBytes(sizeStr: String): Long {
        if (sizeStr.isBlank() || sizeStr.equals("Bilinmiyor", ignoreCase = true)) return 0L
        val s = sizeStr.uppercase(Locale.US).trim().replace(",", ".")
        if (!isSizeString(s)) return 0L
        val match = Regex("([0-9]+(?:\\.[0-9]+)?)\\s*([A-Z]+)?").find(s) ?: return 0L
        val num = match.groupValues[1].toDoubleOrNull() ?: return 0L
        val unit = match.groupValues.getOrNull(2) ?: ""
        return when {
            unit.contains("GB") -> (num * 1024.0 * 1024.0 * 1024.0).toLong()
            unit.contains("MB") -> (num * 1024.0 * 1024.0).toLong()
            unit.contains("KB") -> (num * 1024.0).toLong()
            else -> num.toLong()
        }
    }

    /**
     * Ensures the YamaNX folder exists in the root of the internal storage.
     */
    fun checkLoadFolderAccess() {
        viewModelScope.launch(Dispatchers.IO) {
            try {
                if (!yamaNxDir.exists()) {
                    yamaNxDir.mkdirs()
                }
            } catch (e: Exception) {
                e.printStackTrace()
            }
            refreshInstalledStatus()
        }
    }

    fun clearUpdateToast() {
        updateToastMessage.value = null
    }

    private fun isNewerVersion(remoteTag: String, currentVer: String): Boolean {
        fun parseParts(v: String): List<Int> {
            val clean = v.lowercase(Locale.getDefault())
                .replace("v", "")
                .trim()
            return clean.split(".").mapNotNull { part ->
                part.filter { it.isDigit() }.toIntOrNull()
            }
        }
        val rParts = parseParts(remoteTag)
        val cParts = parseParts(currentVer)
        val maxLen = maxOf(rParts.size, cParts.size)
        for (i in 0 until maxLen) {
            val r = rParts.getOrElse(i) { 0 }
            val c = cParts.getOrElse(i) { 0 }
            if (r > c) return true
            if (r < c) return false
        }
        return false
    }

    fun checkForUpdates(isManual: Boolean = false) {
        if (isCheckingUpdate.value) return
        isCheckingUpdate.value = true
        viewModelScope.launch(Dispatchers.IO) {
            try {
                val req = Request.Builder()
                    .url("https://api.github.com/repos/sertay1/YamaNX/releases/latest")
                    .header("User-Agent", "YamaNX-Android")
                    .build()
                val resp = client.newCall(req).execute()
                if (!resp.isSuccessful) {
                    withContext(Dispatchers.Main) {
                        isCheckingUpdate.value = false
                        if (isManual) updateToastMessage.value = "Güncelleme kontrolü başarısız (HTTP ${resp.code})"
                    }
                    return@launch
                }
                val body = resp.body?.string() ?: ""
                val json = JSONObject(body)
                val tagName = json.optString("tag_name", "").trim()
                val notes = json.optString("body", "").trim()
                val assets = json.optJSONArray("assets")
                var apkUrl = ""
                if (assets != null) {
                    for (i in 0 until assets.length()) {
                        val asset = assets.getJSONObject(i)
                        val name = asset.optString("name", "")
                        if (name.endsWith(".apk", ignoreCase = true)) {
                            apkUrl = asset.optString("browser_download_url", "")
                            break
                        }
                    }
                }
                if (apkUrl.isBlank() && tagName.isNotBlank()) {
                    apkUrl = "https://github.com/sertay1/YamaNX/releases/download/$tagName/YamaNX.apk"
                }

                val hasUpdate = isNewerVersion(tagName, currentAppVersion)

                withContext(Dispatchers.Main) {
                    isCheckingUpdate.value = false
                    isUpdateAvailable.value = hasUpdate
                    updateTagName.value = tagName
                    updateReleaseNotes.value = notes
                    updateDownloadUrl.value = apkUrl
                    if (hasUpdate) {
                        showUpdatePromptDialog.value = true
                    }
                    if (isManual) {
                        if (hasUpdate) {
                            updateToastMessage.value = "Yeni sürüm bulundu: $tagName"
                        } else {
                            updateToastMessage.value = "Uygulamanız güncel! (v$currentAppVersion)"
                        }
                    }
                }
            } catch (e: Exception) {
                withContext(Dispatchers.Main) {
                    isCheckingUpdate.value = false
                    if (isManual) updateToastMessage.value = "Güncelleme kontrol hatası: ${e.message}"
                }
            }
        }
    }

    fun downloadAndInstallUpdate(context: Context) {
        if (isDownloadingUpdate.value) return
        val url = updateDownloadUrl.value
        if (url.isBlank()) {
            updateToastMessage.value = "İndirme bağlantısı bulunamadı."
            return
        }

        isDownloadingUpdate.value = true
        updateDownloadProgress.value = 0f
        updateStatusText.value = "Güncelleme indiriliyor..."

        viewModelScope.launch(Dispatchers.IO) {
            try {
                val req = Request.Builder().url(url).build()
                val resp = client.newCall(req).execute()
                if (!resp.isSuccessful) throw Exception("HTTP ${resp.code}")
                val body = resp.body ?: throw Exception("Boş yanıt")
                val totalBytes = body.contentLength()

                val apkFile = File(context.cacheDir, "YamaNX_update.apk")
                if (apkFile.exists()) apkFile.delete()

                body.byteStream().use { input ->
                    apkFile.outputStream().use { output ->
                        val buffer = ByteArray(32 * 1024)
                        var read: Int
                        var downloaded = 0L
                        while (input.read(buffer).also { read = it } != -1) {
                            output.write(buffer, 0, read)
                            downloaded += read
                            if (totalBytes > 0) {
                                val progress = downloaded.toFloat() / totalBytes
                                withContext(Dispatchers.Main) {
                                    updateDownloadProgress.value = progress
                                }
                            }
                        }
                    }
                }

                withContext(Dispatchers.Main) {
                    isDownloadingUpdate.value = false
                    updateDownloadProgress.value = 1f
                    updateStatusText.value = "İndirme tamamlandı, yükleniyor..."
                    installDownloadedApk(context, apkFile)
                }
            } catch (e: Exception) {
                withContext(Dispatchers.Main) {
                    isDownloadingUpdate.value = false
                    updateStatusText.value = "Hata: ${e.message}"
                    updateToastMessage.value = "İndirme hatası: ${e.message}"
                }
            }
        }
    }

    fun installDownloadedApk(context: Context, file: File) {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                if (!context.packageManager.canRequestPackageInstalls()) {
                    updateToastMessage.value = "Lütfen 'Bilinmeyen uygulamaları yükle' iznini açın."
                    val intent = Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES).apply {
                        data = Uri.parse("package:${context.packageName}")
                        flags = Intent.FLAG_ACTIVITY_NEW_TASK
                    }
                    context.startActivity(intent)
                    return
                }
            }

            val apkUri = FileProvider.getUriForFile(
                context,
                "${context.packageName}.provider",
                file
            )
            val intent = Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(apkUri, "application/vnd.android.package-archive")
                flags = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK
            }
            context.startActivity(intent)
        } catch (e: Exception) {
            e.printStackTrace()
            updateToastMessage.value = "Yükleyici başlatılamadı: ${e.message}"
        }
    }

    fun fetchPatches(force: Boolean = false) {
        if (!force && allPatches.isNotEmpty()) {
            viewModelScope.launch(Dispatchers.IO) { refreshInstalledStatus() }
            return
        }
        fetchUpdateNotes()
        viewModelScope.launch(Dispatchers.IO) {
            val cacheFile = File(getApplication<Application>().filesDir, "yamalar_cache.txt")
            try {
                withContext(Dispatchers.Main) {
                    isLoading.value = true
                    errorMessage.value = null
                }
                val request = Request.Builder()
                    .url("https://gist.githubusercontent.com/sertay1/fd1ba783e1b1c57ddb0c11e2e6bf1ea7/raw/yamalar.txt")
                    .build()
                val body = client.newCall(request).execute().use { response ->
                    if (!response.isSuccessful) throw Exception("Sunucu hatası (HTTP ${response.code})")
                    val text = response.body?.string() ?: ""
                    if (text.length < 50) throw Exception("Yama listesi boş döndü")
                    text
                }
                try { cacheFile.writeText(body) } catch (_: Exception) {}
                val hdCovers = fetchHdCovers()
                val parsedPatches = parseYamalar(body, hdCovers)
                withContext(Dispatchers.Main) {
                    allPatches.clear()
                    allPatches.addAll(parsedPatches)
                    isLoading.value = false
                }
                applyRatingsToPatches()
                if (force) fetchCommunityData()
                refreshInstalledStatus()
            } catch (e: Exception) {
                // Sunucu/ağ hatasında çevrimdışı önbellekten yükle (#21)
                val cached = try { if (cacheFile.exists() && cacheFile.length() > 50) cacheFile.readText() else null } catch (_: Exception) { null }
                if (!cached.isNullOrEmpty()) {
                    val parsedPatches = parseYamalar(cached, emptyMap())
                    withContext(Dispatchers.Main) {
                        allPatches.clear()
                        allPatches.addAll(parsedPatches)
                        isLoading.value = false
                        updateToastMessage.value = "Çevrimdışı önbellek yüklendi (${e.message})"
                    }
                    refreshInstalledStatus()
                } else {
                    withContext(Dispatchers.Main) {
                        errorMessage.value = "Hata oluştu: ${e.message}"
                        isLoading.value = false
                    }
                }
            }
        }
    }

    private fun fetchHdCovers(): Map<String, String> {
        return try {
            val req = Request.Builder()
                .url("https://raw.githubusercontent.com/sertay1/YamaNX/main/docs/hd-covers.json")
                .build()
            val resp = client.newCall(req).execute()
            if (!resp.isSuccessful) return emptyMap()
            val raw = resp.body?.string() ?: return emptyMap()
            val obj = JSONObject(raw)
            val map = HashMap<String, String>(obj.length())
            val keys = obj.keys()
            while (keys.hasNext()) {
                val k = keys.next()
                val v = obj.optString(k, "")
                if (v.startsWith("http")) map[k.uppercase(Locale.US)] = v
            }
            map
        } catch (_: Exception) {
            emptyMap()
        }
    }

    private fun parseYamalar(data: String, hdCovers: Map<String, String> = emptyMap()): List<Patch> {
        val list = mutableListOf<Patch>()
        var index = 0
        for (lineRaw in data.split("\n")) {
            val line = lineRaw.trim()
            if (line.isEmpty() || line.startsWith("#")) continue
            val parts = line.split("|")
            if (parts.size >= 2) {
                val name = parts[0].trim()
                val titleId = parts[1].replace(Regex("[^a-zA-Z0-9]"), "").uppercase(Locale.US)
                if (titleId.isEmpty()) continue
                var url = ""
                var yapimci = "Bilinmiyor"
                var version = "Belirtilmemiş"
                var size = "Bilinmiyor"
                var description = ""
                var sha256 = ""
                if (parts.size >= 3) url = parts[2].trim()

                if (parts.size >= 6) {
                    yapimci = parts[3].trim().ifEmpty { "Bilinmiyor" }
                    version = parts[4].trim().ifEmpty { "Belirtilmemiş" }
                    size = parts[5].trim().ifEmpty { "Bilinmiyor" }
                    if (parts.size >= 7) {
                        val tail = parts.drop(6).map { it.trim() }.toMutableList()
                        val lastRaw = tail.lastOrNull() ?: ""
                        val cand = if (lastRaw.startsWith("sha256:", ignoreCase = true)) lastRaw.substring(7).trim() else lastRaw
                        if (Regex("^[0-9a-fA-F]{64}$").matches(cand)) {
                            sha256 = cand.lowercase(Locale.US)
                            tail.removeAt(tail.lastIndex)
                        }
                        description = tail.joinToString("|").trim()
                    }
                } else if (parts.size == 5) {
                    val p3 = parts[3].trim()
                    val p4 = parts[4].trim()
                    if (isSizeString(p4)) {
                        yapimci = p3.ifEmpty { "Bilinmiyor" }
                        size = p4
                        version = "Belirtilmemiş"
                    } else {
                        yapimci = p3.ifEmpty { "Bilinmiyor" }
                        version = p4.ifEmpty { "Belirtilmemiş" }
                        size = "Bilinmiyor"
                    }
                } else if (parts.size == 4) {
                    val p3 = parts[3].trim()
                    if (isSizeString(p3)) {
                        size = p3
                        yapimci = "Bilinmiyor"
                        version = "Belirtilmemiş"
                    } else {
                        yapimci = p3.ifEmpty { "Bilinmiyor" }
                        size = "Bilinmiyor"
                        version = "Belirtilmemiş"
                    }
                }

                // Eğer boyut hala tespit edilemediyse geriye doğru MB/GB/KB ara
                if (size == "Bilinmiyor" || size.isBlank()) {
                    for (p in parts.drop(2).reversed()) {
                        val trimmed = p.trim()
                        if (isSizeString(trimmed)) {
                            size = trimmed
                            if (p == yapimci) yapimci = "Bilinmiyor"
                            break
                        }
                    }
                }

                val patch = Patch(
                    name = name,
                    titleId = titleId,
                    url = url,
                    yapimci = yapimci,
                    patchVersion = version,
                    size = size,
                    originalIndex = index++,
                    sizeBytes = parseSizeToBytes(size),
                    description = description,
                    hdCoverUrl = hdCovers[titleId],
                    sha256 = sha256
                ).apply {
                    isFavorited = isFavorite(titleId)
                }
                list.add(patch)
            }
        }
        return list
    }

    fun normalizeForSearch(text: String): String {
        val lower = text.replace('İ', 'i').replace('I', 'ı').lowercase(Locale.forLanguageTag("tr-TR")).replace('ı', 'i')
        val nfd = Normalizer.normalize(lower, Normalizer.Form.NFD)
        return nfd.replace(Regex("\\p{InCombiningDiacriticalMarks}"), "")
    }

    fun setGameFolderUri(uri: Uri) {
        gameFolderUri.value = uri
        prefs.edit().putString("game_folder_uri", uri.toString()).apply()
        refreshInstalledStatus()
    }

    fun refreshInstalledStatus() {
        viewModelScope.launch(Dispatchers.IO) {
            val installedTitleIds = mutableSetOf<String>()

            // Detect installed games from game folder (SAF)
            gameFolderUri.value?.let { gameUri ->
                try {
                    DocumentFile.fromTreeUri(getApplication(), gameUri)?.listFiles()?.forEach { file ->
                        val name = file.name ?: return@forEach
                        Regex("\\[([a-fA-F0-9]{16})\\]").find(name)?.let {
                            installedTitleIds.add(it.groupValues[1].uppercase(Locale.getDefault()))
                        }
                    }
                } catch (_: Exception) {}
            }

            // Check installed patches in YamaNX folder
            val installedSet = mutableSetOf<String>()
            val rootDir = yamaNxDir
            if (rootDir.exists()) {
                rootDir.listFiles()?.forEach { gameDir ->
                    if (gameDir.isDirectory && !gameDir.name.endsWith(".__yamanx_tmp__") && !gameDir.name.endsWith(".__yamanx_old__")) {
                        gameDir.listFiles()?.forEach { titleDir ->
                            if (titleDir.isDirectory) {
                                installedSet.add(titleDir.name.uppercase(Locale.getDefault()))
                            }
                        }
                    }
                }
            }

            val patchesSnapshot = allPatches.toList()
            withContext(Dispatchers.Main) {
                patchesSnapshot.forEach { patch ->
                    patch.gameInstalled = installedTitleIds.contains(patch.titleId)
                    patch.isInstalled = installedSet.contains(patch.titleId)
                }
            }
        }
    }

    private fun safeFolderName(name: String): String {
        val cleaned = name.replace(Regex("[\\\\/:*?\"<>|]"), "_").trim().trimEnd('.')
        return cleaned.ifEmpty { "Yama" }
    }

    private fun isSafeZipEntryPath(entryName: String): Boolean {
        if (entryName.isEmpty() || entryName.startsWith("/") || entryName.startsWith("\\") || entryName.contains(":") || entryName.contains('\u0000')) {
            return false
        }
        return entryName.replace("\\", "/").split("/").none { it == ".." }
    }

    fun removePatch(patch: Patch) {
        viewModelScope.launch(Dispatchers.IO) {
            val candidates = linkedSetOf(
                File(yamaNxDir, safeFolderName(patch.name)),
                File(yamaNxDir, patch.name)
            )
            var removeFailed = false
            for (dir in candidates) {
                if (dir.exists()) {
                    try {
                        val deleted = dir.deleteRecursively()
                        if (!deleted || dir.exists()) removeFailed = true
                    } catch (_: Exception) {
                        removeFailed = true
                    }
                }
            }
            withContext(Dispatchers.Main) {
                if (removeFailed) {
                    updateToastMessage.value = "Yama silinemedi! Dosyalar başka bir uygulama tarafından kullanılıyor olabilir."
                } else {
                    patch.isInstalled = false
                }
            }
            refreshInstalledStatus()
        }
    }

    private var downloadJob: kotlinx.coroutines.Job? = null
    private val cancelRequested = java.util.concurrent.atomic.AtomicBoolean(false)

    fun cancelDownload() {
        cancelRequested.set(true)
    }

    // Uygulama kapanıyor: iş dursun ama inen kısım kalsın
    @Volatile private var closing = false

    override fun onCleared() {
        closing = true
        cancelRequested.set(true)
        super.onCleared()
    }

    fun dismissDownload() {
        isDownloading.value = false
        downloadFinished.value = false
        downloadProgress.value = 0f
        downloadStatus.value = ""
        downloadPatchName.value = ""
    }

    fun downloadAndInstallPatch(patch: Patch) {
        if (isDownloading.value) return
        cancelRequested.set(false)
        isDownloading.value = true
        downloadFinished.value = false
        downloadProgress.value = 0f
        downloadPatchName.value = patch.name
        downloadStatus.value = "Sunucuya bağlanılıyor..."
        val toSwitch = installTarget.value == InstallTarget.SWITCH

        val app = getApplication<Application>()
        DownloadService.createChannel(app)
        val serviceIntent = Intent(app, DownloadService::class.java).apply {
            action = DownloadService.ACTION_UPDATE
            putExtra(DownloadService.EXTRA_TITLE, patch.name)
            putExtra(DownloadService.EXTRA_PROGRESS, 0)
            putExtra(DownloadService.EXTRA_FINISHED, false)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            ContextCompat.startForegroundService(app, serviceIntent)
        } else {
            app.startService(serviceIntent)
        }

        downloadJob = viewModelScope.launch(Dispatchers.IO) {
            var lastNotifPct = -1
            var lastNotifStage = ""
            fun updateNotif(progress: Int, finished: Boolean = false, status: String = "") {
                val stage = status.substringBefore("...").substringBefore(":").substringBefore(".")
                if (!finished && progress == lastNotifPct && stage == lastNotifStage) return
                lastNotifPct = progress
                lastNotifStage = stage
                try {
                    app.startService(Intent(app, DownloadService::class.java).apply {
                        action = DownloadService.ACTION_UPDATE
                        putExtra(DownloadService.EXTRA_TITLE, patch.name)
                        putExtra(DownloadService.EXTRA_PROGRESS, progress)
                        putExtra(DownloadService.EXTRA_FINISHED, finished)
                        putExtra(DownloadService.EXTRA_STATUS, status)
                    })
                } catch (_: Exception) {}
            }

            // İndirme ve gönderme kendi iş parçacıklarında ilerler; son durumu ekrana buradan yaz
            var lastUi = ""
            fun show(pct: Int, text: String, notif: String = text) {
                if (text != lastUi) {
                    lastUi = text
                    launch(Dispatchers.Main) {
                        if (!downloadFinished.value) {
                            downloadProgress.value = pct / 100f
                            downloadStatus.value = text
                        }
                    }
                }
                updateNotif(pct, status = notif)
            }

            val resumeRoot = File(app.cacheDir, "indirme")
            val resumeDir = File(resumeRoot, patch.titleId)
            var keepDownload = false   // Bağlantı sorunlarında inen kısım durur, tekrar denenince kaldığı yerden sürer
            val tempExtractDir = File(app.cacheDir, "extract_${patch.titleId}")
            val safeName = safeFolderName(patch.name)
            val gameDir = File(yamaNxDir, safeName)
            val stageDir = File(yamaNxDir, "${safeName}.__yamanx_tmp__")
            val backupDir = File(yamaNxDir, "${safeName}.__yamanx_old__")

            try {
                resumeRoot.listFiles()?.forEach { if (it.name != patch.titleId) it.deleteRecursively() }
                if (!toSwitch && !yamaNxDir.exists()) yamaNxDir.mkdirs()

                // Boş alan kontrolü (#54: Android'de ZIP + geçici çıkartma için ~2.2x alan gerekir)
                // Switch'e gönderirken yalnızca ZIP'in kendisi kadar yer yeter
                val copies = if (toSwitch) 1L else 2L
                val estNeed = if (patch.sizeBytes > 0L) (patch.sizeBytes * copies + 32L * 1024 * 1024 - FastDownload.resumableBytes(resumeDir, patch.url)) else (48L * 1024 * 1024)
                val cacheAvail = try { StatFs(app.cacheDir.absolutePath).availableBytes } catch (_: Exception) { Long.MAX_VALUE }
                val extAvail = if (toSwitch) Long.MAX_VALUE else try { StatFs(yamaNxDir.absolutePath).availableBytes } catch (_: Exception) { Long.MAX_VALUE }
                if (cacheAvail < estNeed || extAvail < estNeed) {
                    val freeMb = minOf(cacheAvail, extAvail) / (1024 * 1024)
                    val needMb = (estNeed + 1048575L) / (1024 * 1024)
                    throw Exception("Depolamada yeterli boş alan yok (${freeMb} MB boş, ~${needMb} MB gerekli)")
                }

                // 4 bağlantıyla indirir; yarım kaldıysa sürdürür
                val downloadShare = if (toSwitch) 60 else 70
                val tempFile = FastDownload(
                    patch.url, resumeDir,
                    freeBytes = { try { StatFs(app.cacheDir.absolutePath).availableBytes } catch (_: Exception) { Long.MAX_VALUE } },
                    cancelled = { cancelRequested.get() },
                    progress = { done, total, speed, waiting ->
                        val pct = if (total > 0) (done * downloadShare / total).toInt() else 0
                        val mb = 1048576.0
                        val size = if (total > 0) "%.1f / %.1f MB".format(done / mb, total / mb) else "%.1f MB".format(done / mb)
                        if (waiting) show(pct, "Bağlantı bekleniyor... $size", "Bağlantı bekleniyor...")
                        else show(pct, "İndiriliyor... $size" + if (speed > 0) "  •  %.1f MB/sn".format(speed / mb) else "", "İndiriliyor... %$pct")
                    }
                ).run()

                if (cancelRequested.get()) throw kotlinx.coroutines.CancellationException("İptal edildi")

                // Opsiyonel SHA-256 doğrulama (#35)
                if (patch.sha256.isNotEmpty()) {
                    val digest = MessageDigest.getInstance("SHA-256")
                    tempFile.inputStream().use { inp ->
                        val buf = ByteArray(256 * 1024)
                        while (true) { val n = inp.read(buf); if (n < 0) break; digest.update(buf, 0, n) }
                    }
                    val gotHex = digest.digest().joinToString("") { "%02x".format(it) }
                    if (gotHex != patch.sha256) {
                        throw Exception("Dosya bütünlüğü (SHA-256) doğrulanamadı!")
                    }
                }

                if (toSwitch) {
                    SwitchSender.send(app, patch.titleId, patch.name, tempFile, { cancelRequested.get() }) { pct, text ->
                        show(60 + pct * 39 / 100, text, text.substringBefore("  •"))
                    }
                    withContext(kotlinx.coroutines.NonCancellable + Dispatchers.Main) {
                        downloadProgress.value = 1f
                        downloadStatus.value = "✅ Yama Switch'e kuruldu! Kabloyu çıkarıp oyunu açabilirsin."
                        downloadFinished.value = true
                        updateNotif(100, finished = true, status = "✅ Yama Switch'e kuruldu!")
                    }
                    return@launch
                }

                withContext(Dispatchers.Main) { downloadStatus.value = "ZIP çıkartılıyor..."; downloadProgress.value = 0.72f }
                updateNotif(72, status = "Kuruluyor...")

                // Yer çok azaldığında Android önbellekteki dosyaları kendisi siler
                if (!tempFile.exists()) throw Exception("Depolama dolmak üzere olduğu için indirilen dosya silindi. Yer açıp tekrar deneyin.")

                // Zip Slip güvenlik doğrulaması (#3)
                val zf = ZipFile(tempFile)
                for (hdr in zf.fileHeaders) {
                    if (!isSafeZipEntryPath(hdr.fileName)) {
                        throw Exception("Güvenlik hatası: Arşivde geçersiz dosya yolu tespit edildi!")
                    }
                }

                // Gerçek açılmış boyuta göre alan kontrolü: dosyalar önce önbelleğe açılır, sonra yamanx klasörüne kopyalanır
                tempExtractDir.deleteRecursively()
                val unpacked = zf.fileHeaders.sumOf { if (it.isDirectory) 0L else it.uncompressedSize }
                val spaceErr = unpackSpaceError(unpacked, tempFile.length(), app.cacheDir, yamaNxDir)
                if (spaceErr != null) throw Exception(spaceErr)

                tempExtractDir.mkdirs()
                zf.extractAll(tempExtractDir.absolutePath)
                tempFile.delete()

                if (cancelRequested.get()) throw kotlinx.coroutines.CancellationException("İptal edildi")

                withContext(Dispatchers.Main) { downloadStatus.value = "Yama hazırlanıyor..."; downloadProgress.value = 0.80f }
                updateNotif(80, status = "Kuruluyor...")

                val titleIdFolders = findAllTitleIdFolders(tempExtractDir)
                val exefsPatchesDirs = findFoldersByName(tempExtractDir, "exefs_patches")

                if (titleIdFolders.isEmpty() && exefsPatchesDirs.isEmpty()) {
                    throw Exception("ZIP içinde '${patch.titleId}' veya 'exefs_patches' klasörü bulunamadı!")
                }

                // Atomik kurulum: önce geçici stageDir içine hazırla, bitince yer değiştir (#19)
                stageDir.deleteRecursively()
                stageDir.mkdirs()
                if (!stageDir.exists()) {
                    throw Exception("YamaNX klasörüne yazılamadı. Lütfen 'Ayarlar' menüsünden Tüm Dosyalara Erişim İznini kontrol edin.")
                }

                val primaryTidUpper = patch.titleId.uppercase(Locale.ROOT)
                val singleRemap = titleIdFolders.size == 1 && !titleIdFolders[0].name.equals(primaryTidUpper, ignoreCase = true)

                titleIdFolders.forEach { folder ->
                    if (cancelRequested.get()) throw kotlinx.coroutines.CancellationException("İptal edildi")
                    val targetName = if (singleRemap) primaryTidUpper else folder.name.uppercase(Locale.ROOT)
                    val targetDir = File(stageDir, targetName)
                    targetDir.mkdirs()
                    folder.copyRecursively(targetDir, overwrite = true)
                    File(targetDir, "exefs_patches").deleteRecursively()
                }

                if (exefsPatchesDirs.isNotEmpty()) {
                    val primaryDestDir = File(stageDir, primaryTidUpper)
                    val destExefsDir = File(primaryDestDir, "exefs")
                    destExefsDir.mkdirs()
                    exefsPatchesDirs.forEach { patchFolder ->
                        patchFolder.walkTopDown().forEach { f ->
                            if (f.isFile && !f.name.startsWith(".")) {
                                f.copyTo(File(destExefsDir, f.name), overwrite = true)
                            }
                        }
                    }
                    File(primaryDestDir, "exefs_patches").deleteRecursively()
                }

                if (cancelRequested.get()) throw kotlinx.coroutines.CancellationException("İptal edildi")

                // Atomik swap: eski yama korunur, yeni eksiksizse değiştirilir
                backupDir.deleteRecursively()
                val hadOld = gameDir.exists()
                if (hadOld && !gameDir.renameTo(backupDir)) {
                    throw Exception("Eski yama klasörü güncellenemedi.")
                }
                if (!stageDir.renameTo(gameDir)) {
                    if (hadOld && backupDir.exists()) backupDir.renameTo(gameDir)
                    throw Exception("Yama hedef klasöre taşınamadı.")
                }
                if (backupDir.exists()) backupDir.deleteRecursively()

                withContext(kotlinx.coroutines.NonCancellable + Dispatchers.Main) {
                    patch.isInstalled = true
                    downloadProgress.value = 1f
                    downloadStatus.value = "✅ Kurulum tamamlandı!"
                    downloadFinished.value = true
                    updateNotif(100, finished = true, status = "✅ Kurulum tamamlandı!")
                }
                refreshInstalledStatus()

            } catch (_: kotlinx.coroutines.CancellationException) {
                // İptal edilen işte normal withContext hemen durur; pencere kapanabilsin diye NonCancellable gerekir.
                // Bloktan sonraki satırlar da çalışmaz, o yüzden bildirim blok içinde güncellenir.
                withContext(kotlinx.coroutines.NonCancellable + Dispatchers.Main) {
                    if (!downloadFinished.value) { // Kurulum tam biterken basılan iptal, sonucu değiştirmesin
                        downloadStatus.value = "❌ Kurulum iptal edildi."
                        downloadFinished.value = true
                        updateNotif(0, finished = true, status = "Kurulum iptal edildi.")
                    }
                }
            } catch (e: Exception) {
                keepDownload = closing || !cancelRequested.get() &&
                    (e is DownloadException || (e is CableException && (e as? CableRefused)?.reason != SwitchCable.REASON_INSTALL))
                val msg = if (cancelRequested.get()) "Kurulum iptal edildi." else "Hata: ${e.message ?: "Bilinmeyen hata"}"
                withContext(kotlinx.coroutines.NonCancellable + Dispatchers.Main) {
                    downloadStatus.value = "❌ $msg"
                    downloadFinished.value = true
                    updateNotif(0, finished = true, status = "❌ $msg")
                }
            } finally {
                if (!keepDownload) FastDownload.clear(resumeDir)
                try { tempExtractDir.deleteRecursively() } catch (_: Exception) {}
                try { stageDir.deleteRecursively() } catch (_: Exception) {}
            }
        }
    }

    private fun unpackSpaceError(unpacked: Long, zipSize: Long, cacheDir: File, targetDir: File): String? {
        val margin = 32L * 1024 * 1024
        val cache = try { StatFs(cacheDir.absolutePath) } catch (_: Exception) { return null }
        val target = try { StatFs(targetDir.absolutePath) } catch (_: Exception) { return null }
        val sameDisk = cache.totalBytes == target.totalBytes
        val need = margin + if (sameDisk) maxOf(unpacked, unpacked * 2L - zipSize) else unpacked
        val free = minOf(cache.availableBytes, target.availableBytes)
        if (free >= need) return null
        return "Depolamada yeterli boş alan yok (${free / (1024 * 1024)} MB boş, ~${(need + 1048575L) / (1024 * 1024)} MB gerekli)"
    }

    private fun findAllTitleIdFolders(root: File): List<File> {
        val hex16 = Regex("^[0-9a-fA-F]{16}$")
        val result = mutableListOf<File>()
        val queue = ArrayDeque<File>()
        queue.add(root)
        while (queue.isNotEmpty()) {
            val dir = queue.removeFirst()
            dir.listFiles()?.forEach { child ->
                if (child.isDirectory) {
                    val lower = child.name.lowercase(Locale.ROOT)
                    if (lower == "__macosx" || lower == "romfs" || lower == "exefs" || lower == "exefs_patches") {
                        return@forEach
                    }
                    if (hex16.matches(child.name)) {
                        result.add(child)
                    } else {
                        queue.add(child)
                    }
                }
            }
        }
        return result
    }

    private fun findFoldersByName(root: File, folderName: String): List<File> {
        val target = folderName.lowercase(Locale.ROOT)
        val result = mutableListOf<File>()
        val queue = ArrayDeque<File>()
        queue.add(root)
        while (queue.isNotEmpty()) {
            val dir = queue.removeFirst()
            dir.listFiles()?.forEach { child ->
                if (child.isDirectory) {
                    if (child.name.lowercase(Locale.ROOT) == target) {
                        result.add(child)
                    } else {
                        queue.add(child)
                    }
                }
            }
        }
        return result
    }

}
