package com.smartstick.companion.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Build
import android.os.IBinder
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import androidx.core.app.NotificationCompat
import com.smartstick.companion.AppBus
import com.smartstick.companion.R
import com.smartstick.companion.fall.FallDetector
import com.smartstick.companion.fall.ImuBuffer
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch

/**
 * 前台 Service —— 持续后台采集传感器并运行跌倒检测算法
 *
 * 移植说明（v2 M4）：基于 REFERENCE/fall/nfall/android-fall-detector 的
 * FallDetectionService.kt 改写：
 *   - 去掉 Binder / StateFlow 暴露，改为发布到 AppBus（单例事件总线）
 *   - 新增 10s 冷却，避免跌倒后每秒重复触发
 *   - 提供 companion start()/stop() 静态入口
 *
 * 数据流:
 *   TYPE_ACCELEROMETER → SVM → ImuBuffer.addRawAcc()
 *   TYPE_GRAVITY       → g分量 → ImuBuffer.updateGravity()
 *   每1秒 → 取出缓冲区 → FallDetector.computeOptimizedScore() → AppBus.pushFall()
 */
class FallDetectionService : Service(), SensorEventListener {

    companion object {
        const val CHANNEL_ID = "fall_detection_channel"
        const val NOTIFICATION_ID = 1001
        const val CHANNEL_NAME = "跌倒检测"
        private const val TRIGGER_COOLDOWN_MS = 10_000L

        fun start(context: Context) {
            val intent = Intent(context, FallDetectionService::class.java)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                context.startForegroundService(intent)
            } else {
                context.startService(intent)
            }
        }

        fun stop(context: Context) {
            context.stopService(Intent(context, FallDetectionService::class.java))
        }
    }

    private lateinit var sensorManager: SensorManager
    private lateinit var accSensor: Sensor
    private lateinit var gravitySensor: Sensor
    private var vibrator: Vibrator? = null

    private val buffer = ImuBuffer(windowSizeSamples = 250)
    private var analysisJob: Job? = null
    private var lastTriggerAt = 0L

    // 参考姿态 (直立: 重力朝下 z=G)
    private val reference = Triple(0f, 0f, 9.81f)

    override fun onCreate() {
        super.onCreate()
        createNotificationChannel()

        sensorManager = getSystemService(Context.SENSOR_SERVICE) as SensorManager
        accSensor = sensorManager.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)!!
        gravitySensor = sensorManager.getDefaultSensor(Sensor.TYPE_GRAVITY)!!

        vibrator = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val vm = getSystemService(Context.VIBRATOR_MANAGER_SERVICE) as VibratorManager
            vm.defaultVibrator
        } else {
            @Suppress("DEPRECATION")
            getSystemService(Context.VIBRATOR_SERVICE) as Vibrator
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        startForeground(NOTIFICATION_ID, buildNotification())

        sensorManager.registerListener(this, accSensor, SensorManager.SENSOR_DELAY_GAME)
        sensorManager.registerListener(this, gravitySensor, SensorManager.SENSOR_DELAY_GAME)
        AppBus.fallServiceRunning.value = true

        if (analysisJob == null) {
            analysisJob = CoroutineScope(Dispatchers.Default).launch {
                while (isActive) {
                    delay(1000)
                    runAnalysis()
                }
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        analysisJob?.cancel()
        analysisJob = null
        sensorManager.unregisterListener(this)
        AppBus.fallServiceRunning.value = false
        super.onDestroy()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    // ==================== 传感器回调 ====================

    override fun onSensorChanged(event: SensorEvent) {
        when (event.sensor.type) {
            Sensor.TYPE_ACCELEROMETER -> {
                buffer.addRawAcc(
                    event.timestamp,
                    event.values[0], event.values[1], event.values[2]
                )
                AppBus.phoneSvm.value = buffer.latestSvm
            }
            Sensor.TYPE_GRAVITY -> {
                buffer.updateGravity(event.values[0], event.values[1], event.values[2])
            }
        }
        val (rx, ry, rz) = reference
        AppBus.phoneAngle.value = buffer.latestAngle(rx, ry, rz)
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    // ==================== 核心分析 ====================

    private fun runAnalysis() {
        val samples = buffer.getSamples()
        if (samples.size < 15) return

        val threshold = AppBus.fallThreshold.value
        val (isFallDetected, score, components) = FallDetector.computeOptimizedScore(
            samples = samples,
            reference = reference,
            ffThresh = 0.5f,
            impThresh = 2.0f,
            scoreThreshold = threshold
        )
        @Suppress("UNUSED_VARIABLE")
        val detail = components

        AppBus.phoneScore.value = score

        if (isFallDetected) {
            val now = System.currentTimeMillis()
            if (now - lastTriggerAt >= TRIGGER_COOLDOWN_MS) {
                lastTriggerAt = now
                triggerFallAlert(score)
            }
        }
    }

    // ==================== 报警 ====================

    private fun triggerFallAlert(score: Float) {
        // 振动
        vibrator?.vibrate(
            VibrationEffect.createWaveform(
                longArrayOf(0, 300, 200, 300, 200, 500),
                -1 // 不重复
            )
        )

        // 通知
        val notification = NotificationCompat.Builder(this, CHANNEL_ID)
            .setContentTitle("⚠ 检测到可能跌倒!")
            .setContentText("评分: $score (阈值: ${AppBus.fallThreshold.value})")
            .setSmallIcon(R.drawable.ic_notification)
            .setPriority(NotificationCompat.PRIORITY_HIGH)
            .setCategory(NotificationCompat.CATEGORY_ALARM)
            .build()
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        nm.notify(NOTIFICATION_ID, notification)

        // 推给 UI 弹全屏警报
        AppBus.pushFall(AppBus.SOURCE_PHONE, score)
    }

    // ==================== 通知 ====================

    private fun createNotificationChannel() {
        val channel = NotificationChannel(
            CHANNEL_ID, CHANNEL_NAME,
            NotificationManager.IMPORTANCE_LOW
        ).apply {
            description = "跌倒检测后台服务通知"
        }
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        nm.createNotificationChannel(channel)
    }

    private fun buildNotification(): Notification {
        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setContentTitle("跌倒检测运行中")
            .setContentText("正在监测传感器数据...")
            .setSmallIcon(R.drawable.ic_notification)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .setOngoing(true)
            .build()
    }
}
