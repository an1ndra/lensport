package com.pocketcam.app.service

import android.Manifest
import android.annotation.SuppressLint
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat
import com.pocketcam.app.MainActivity
import com.pocketcam.app.R
import com.pocketcam.app.camera.RuntimeState
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.collect
import kotlinx.coroutines.launch

/**
 * Keeps the camera + HTTP server alive while the screen is off or another app is in front.
 * It is a foreground service of type "camera", so Android shows an ongoing notification.
 */
class CameraService : Service() {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private var notificationJob: Job? = null
    private lateinit var notificationManager: NotificationManager
    private var wakeLock: PowerManager.WakeLock? = null

    override fun onCreate() {
        super.onCreate()
        CameraRuntime.init(applicationContext)
        notificationManager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        createNotificationChannel()
        @Suppress("WakelockTimeout") // Held only while the foreground service exists; released in onDestroy.
        val lock = (getSystemService(Context.POWER_SERVICE) as PowerManager)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "PocketCam:stream")
        lock.setReferenceCounted(false)
        lock.acquire()
        wakeLock = lock
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopStreaming()
                return START_NOT_STICKY
            }
            ACTION_SWITCH -> {
                if (CameraRuntime.state.value.running) CameraRuntime.switchCamera()
                return START_NOT_STICKY
            }
        }

        if (ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            CameraRuntime.reportStartError(getString(R.string.error_camera_permission))
            stopSelf()
            return START_NOT_STICKY
        }

        // Camera FGS type exists from Android 11 (API 30); older releases pass 0.
        val foregroundType = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA
        } else {
            0
        }
        try {
            ServiceCompat.startForeground(
                this,
                NOTIFICATION_ID,
                buildNotification(CameraRuntime.state.value),
                foregroundType,
            )
        } catch (e: Exception) {
            CameraRuntime.reportStartError(getString(R.string.error_server, e.message ?: "foreground service"))
            stopSelf()
            return START_NOT_STICKY
        }

        if (!CameraRuntime.start()) {
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
            return START_NOT_STICKY
        }

        if (notificationJob == null) {
            notificationJob = scope.launch {
                var lastTitle: String? = null
                var lastText: String? = null
                CameraRuntime.state.collect { state ->
                    if (!state.running) return@collect
                    val (title, text) = notificationContent(state)
                    if (title != lastTitle || text != lastText) {
                        lastTitle = title
                        lastText = text
                        notificationManager.notify(NOTIFICATION_ID, buildNotification(state))
                    }
                }
            }
        }
        return START_NOT_STICKY
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        notificationJob?.cancel()
        notificationJob = null
        CameraRuntime.release()
        scope.cancel()
        runCatching { wakeLock?.release() }
        wakeLock = null
        super.onDestroy()
    }

    private fun stopStreaming() {
        CameraRuntime.release()
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    private fun createNotificationChannel() {
        val channel = NotificationChannel(
            CHANNEL_ID,
            getString(R.string.notification_channel_name),
            NotificationManager.IMPORTANCE_LOW,
        ).apply {
            description = getString(R.string.notification_channel_description)
            setShowBadge(false)
            lockscreenVisibility = Notification.VISIBILITY_PRIVATE
            enableVibration(false)
            setSound(null, null)
        }
        notificationManager.createNotificationChannel(channel)
    }

    private fun notificationContent(state: RuntimeState): Pair<String, String> {
        val title = when {
            state.error != null -> getString(R.string.notification_title_error)
            !state.running || state.startingCamera || !state.cameraReady ->
                getString(R.string.notification_title_starting)
            else -> getString(R.string.notification_title_live)
        }
        val text = if (state.error != null) {
            getString(R.string.notification_error_text, state.error)
        } else {
            val address = state.url ?: getString(R.string.address_unavailable)
            val base = getString(R.string.notification_text, address, state.token)
            if (state.running && state.clients > 0) {
                "$base · ${getString(R.string.notification_clients, state.clients)}"
            } else {
                base
            }
        }
        return title to text
    }

    private fun buildNotification(state: RuntimeState): Notification {
        val (title, text) = notificationContent(state)
        val contentIntent = PendingIntent.getActivity(
            this,
            0,
            Intent(this, MainActivity::class.java).apply {
                flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
            },
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val switchIntent = PendingIntent.getService(
            this,
            1,
            Intent(this, CameraService::class.java).setAction(ACTION_SWITCH),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val stopIntent = PendingIntent.getService(
            this,
            2,
            Intent(this, CameraService::class.java).setAction(ACTION_STOP),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_stat_videocam)
            .setContentTitle(title)
            .setContentText(text)
            .setStyle(NotificationCompat.BigTextStyle().bigText(text))
            .setContentIntent(contentIntent)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setSilent(true)
            .setCategory(NotificationCompat.CATEGORY_SERVICE)
            .setForegroundServiceBehavior(NotificationCompat.FOREGROUND_SERVICE_IMMEDIATE)
            .setVisibility(NotificationCompat.VISIBILITY_PRIVATE)
            .addAction(R.drawable.ic_stat_videocam, getString(R.string.notification_switch), switchIntent)
            .addAction(R.drawable.ic_stat_videocam, getString(R.string.notification_stop), stopIntent)
            .build()
    }

    companion object {
        private const val CHANNEL_ID = "pocketcam_streaming"
        private const val NOTIFICATION_ID = 4101
        private const val ACTION_START = "com.pocketcam.app.action.START"
        private const val ACTION_STOP = "com.pocketcam.app.action.STOP"
        private const val ACTION_SWITCH = "com.pocketcam.app.action.SWITCH"

        fun start(context: Context) {
            val intent = Intent(context, CameraService::class.java).setAction(ACTION_START)
            ContextCompat.startForegroundService(context, intent)
        }

        /** Stops immediately from the UI, without waiting for a service round trip. */
        fun stopNow(context: Context) {
            CameraRuntime.release()
            context.stopService(Intent(context, CameraService::class.java))
        }
    }
}
