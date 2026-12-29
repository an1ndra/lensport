package com.pocketcam.app

import android.Manifest
import android.content.ActivityNotFoundException
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.ActivityResultLauncher
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.pocketcam.app.camera.Quality
import com.pocketcam.app.service.CameraRuntime
import com.pocketcam.app.service.CameraService
import com.pocketcam.app.ui.MainViewModel
import com.pocketcam.app.ui.PocketCamScreen
import com.pocketcam.app.ui.theme.PocketCamTheme

class MainActivity : ComponentActivity() {
    private val viewModel: MainViewModel by viewModels()

    private var hasCameraPermission by mutableStateOf(false)
    private var permissionDenied by mutableStateOf(false)
    private lateinit var permissionLauncher: ActivityResultLauncher<Array<String>>

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        CameraRuntime.init(applicationContext)
        hasCameraPermission = hasCameraPermission()

        // Debug-only automation hook for apksim/CI, where tapping Compose UI is not available:
        //   adb shell am start -n com.pocketcam.app/.MainActivity --ez pocketcam.autostart true
        if (BuildConfig.DEBUG && intent?.getBooleanExtra(EXTRA_DEBUG_AUTOSTART, false) == true &&
            hasCameraPermission
        ) {
            CameraService.start(this)
        }

        permissionLauncher = registerForActivityResult(
            ActivityResultContracts.RequestMultiplePermissions(),
        ) { result ->
            val cameraGranted = result[Manifest.permission.CAMERA] == true || hasCameraPermission()
            hasCameraPermission = cameraGranted
            permissionDenied = !cameraGranted
            if (cameraGranted) {
                CameraService.start(this)
            }
        }

        setContent {
            val state by viewModel.state.collectAsStateWithLifecycle()
            val keepScreenOn = state.keepScreenOn && state.running
            SideEffect {
                if (keepScreenOn) {
                    window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                } else {
                    window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                }
            }
            PocketCamTheme {
                PocketCamScreen(
                    state = state,
                    frames = viewModel.frames,
                    hasCameraPermission = hasCameraPermission,
                    permissionDenied = permissionDenied,
                    onStart = ::startCameraWithPermissions,
                    onStop = { CameraService.stopNow(this) },
                    onRetry = { CameraRuntime.retryCamera() },
                    onSelectCamera = { key: String -> CameraRuntime.setCameraKey(key) },
                    onTorchChange = { on: Boolean -> CameraRuntime.setTorch(on) },
                    onQualityChange = { quality: Quality -> CameraRuntime.setQuality(quality) },
                    onFpsLimitChange = { limit: Int -> CameraRuntime.setFpsLimit(limit) },
                    onRotationChange = { degrees: Int -> CameraRuntime.setRotation(degrees) },
                    onFaceAutoChange = { enabled: Boolean -> CameraRuntime.setFaceAuto(enabled) },
                    onFocusNow = { CameraRuntime.triggerFocus() },
                    onLightingChange = { key: String -> CameraRuntime.setLighting(key) },
                    onBrightnessChange = { value: Float -> CameraRuntime.setBrightness(value) },
                    onKeepScreenOnChange = { enabled: Boolean -> CameraRuntime.setKeepScreenOn(enabled) },
                    onZoomChange = { zoom: Float -> CameraRuntime.setZoom(zoom) },
                    onOpenSettings = ::openAppSettings,
                )
            }
        }
    }

    override fun onResume() {
        super.onResume()
        hasCameraPermission = hasCameraPermission()
        if (hasCameraPermission) permissionDenied = false
        viewModel.refreshNetwork()
    }

    private fun hasCameraPermission(): Boolean =
        ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) ==
            PackageManager.PERMISSION_GRANTED

    private fun notificationsGranted(): Boolean =
        Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU ||
            ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) ==
            PackageManager.PERMISSION_GRANTED

    private fun startCameraWithPermissions() {
        if (hasCameraPermission) {
            if (!notificationsGranted()) {
                permissionLauncher.launch(arrayOf(Manifest.permission.POST_NOTIFICATIONS))
            } else {
                CameraService.start(this)
            }
            return
        }
        val permissions = mutableListOf(Manifest.permission.CAMERA)
        if (!notificationsGranted()) permissions += Manifest.permission.POST_NOTIFICATIONS
        permissionLauncher.launch(permissions.toTypedArray())
    }

    private fun openAppSettings() {
        try {
            startActivity(
                Intent(
                    Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                    Uri.fromParts("package", packageName, null),
                ),
            )
        } catch (_: ActivityNotFoundException) {
            // Nothing else to open on this device; the system permission dialog remains available.
        }
    }

    private companion object {
        const val EXTRA_DEBUG_AUTOSTART = "pocketcam.autostart"
    }
}
