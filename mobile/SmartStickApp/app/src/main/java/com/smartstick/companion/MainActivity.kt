package com.smartstick.companion

import android.Manifest
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import com.smartstick.companion.link.StickLinkManager
import com.smartstick.companion.service.FallDetectionService
import com.smartstick.companion.ui.MainScreen
import com.smartstick.companion.ui.theme.SmartStickTheme

class MainActivity : ComponentActivity() {

    private lateinit var link: StickLinkManager
    private var hasBtPermission by mutableStateOf(false)

    private val btPermLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            hasBtPermission = granted
        }

    private val notifPermLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { _ ->
            // 无论后台通知是否授权，跌倒检测本体均可运行
            FallDetectionService.start(this)
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        link = StickLinkManager(applicationContext)
        refreshPermissions()

        setContent {
            SmartStickTheme {
                MainScreen(
                    link = link,
                    hasBtPermission = hasBtPermission,
                    onRequestBtPermission = { requestBtPermission() },
                    onStartFallService = { startFallService() }
                )
            }
        }
    }

    override fun onResume() {
        super.onResume()
        refreshPermissions()
    }

    private fun refreshPermissions() {
        hasBtPermission = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) ==
                PackageManager.PERMISSION_GRANTED
        } else {
            true
        }
    }

    private fun requestBtPermission() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            btPermLauncher.launch(Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            hasBtPermission = true
        }
    }

    private fun startFallService() {
        if (Build.VERSION.SDK_INT >= 33 &&
            ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            notifPermLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
        } else {
            FallDetectionService.start(this)
        }
    }
}
