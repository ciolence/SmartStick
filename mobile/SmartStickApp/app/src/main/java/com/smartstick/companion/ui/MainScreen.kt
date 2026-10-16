package com.smartstick.companion.ui

import android.bluetooth.BluetoothDevice
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import com.smartstick.companion.AppBus
import com.smartstick.companion.link.StickLinkManager

/**
 * 单页主界面（M4）：
 *   1. 连接状态 + 手杖链路
 *   2. 遥测卡（P 帧）
 *   3. 操作（C,STOP / C,MUTE / C,CLEAR）
 *   4. 已配对设备（HC-05）
 *   5. 手机跌倒监测（开关 + 阈值 + 评分）
 *   6. 通信日志（可折叠）
 *   7. 全屏跌倒警报对话框
 */
@Composable
fun MainScreen(
    link: StickLinkManager,
    hasBtPermission: Boolean,
    onRequestBtPermission: () -> Unit,
    onStartFallService: () -> Unit
) {
    val connected by link.connected.collectAsState()
    val deviceLabel by link.deviceLabel.collectAsState()
    val tele by link.telemetry.collectAsState()
    val lastEvent by link.lastEvent.collectAsState()
    val lastAck by link.lastAck.collectAsState()
    val logs by link.logLines.collectAsState()

    val fallEvent by AppBus.fallEvent.collectAsState()
    val phoneScore by AppBus.phoneScore.collectAsState()
    val phoneSvm by AppBus.phoneSvm.collectAsState()
    val phoneAngle by AppBus.phoneAngle.collectAsState()
    val threshold by AppBus.fallThreshold.collectAsState()
    val fallRunning by AppBus.fallServiceRunning.collectAsState()

    var refreshTick by mutableIntStateOf(0)
    var showAllLogs by remember { mutableStateOf(false) }

    val bonded = remember(hasBtPermission, refreshTick, connected) {
        if (hasBtPermission) link.bondedDevices() else emptyList()
    }

    // 手机检测到跌倒 → 通知手杖进入 SOS（E 帧同步在固件侧）
    LaunchedEffect(fallEvent?.seq) {
        val ev = fallEvent
        if (ev != null && ev.source == AppBus.SOURCE_PHONE) {
            link.send("C,FALL")
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        HeaderCard(connected, deviceLabel, link.bluetoothEnabled())

        if (!hasBtPermission) {
            PermissionCard(onRequestBtPermission)
        }

        StickStatusCard(tele, lastEvent, lastAck, connected)

        ControlCard(connected, link)

        DevicesCard(
            bonded = bonded,
            connected = connected,
            connectedLabel = deviceLabel,
            onRefresh = { refreshTick += 1 },
            onConnect = { link.connect(it) },
            onDisconnect = { link.disconnect() }
        )

        FallMonitorCard(
            running = fallRunning,
            score = phoneScore,
            svm = phoneSvm,
            angle = phoneAngle,
            threshold = threshold,
            onThresholdChange = { AppBus.fallThreshold.value = it },
            onStart = onStartFallService
        )

        LogCard(logs, showAllLogs) { showAllLogs = !showAllLogs }
    }

    val ev = fallEvent
    if (ev != null) {
        FallAlarmDialog(
            event = ev,
            onImOk = {
                link.send("C,CLEAR")
                AppBus.clearFall()
            }
        )
    }
}

// ==================== 段落 ====================

@Composable
private fun HeaderCard(connected: Boolean, deviceLabel: String, btEnabled: Boolean) {
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Text("SmartStick 智能盲杖", fontSize = 20.sp, fontWeight = FontWeight.Bold)
            Spacer(Modifier.height(6.dp))
            Text(
                when {
                    connected -> "手杖已连接：$deviceLabel"
                    !btEnabled -> "蓝牙未开启"
                    else -> "手杖未连接"
                },
                color = if (connected) Color(0xFF4CAF50) else Color(0xFFFF9800),
                fontSize = 14.sp
            )
        }
    }
}

@Composable
private fun PermissionCard(onRequest: () -> Unit) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = Color(0xFF5D4037))
    ) {
        Row(
            modifier = Modifier.padding(16.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text("需要蓝牙权限才能连接手杖", modifier = Modifier.weight(1f))
            TextButton(onClick = onRequest) { Text("授权") }
        }
    }
}

@Composable
private fun StickStatusCard(
    tele: com.smartstick.companion.link.Protocol.Telemetry?,
    lastEvent: String?,
    lastAck: String?,
    connected: Boolean
) {
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Text("手杖状态（P 帧 1Hz）", fontWeight = FontWeight.Bold)
            Spacer(Modifier.height(8.dp))
            if (tele == null) {
                Text(if (connected) "等待遥测数据..." else "未连接", color = Color.Gray)
            } else {
                KvRow("运行状态", tele.stateName)
                KvRow("超声波 左/右 (cm)", "${tele.uslText} / ${tele.usrText}")
                KvRow("电池", "${tele.lvl}%")
                KvRow("运动", if (tele.mv == 1) "移动" else "静止")
                KvRow("遥测计数", "${tele.ms} ms")
                if (tele.errc != 0) {
                    KvRow("错误码", "0x%X".format(tele.errc), warn = true)
                }
            }
            if (lastEvent != null) {
                Spacer(Modifier.height(4.dp))
                Text("最近事件：$lastEvent", color = Color(0xFFFF9800))
            }
            if (lastAck != null) {
                Text("最近应答：$lastAck", color = Color.Gray, fontSize = 13.sp)
            }
        }
    }
}

@Composable
private fun ControlCard(connected: Boolean, link: StickLinkManager) {
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Text("远程操作（手杖→仅演示闭环内安全命令）", fontWeight = FontWeight.Bold)
            Spacer(Modifier.height(8.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Button(
                    onClick = { link.send("C,STOP") },
                    enabled = connected,
                    modifier = Modifier.weight(1f)
                ) { Text("停止导航") }
                Button(
                    onClick = { link.send("C,MUTE,1") },
                    enabled = connected,
                    modifier = Modifier.weight(1f)
                ) { Text("静音") }
                Button(
                    onClick = { link.send("C,MUTE,0") },
                    enabled = connected,
                    modifier = Modifier.weight(1f)
                ) { Text("取消静音") }
            }
            Spacer(Modifier.height(8.dp))
            OutlinedButton(
                onClick = { link.send("C,CLEAR") },
                enabled = connected,
                modifier = Modifier.fillMaxWidth()
            ) { Text("清除手杖报警（C,CLEAR）") }
        }
    }
}

@Composable
private fun DevicesCard(
    bonded: List<BluetoothDevice>,
    connected: Boolean,
    connectedLabel: String,
    onRefresh: () -> Unit,
    onConnect: (BluetoothDevice) -> Unit,
    onDisconnect: () -> Unit
) {
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("已配对设备（HC-05）", fontWeight = FontWeight.Bold, modifier = Modifier.weight(1f))
                TextButton(onClick = onRefresh) { Text("刷新") }
            }
            if (bonded.isEmpty()) {
                Text("无已配对设备，请先在系统设置中配对 HC-05", color = Color.Gray, fontSize = 14.sp)
            } else {
                bonded.forEach { dev ->
                    val name = try { dev.name ?: dev.address } catch (e: SecurityException) { dev.address }
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(vertical = 4.dp)
                    ) {
                        Column(Modifier.weight(1f)) {
                            Text(name, fontSize = 15.sp)
                            Text(dev.address, color = Color.Gray, fontSize = 12.sp)
                        }
                        if (connected && name == connectedLabel) {
                            OutlinedButton(onClick = onDisconnect) { Text("断开") }
                        } else {
                            Button(onClick = { onConnect(dev) }, enabled = !connected) { Text("连接") }
                        }
                    }
                    HorizontalDivider(color = Color(0x22FFFFFF))
                }
            }
        }
    }
}

@Composable
private fun FallMonitorCard(
    running: Boolean,
    score: Float,
    svm: Float,
    angle: Float,
    threshold: Float,
    onThresholdChange: (Float) -> Unit,
    onStart: () -> Unit
) {
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Text("手机跌倒监测（前台服务）", fontWeight = FontWeight.Bold)
            Spacer(Modifier.height(8.dp))
            if (!running) {
                Button(onClick = onStart, modifier = Modifier.fillMaxWidth()) {
                    Text("启动跌倒检测服务")
                }
            } else {
                KvRow("服务状态", "运行中")
                KvRow("实时 SVM", "%.2f g".format(svm))
                KvRow("实时倾角", "%.0f°".format(angle))
                KvRow("最新评分", "%.1f".format(score))
                Spacer(Modifier.height(8.dp))
                Text("判定阈值：${threshold.toInt()}", fontSize = 14.sp)
                Slider(
                    value = threshold,
                    onValueChange = onThresholdChange,
                    valueRange = 20f..80f,
                    steps = 11
                )
            }
        }
    }
}

@Composable
private fun LogCard(
    logs: List<String>,
    showAll: Boolean,
    onToggle: () -> Unit
) {
    val shown = if (showAll) logs.takeLast(60) else logs.takeLast(8)
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("通信日志", fontWeight = FontWeight.Bold, modifier = Modifier.weight(1f))
                TextButton(onClick = onToggle) { Text(if (showAll) "收起" else "展开") }
            }
            if (shown.isEmpty()) {
                Text("暂无日志", color = Color.Gray)
            } else {
                shown.forEach { line ->
                    Text(
                        line,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 12.sp,
                        color = Color(0xFFB0BEC5)
                    )
                }
            }
        }
    }
}

@Composable
private fun KvRow(label: String, value: String, warn: Boolean = false) {
    Row(modifier = Modifier.padding(vertical = 2.dp)) {
        Text(label, color = Color.Gray, fontSize = 14.sp, modifier = Modifier.width(160.dp))
        Text(
            value,
            fontSize = 14.sp,
            fontWeight = FontWeight.Medium,
            color = if (warn) Color(0xFFFF5252) else MaterialTheme.colorScheme.onSurface
        )
    }
}

// ==================== 跌倒警报对话框 ====================

@Composable
private fun FallAlarmDialog(
    event: AppBus.FallEvent,
    onImOk: () -> Unit
) {
    Dialog(
        onDismissRequest = { /* 必须显式操作 */ },
        properties = DialogProperties(
            usePlatformDefaultWidth = false,
            dismissOnBackPress = false,
            dismissOnClickOutside = false
        )
    ) {
        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(Color(0xFFB00020))
                .padding(24.dp),
            contentAlignment = Alignment.Center
        ) {
            Column(
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(16.dp)
            ) {
                Text(
                    "⚠ 检测到可能跌倒",
                    fontSize = 30.sp,
                    fontWeight = FontWeight.Bold,
                    color = Color.White
                )
                Text(
                    if (event.source == AppBus.SOURCE_PHONE) "来源：手机姿态检测" else "来源：手杖上报",
                    fontSize = 18.sp,
                    color = Color.White
                )
                if (event.score > 0f) {
                    Text(
                        "评分：%.1f（阈值 ${AppBus.fallThreshold.value.toInt()}）".format(event.score),
                        fontSize = 16.sp,
                        color = Color.White
                    )
                }
                Spacer(Modifier.height(24.dp))
                Button(
                    onClick = onImOk,
                    colors = ButtonDefaults.buttonColors(
                        containerColor = Color.White,
                        contentColor = Color(0xFFB00020)
                    ),
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(60.dp)
                ) {
                    Text("我没事（清除报警）", fontSize = 20.sp, fontWeight = FontWeight.Bold)
                }
                OutlinedButton(
                    onClick = { },
                    enabled = false,
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(52.dp)
                ) {
                    Text("发送求助（占位，未实现）", color = Color.White)
                }
            }
        }
    }
}
