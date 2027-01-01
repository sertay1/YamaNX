package com.example.yamanx.data

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

data class Patch(
    val name: String,
    val titleId: String,
    val url: String,
    val yapimci: String,
    val patchVersion: String,
    var size: String,
    var originalIndex: Int = 0,
    var sizeBytes: Long = 0L,
    val description: String = "",
    val hdCoverUrl: String? = null,
    val sha256: String = ""
) {
    var isInstalled by mutableStateOf(false)
    var gameInstalled by mutableStateOf(false)
    var isFavorited by mutableStateOf(false)
    var ratingAvg by mutableStateOf(0.0)
    var ratingCount by mutableStateOf(0)

    val normalizedName: String
        get() = name.lowercase()
}

/** Yöneticinin yamaya yazdığı güncelleme notu */
data class UpdateNote(val version: String, val ts: Long, val text: String)

data class PatchReview(
    val uid: String,
    val name: String,
    val text: String,
    val stars: Int,
    val ts: Long,
    val isStaff: Boolean
)
