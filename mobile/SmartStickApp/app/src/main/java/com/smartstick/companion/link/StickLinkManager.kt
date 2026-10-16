package com.smartstick.companion.link

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothSocket
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import androidx.core.content.ContextCompat
import com.smartstick.companion.AppBus
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.io.BufferedReader
import java.io.InputStreamReader
import java.io.OutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.UUID

/**
 * 手杖 SPP 链路管理（HC-05 经典蓝牙串口）
 *
 *   - connect(device): 连接 + 启动读取循环 + 启动 3s 心跳（C,HB）
 *   - 收到整行 → Protocol.parse → 分发到 StateFlow / AppBus
 *   - E,FALL → AppBus.pushFall(SOURCE_STICK)
 *   - send("C,STOP") 发送命令
 */
@SuppressLint("MissingPermission")
class StickLinkManager(private val context: Context) {

    companion object {
        val SPP_UUID: UUID = UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")
        private const val HB_PERIOD_MS = 3000L
        private const val MAX_LOG = 200
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    val connected = MutableStateFlow(false)
    val deviceLabel = MutableStateFlow("")
    val telemetry = MutableStateFlow<Protocol.Telemetry?>(null)
    val lastEvent = MutableStateFlow<String?>(null)
    val lastAck = MutableStateFlow<String?>(null)
    val logLines = MutableStateFlow<List<String>>(emptyList())

    private var socket: BluetoothSocket? = null
    private var output: OutputStream? = null
    private var readJob: Job? = null
    private var hbJob: Job? = null

    // ==================== 权限 ====================

    fun hasPermission(): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return true
        return ContextCompat.checkSelfPermission(
            context, android.Manifest.permission.BLUETOOTH_CONNECT
        ) == PackageManager.PERMISSION_GRANTED
    }

    // ==================== 已配对设备 ====================

    fun bondedDevices(): List<BluetoothDevice> {
        if (!hasPermission()) return emptyList()
        val adapter = (context.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager)?.adapter
            ?: return emptyList()
        if (!adapter.isEnabled) return emptyList()
        return try {
            adapter.bondedDevices.toList()
        } catch (e: SecurityException) {
            emptyList()
        }
    }

    fun bluetoothEnabled(): Boolean {
        if (!hasPermission()) return false
        val adapter = (context.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager)?.adapter
            ?: return false
        return adapter.isEnabled
    }

    // ==================== 连接 / 断开 ====================

    fun connect(device: BluetoothDevice) {
        disconnect()
        log("连接 ${safeName(device)} ...")
        scope.launch {
            try {
                val sock = device.createRfcommSocketToServiceRecord(SPP_UUID)
                sock.connect()
                socket = sock
                output = sock.outputStream
                val label = safeName(sock.remoteDevice)
                deviceLabel.value = label
                connected.value = true
                log("已连接 $label")
                startReadLoop(sock)
                startHeartbeat()
            } catch (e: Exception) {
                log("连接失败: ${e.message}")
                connected.value = false
                try { socket?.close() } catch (_: Exception) { }
                socket = null
                output = null
            }
        }
    }

    fun disconnect() {
        readJob?.cancel()
        hbJob?.cancel()
        readJob = null
        hbJob = null
        try { socket?.close() } catch (_: Exception) { }
        socket = null
        output = null
        if (connected.value) log("已断开")
        connected.value = false
    }

    private fun safeName(device: BluetoothDevice): String = try {
        device.name ?: device.address ?: "未知设备"
    } catch (e: SecurityException) {
        "未知设备"
    }

    // ==================== 读取循环 / 心跳 ====================

    private fun startReadLoop(sock: BluetoothSocket) {
        readJob = scope.launch {
            try {
                val reader = BufferedReader(InputStreamReader(sock.inputStream))
                while (isActive) {
                    val line = reader.readLine() ?: break
                    handleLine(line)
                }
            } catch (e: Exception) {
                if (isActive) log("读取中断: ${e.message}")
            }
            connected.value = false
        }
    }

    private fun startHeartbeat() {
        hbJob = scope.launch {
            while (isActive && connected.value) {
                send("C,HB")
                delay(HB_PERIOD_MS)
            }
        }
    }

    private fun handleLine(line: String) {
        log("<- $line")
        when (val msg = Protocol.parse(line)) {
            is Protocol.Telemetry -> telemetry.value = msg
            is Protocol.Ack -> lastAck.value =
                "${msg.cmd} ${if (msg.ok) "OK" else "ERR ${msg.code}"}"
            is Protocol.StickEvent -> {
                lastEvent.value = msg.name
                if (msg.name == "FALL") {
                    AppBus.pushFall(AppBus.SOURCE_STICK, 0f)
                }
            }
            else -> Unit
        }
    }

    // ==================== 发送 ====================

    fun send(text: String): Boolean {
        val outs = output ?: return false
        return try {
            outs.write((text + "\r\n").toByteArray())
            outs.flush()
            log("-> $text")
            true
        } catch (e: Exception) {
            log("发送失败: ${e.message}")
            false
        }
    }

    // ==================== 日志 ====================

    private fun log(s: String) {
        val ts = SimpleDateFormat("HH:mm:ss", Locale.getDefault()).format(Date())
        logLines.value = (logLines.value + "[$ts] $s").takeLast(MAX_LOG)
    }
}
