package com.pocketcam.app.camera

/** Which way the active lens points. Keys are part of the HTTP API. */
enum class Facing(val key: String) {
    BACK("back"),
    FRONT("front");

    companion object {
        fun fromKey(value: String?): Facing? = entries.firstOrNull { it.key == value?.lowercase() }
    }
}

/** A 16:9-leaning quality target. The engine picks the closest JPEG size the camera actually offers. */
enum class Quality(val key: String, val targetWidth: Int, val targetHeight: Int) {
    LOW("low", 640, 480),
    MEDIUM("medium", 1280, 720),
    HIGH("high", 1920, 1080),
    ULTRA("ultra", 3840, 2160);

    companion object {
        fun fromKey(value: String?): Quality? {
            val key = value?.trim()?.lowercase() ?: return null
            return when (key) {
                "4k", "2160p", "uhd" -> ULTRA
                else -> entries.firstOrNull { it.key == key }
            }
        }
    }
}

/** One camera the phone exposes. Multi-lens phones get keys "back", "back_2", ..., "front". */
data class CameraOption(
    val key: String,
    val id: String,
    val facing: Facing,
    val focalLengthMm: Float = 0f,
)

/** One compressed JPEG frame from the camera. */
class Frame(
    val data: ByteArray,
    val seq: Long,
    val timestampMs: Long,
    val width: Int,
    val height: Int,
)

/** Everything the phone UI, notification and HTTP status endpoint need to know. */
data class RuntimeState(
    val running: Boolean = false,
    val cameraReady: Boolean = false,
    val startingCamera: Boolean = false,
    val facing: Facing = Facing.BACK,
    val activeCameraKey: String = "back",
    val cameras: List<CameraOption> = emptyList(),
    val torchAvailable: Boolean = false,
    val torchOn: Boolean = false,
    val maxZoom: Float = 1f,
    /** Normalized 0..1 over the camera's digital zoom range. */
    val zoom: Float = 0f,
    val quality: Quality = Quality.MEDIUM,
    /** Requested stream frame-rate ceiling: 15 (cool), 20 (balanced, default) or 30 (smooth). */
    val fpsLimit: Int = DEFAULT_FPS_LIMIT,
    /** Extra clockwise rotation applied to encoded JPEG frames: 0, 90, 180 or 270. */
    val rotation: Int = 0,
    /** Keeps the phone display awake while the camera is streaming. */
    val keepScreenOn: Boolean = false,
    /** Camera face detection drives AF/AE metering on the largest face when available. */
    val faceAuto: Boolean = true,
    val faceAutoAvailable: Boolean = false,
    val faceCount: Int = 0,
    /** True when this lens has hardware autofocus (the iQOO front lens is fixed focus). */
    val autoFocusAvailable: Boolean = false,
    /** Human-readable Camera2 AF state: off, idle, focusing, focused, not_focused. */
    val afState: String = "off",
    /** Brightness/exposure compensation normalized to -1..1. */
    val brightness: Float = 0f,
    val exposureEv: Float = 0f,
    val exposureMinEv: Float = 0f,
    val exposureMaxEv: Float = 0f,
    /** White-balance preset key, e.g. "auto", "daylight", "cloudy". */
    val lighting: String = "auto",
    val lightingModes: List<String> = emptyList(),
    val frameWidth: Int = 0,
    val frameHeight: Int = 0,
    val fps: Float = 0f,
    val clients: Int = 0,
    val port: Int = DEFAULT_PORT,
    val token: String = "",
    val host: String? = null,
    val error: String? = null,
) {
    val url: String? get() = host?.let { "http://$it:$port" }
    val availableFacings: List<Facing> get() = cameras.map { it.facing }.distinct()
    val canSwitch: Boolean get() = cameras.size > 1
    val zoomRatio: Float get() = 1f + (maxZoom - 1f) * zoom

    companion object {
        const val DEFAULT_PORT = 8080
        const val DEFAULT_FPS_LIMIT = 20
        val FPS_LIMITS = listOf(15, 20, 30)
        val ROTATIONS = listOf(0, 90, 180, 270)
    }
}

/** Result of a remote control action, returned to both the HTTP client and the phone UI. */
data class ControlResult(val ok: Boolean, val message: String)

class CameraInfo(
    val activeKey: String,
    val facing: Facing,
    val cameras: List<CameraOption>,
    val torchAvailable: Boolean,
    val maxZoom: Float,
    val width: Int,
    val height: Int,
    val faceAutoSupported: Boolean,
    val faceAutoEnabled: Boolean,
    val autoFocusAvailable: Boolean,
    val brightness: Float,
    val exposureEv: Float,
    val exposureMinEv: Float,
    val exposureMaxEv: Float,
    val lighting: String,
    val lightingModes: List<String>,
)
