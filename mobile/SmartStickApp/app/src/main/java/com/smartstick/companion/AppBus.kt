package com.smartstick.companion

import kotlinx.coroutines.flow.MutableStateFlow

/**
 * 应用内事件总线（单例）
 *
 * 跌倒服务 → UI 的通信桥梁：
 *   - 服务检测到跌倒 → pushFall() → UI 弹全屏警报
 *   - UI 点"我没事" → clearFall()，若来源为手机则同时向手杖发 C,CLEAR
 *   - 手杖上报 E,FALL → StickLinkManager 解析后 pushFall(SOURCE_STICK)
 */
object AppBus {

    const val SOURCE_PHONE = "phone"
    const val SOURCE_STICK = "stick"

    data class FallEvent(
        val seq: Long,
        val source: String,
        val score: Float
    )

    val fallEvent = MutableStateFlow<FallEvent?>(null)
    private var seqCounter = 0L

    @Synchronized
    fun pushFall(source: String, score: Float) {
        seqCounter += 1
        fallEvent.value = FallEvent(seqCounter, source, score)
    }

    fun clearFall() {
        fallEvent.value = null
    }

    // ---- 手机侧跌倒检测实时数据（服务 → UI） ----
    val phoneScore = MutableStateFlow(0f)
    val phoneSvm = MutableStateFlow(1f)
    val phoneAngle = MutableStateFlow(0f)

    /** 跌倒判定阈值（UI 可调，默认 40） */
    val fallThreshold = MutableStateFlow(40f)

    /** 跌倒检测服务运行状态 */
    val fallServiceRunning = MutableStateFlow(false)
}
