package com.pocketcam.app.service

import android.content.Context
import android.content.SharedPreferences
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.os.Build
import com.pocketcam.app.R
import com.pocketcam.app.camera.CameraEngine
import com.pocketcam.app.camera.CameraInfo
import com.pocketcam.app.camera.CameraOption
import com.pocketcam.app.camera.ControlResult
import com.pocketcam.app.camera.Facing
import com.pocketcam.app.camera.Frame
import com.pocketcam.app.camera.Quality
import com.pocketcam.app.camera.RuntimeState
import com.pocketcam.app.server.CameraHttpServer
import com.pocketcam.app.server.DiscoveryResponder
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import org.json.JSONArray
import org.json.JSONObject
import java.net.Inet4Address
import java.net.NetworkInterface
import java.security.SecureRandom
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Process-wide camera session. A foreground service keeps the process alive; the phone UI and the
 * embedded HTTP server both talk to this single object, so they always agree on the camera state.
 */
object CameraRuntime {
    private const val PREFS = "pocketcam"
    private const val KEY_TOKEN = "token"
    private const val KEY_QUALITY = "quality"
    private const val KEY_FPS_LIMIT = "fps_limit"
    private const val KEY_ROTATION = "rotation"
    private const val KEY_DISCOVERY_ID = "discovery_id"
    private const val KEY_FACE_AUTO = "face_auto"
    private const val KEY_KEEP_SCREEN_ON = "keep_screen_on"
    private const val TOKEN_LENGTH = 6
    private const val TOKEN_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"

    private lateinit var appContext: Context
    private lateinit var prefs: SharedPreferences
    private var initialized = false

    private val _state = MutableStateFlow(RuntimeState())
    val state: StateFlow<RuntimeState> = _state.asStateFlow()

    private val _frames = MutableStateFlow<Frame?>(null)
    val frames: StateFlow<Frame?> = _frames.asStateFlow()

    private var engine: CameraEngine? = null
    private var server: CameraHttpServer? = null
    private var discoveryResponder: DiscoveryResponder? = null
    private var discoveryId: String = ""
    private var networkCallback: ConnectivityManager.NetworkCallback? = null

    private val frameTimes = ArrayDeque<Long>()
    private var publishedFps = 0f
    private var lastFpsAt = 0L
    @Volatile
    private var lastFrameWallMs = 0L

    fun init(context: Context) {
        if (initialized) return
        appContext = context.applicationContext
        prefs = appContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val savedQuality = Quality.fromKey(prefs.getString(KEY_QUALITY, null)) ?: Quality.HIGH
        val savedFpsLimit = prefs.getInt(KEY_FPS_LIMIT, RuntimeState.DEFAULT_FPS_LIMIT)
            .takeIf { it in RuntimeState.FPS_LIMITS } ?: RuntimeState.DEFAULT_FPS_LIMIT
        val savedRotation = prefs.getInt(KEY_ROTATION, 0)
            .takeIf { it in RuntimeState.ROTATIONS } ?: 0
        val savedFaceAuto = prefs.getBoolean(KEY_FACE_AUTO, true)
        val savedKeepScreenOn = prefs.getBoolean(KEY_KEEP_SCREEN_ON, false)
        val savedToken = prefs.getString(KEY_TOKEN, null)
            ?.takeIf { it.length == TOKEN_LENGTH && it.all { c -> c in TOKEN_ALPHABET } }
            ?: generateToken().also { prefs.edit().putString(KEY_TOKEN, it).apply() }
        discoveryId = prefs.getString(KEY_DISCOVERY_ID, null)
            ?.takeIf { it.isNotBlank() }
            ?: generateDiscoveryId().also { prefs.edit().putString(KEY_DISCOVERY_ID, it).apply() }
        _state.value = RuntimeState(
            token = savedToken,
            quality = savedQuality,
            fpsLimit = savedFpsLimit,
            rotation = savedRotation,
            faceAuto = savedFaceAuto,
            keepScreenOn = savedKeepScreenOn,
            host = localIpv4(),
        )
        initialized = true
    }

    /**
     * Starts the HTTP server and opens the initial camera. Called by CameraService on the main
     * thread. Returns false if the server could not bind; the error is left in [state].
     */
    @Synchronized
    fun start(): Boolean {
        check(initialized) { "CameraRuntime.init() was not called" }
        if (_state.value.running) return true
        val current = _state.value
        _state.update {
            it.copy(
                error = null,
                clients = 0,
                fps = 0f,
                cameraReady = false,
                startingCamera = true,
                cameras = emptyList(),
                activeCameraKey = "back",
                frameWidth = 0,
                frameHeight = 0,
                torchOn = false,
                torchAvailable = false,
                zoom = 0f,
                maxZoom = 1f,
                facing = Facing.BACK,
                faceCount = 0,
                faceAutoAvailable = false,
                autoFocusAvailable = false,
                afState = "off",
                brightness = 0f,
                exposureEv = 0f,
                exposureMinEv = 0f,
                exposureMaxEv = 0f,
                lighting = "auto",
                lightingModes = emptyList(),
                host = localIpv4(),
            )
        }

        val newServer = CameraHttpServer(
            preferredPort = RuntimeState.DEFAULT_PORT,
            tokenProvider = { _state.value.token },
            frameProvider = { _frames.value },
            statusProvider = { statusJson() },
            controlHandler = { action, value -> handleControl(action, value) },
            clientListener = { count ->
                _state.update { if (it.running) it.copy(clients = count) else it }
            },
        )
        val boundPort = try {
            newServer.start()
        } catch (e: Exception) {
            _state.update {
                it.copy(
                    startingCamera = false,
                    error = appContext.getString(
                        R.string.error_server,
                        e.message ?: e.javaClass.simpleName,
                    ),
                )
            }
            return false
        }

        val listener = EngineListener()
        val newEngine = CameraEngine(
            context = appContext,
            listener = listener,
            initialFacing = Facing.BACK,
            initialQuality = current.quality,
            initialFpsLimit = current.fpsLimit,
            initialRotation = current.rotation,
            initialFaceAuto = current.faceAuto,
        )
        listener.owner = newEngine
        server = newServer
        engine = newEngine
        _frames.value = null
        clearFps()
        _state.update { it.copy(running = true, port = boundPort) }
        val responder = DiscoveryResponder(
            portProvider = { _state.value.port },
            nameProvider = { Build.MODEL ?: "Android phone" },
            instanceId = discoveryId,
        )
        discoveryResponder = responder
        responder.start()
        registerNetworkCallback()
        newEngine.start()
        return true
    }

    /**
     * Stops the camera, server and network callback. Safe to call more than once and from either
     * the Activity or the Service. A start-up error on an idle runtime is preserved so the UI can
     * still show why the last start failed.
     */
    @Synchronized
    fun release() {
        if (!initialized) return
        val hadSession = _state.value.running || engine != null || server != null
        unregisterNetworkCallback()
        val oldResponder = discoveryResponder
        discoveryResponder = null
        runCatching { oldResponder?.stop() }
        val oldEngine = engine
        engine = null
        runCatching { oldEngine?.release() }
        val oldServer = server
        server = null
        runCatching { oldServer?.stop() }
        _frames.value = null
        clearFps()
        if (hadSession) {
            _state.update {
                it.copy(
                    running = false,
                    cameraReady = false,
                    startingCamera = false,
                    clients = 0,
                    fps = 0f,
                    frameWidth = 0,
                    frameHeight = 0,
                    torchOn = false,
                    torchAvailable = false,
                    zoom = 0f,
                    maxZoom = 1f,
                    facing = Facing.BACK,
                    cameras = emptyList(),
                    activeCameraKey = "back",
                    faceCount = 0,
                    faceAutoAvailable = false,
                    brightness = 0f,
                    exposureEv = 0f,
                    exposureMinEv = 0f,
                    exposureMaxEv = 0f,
                    lighting = "auto",
                    lightingModes = emptyList(),
                    error = null,
                    host = localIpv4(),
                    port = RuntimeState.DEFAULT_PORT,
                )
            }
        } else {
            refreshNetwork()
        }
    }

    /** Records a start-up failure that happened before the runtime could take over. */
    fun reportStartError(message: String) {
        _state.update {
            if (it.running) it
            else it.copy(startingCamera = false, cameraReady = false, error = message)
        }
    }

    fun refreshNetwork() {
        if (!initialized) return
        val host = localIpv4()
        if (host != _state.value.host) {
            _state.update { it.copy(host = host) }
        }
    }

    fun retryCamera() {
        val current = _state.value
        if (!current.running) return
        _state.update {
            it.copy(
                cameraReady = false,
                startingCamera = true,
                torchOn = false,
                zoom = 0f,
                error = null,
                fps = 0f,
            )
        }
        engine?.retry()
    }

    fun switchCamera(): ControlResult {
        val current = _state.value
        if (!current.running) return ControlResult(false, "Camera is not running.")
        val options = current.cameras
        if (options.size <= 1) return ControlResult(false, "Only one camera is available.")
        val index = options.indexOfFirst { it.key == current.activeCameraKey }.coerceAtLeast(0)
        val next = options[(index + 1) % options.size]
        return setCameraKey(next.key)
    }

    /** Selects one of the cameras listed in /status, e.g. "back", "back_2", "front". */
    fun setCameraKey(key: String): ControlResult {
        val current = _state.value
        if (!current.running) return ControlResult(false, "Camera is not running.")
        val option = current.cameras.firstOrNull { it.key == key }
            ?: current.cameras.firstOrNull { it.id == key }
            ?: return ControlResult(
                false,
                "Camera \"$key\" is not available. Available: " +
                    current.cameras.joinToString { it.key }.ifEmpty { "none yet, try retry" } + ".",
            )
        if (option.key == current.activeCameraKey) {
            if (current.cameraReady) {
                return ControlResult(true, "Already using the ${option.key} camera.")
            }
            retryCamera()
            return ControlResult(true, "Retrying the ${option.key} camera.")
        }
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        _state.update {
            it.copy(
                activeCameraKey = option.key,
                facing = option.facing,
                cameraReady = false,
                startingCamera = true,
                torchOn = false,
                zoom = 0f,
                error = null,
            )
        }
        activeEngine.setCamera(option.key)
        return ControlResult(true, "Switching to the ${option.key} camera.")
    }

    /** Backwards-compatible alias for the primary camera in each direction. */
    fun setCamera(target: Facing): ControlResult =
        setCameraKey(if (target == Facing.FRONT) "front" else "back")

    /** Keeps the phone display awake while streaming (persisted preference). */
    fun setKeepScreenOn(enabled: Boolean): ControlResult {
        prefs.edit().putBoolean(KEY_KEEP_SCREEN_ON, enabled).apply()
        _state.update { it.copy(keepScreenOn = enabled) }
        return ControlResult(true, "Keep screen on ${if (enabled) "enabled" else "disabled"}.")
    }

    fun setTorch(on: Boolean): ControlResult {
        val current = _state.value
        if (!current.running || !current.cameraReady) {
            return ControlResult(false, "Camera is not ready.")
        }
        if (!current.torchAvailable) {
            return ControlResult(false, appContext.getString(R.string.error_torch_unavailable))
        }
        if (current.torchOn == on) {
            return ControlResult(true, "Torch is already ${if (on) "on" else "off"}.")
        }
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        _state.update { it.copy(torchOn = on) }
        activeEngine.setTorch(on)
        return ControlResult(true, "Torch ${if (on) "on" else "off"}.")
    }

    fun setZoom(normalized: Float): ControlResult {
        val current = _state.value
        if (!current.running || !current.cameraReady) {
            return ControlResult(false, "Camera is not ready.")
        }
        if (!normalized.isFinite()) return ControlResult(false, "Zoom must be a number from 0 to 1.")
        if (current.maxZoom <= 1.001f) {
            return ControlResult(false, appContext.getString(R.string.zoom_unavailable))
        }
        val clamped = normalized.coerceIn(0f, 1f)
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        _state.update { it.copy(zoom = clamped) }
        activeEngine.setZoom(clamped)
        val ratio = 1f + (current.maxZoom - 1f) * clamped
        return ControlResult(true, String.format(Locale.US, "Zoom set to %.1f×.", ratio))
    }

    fun setQuality(quality: Quality): ControlResult {
        val current = _state.value
        prefs.edit().putString(KEY_QUALITY, quality.key).apply()
        if (!current.running) {
            _state.update { it.copy(quality = quality) }
            return ControlResult(true, "Quality set to ${quality.key}.")
        }
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        _state.update {
            it.copy(
                quality = quality,
                cameraReady = false,
                startingCamera = true,
                torchOn = false,
                zoom = 0f,
                error = null,
            )
        }
        activeEngine.setQuality(quality)
        return ControlResult(true, "Switching quality to ${quality.key}.")
    }

    /**
     * Caps camera capture and stream frame rate at 15 (cool), 20 (balanced, default) or 30 (smooth).
     * Lowering this cuts camera HAL/JPEG load, Wi-Fi/USB traffic and heat on the phone.
     */
    fun setFpsLimit(limit: Int): ControlResult {
        val current = _state.value
        if (limit !in RuntimeState.FPS_LIMITS) {
            return ControlResult(false, "Use fps=15, 20 or 30.")
        }
        prefs.edit().putInt(KEY_FPS_LIMIT, limit).apply()
        if (!current.running) {
            _state.update { it.copy(fpsLimit = limit) }
            return ControlResult(true, "Frame rate limit set to $limit fps.")
        }
        if (limit == current.fpsLimit) {
            if (current.cameraReady) {
                return ControlResult(true, "Frame rate is already limited to $limit fps.")
            }
            retryCamera()
            return ControlResult(true, "Retrying the camera at $limit fps.")
        }
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        _state.update {
            it.copy(
                fpsLimit = limit,
                cameraReady = false,
                startingCamera = true,
                torchOn = false,
                zoom = 0f,
                error = null,
                fps = 0f,
            )
        }
        activeEngine.setFpsLimit(limit)
        return ControlResult(true, "Frame rate limit set to $limit fps.")
    }

    /** Rotates encoded JPEG frames clockwise by 0, 90, 180 or 270 degrees. */
    fun setRotation(degrees: Int): ControlResult {
        if (degrees !in RuntimeState.ROTATIONS) {
            return ControlResult(false, "Use rotate=0, 90, 180 or 270.")
        }
        val current = _state.value
        prefs.edit().putInt(KEY_ROTATION, degrees).apply()
        if (!current.running) {
            _state.update { it.copy(rotation = degrees) }
            return ControlResult(true, "Rotation set to $degrees degrees.")
        }
        if (degrees == current.rotation) {
            if (current.cameraReady) {
                return ControlResult(true, "Rotation is already $degrees degrees.")
            }
            retryCamera()
            return ControlResult(true, "Retrying the camera at $degrees degrees.")
        }
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        _state.update {
            it.copy(
                rotation = degrees,
                cameraReady = false,
                startingCamera = true,
                torchOn = false,
                zoom = 0f,
                error = null,
                fps = 0f,
            )
        }
        activeEngine.setRotation(degrees)
        return ControlResult(true, "Rotation set to $degrees degrees.")
    }

    /** Enables/disables camera face detection driving AF/AE metering on the largest face. */
    fun setFaceAuto(enabled: Boolean): ControlResult {
        val current = _state.value
        prefs.edit().putBoolean(KEY_FACE_AUTO, enabled).apply()
        if (!current.running) {
            _state.update { it.copy(faceAuto = enabled, faceCount = 0) }
            return ControlResult(true, "Face auto ${if (enabled) "on" else "off"}.")
        }
        if (!current.faceAutoAvailable) {
            return ControlResult(false, "Face auto is not available on this lens.")
        }
        if (current.faceAuto == enabled) {
            return ControlResult(true, "Face auto is already ${if (enabled) "on" else "off"}.")
        }
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        _state.update { it.copy(faceAuto = enabled, faceCount = 0) }
        activeEngine.setFaceAuto(enabled)
        return ControlResult(true, "Face auto ${if (enabled) "on" else "off"}.")
    }

    /** Triggers an immediate autofocus scan; the back lens has hardware AF, the front is fixed. */
    fun triggerFocus(): ControlResult {
        val current = _state.value
        if (!current.running) return ControlResult(false, "Camera is not running.")
        if (!current.cameraReady) return ControlResult(false, "Camera is not ready.")
        if (!current.autoFocusAvailable) {
            return ControlResult(false, "This lens has fixed focus (no autofocus hardware).")
        }
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        activeEngine.triggerFocus()
        return ControlResult(true, "Autofocus scan triggered.")
    }

    /**
     * Brightness = Camera2 exposure compensation. [normalized] spans -1..1 over the camera's
     * available EV range; the status reports actual exposureEv / exposureMinEv / exposureMaxEv.
     */
    fun setBrightness(normalized: Float): ControlResult {
        val current = _state.value
        if (!current.running) return ControlResult(false, "Camera is not running.")
        if (!normalized.isFinite()) return ControlResult(false, "Brightness must be a number from -1 to 1.")
        if (current.exposureMinEv >= 0f && current.exposureMaxEv <= 0f) {
            return ControlResult(false, "Brightness (exposure compensation) is not available on this camera.")
        }
        val b = normalized.coerceIn(-1f, 1f)
        val ev = if (b >= 0f) b * current.exposureMaxEv else b * kotlin.math.abs(current.exposureMinEv)
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        _state.update { it.copy(brightness = b, exposureEv = ev) }
        activeEngine.setBrightness(b)
        return ControlResult(true, String.format(Locale.US, "Brightness %+.1f EV.", ev))
    }

    /** White-balance / lighting preset, e.g. "auto", "daylight", "cloudy", "incandescent". */
    fun setLighting(key: String): ControlResult {
        val current = _state.value
        if (!current.running) return ControlResult(false, "Camera is not running.")
        val normalized = key.trim().lowercase(Locale.US)
        if (normalized !in current.lightingModes) {
            return ControlResult(
                false,
                "Lighting \"$normalized\" is not available. Available: " +
                    current.lightingModes.joinToString().ifEmpty { "none" } + ".",
            )
        }
        if (normalized == current.lighting) {
            return ControlResult(true, "Lighting is already $normalized.")
        }
        val activeEngine = engine ?: return ControlResult(false, "Camera is not ready.")
        activeEngine.setLighting(normalized)
        _state.update { it.copy(lighting = normalized) }
        return ControlResult(true, "Lighting set to $normalized.")
    }

    private fun handleControl(action: String, value: String?): ControlResult {
        val normalized = action.trim().lowercase(Locale.US)
        val v = value?.trim()?.lowercase(Locale.US)
        return when (normalized) {
            "torch", "set_torch" -> when (v) {
                "on", "1", "true" -> setTorch(true)
                "off", "0", "false" -> setTorch(false)
                "toggle", null, "" -> setTorch(!_state.value.torchOn)
                else -> badRequest("Use value=on, off or toggle.")
            }
            "toggle_torch" -> setTorch(!_state.value.torchOn)
            "camera", "set_camera" -> when {
                v.isNullOrEmpty() || v == "switch" || v == "toggle" -> switchCamera()
                else -> {
                    val option = _state.value.cameras.firstOrNull {
                        it.key == v || it.id == value?.trim()
                    }
                    setCameraKey(option?.key ?: v)
                }
            }
            "switch_camera" -> switchCamera()
            "quality", "set_quality" -> {
                val quality = Quality.fromKey(v)
                if (quality == null) badRequest("Use value=low, medium, high or ultra.")
                else setQuality(quality)
            }
            "fps", "fps_limit", "framerate", "frame_rate" -> {
                val limit = v?.toIntOrNull()
                if (limit == null) badRequest("Use fps=15, 20 or 30.")
                else setFpsLimit(limit)
            }
            "rotate", "rotation" -> {
                val degrees = v?.toIntOrNull()
                if (degrees == null) badRequest("Use rotate=0, 90, 180 or 270.")
                else setRotation(degrees)
            }
            "face", "face_auto", "faceauto" -> when (v) {
                "on", "1", "true" -> setFaceAuto(true)
                "off", "0", "false" -> setFaceAuto(false)
                "toggle", null, "" -> setFaceAuto(!_state.value.faceAuto)
                else -> badRequest("Use face=on, off or toggle.")
            }
            "screen", "keep_screen_on", "keepscreenon", "always_on" -> when (v) {
                "on", "1", "true" -> setKeepScreenOn(true)
                "off", "0", "false" -> setKeepScreenOn(false)
                "toggle", null, "" -> setKeepScreenOn(!_state.value.keepScreenOn)
                else -> badRequest("Use screen=on, off or toggle.")
            }
            "focus", "autofocus", "af" -> when (v) {
                "trigger", "scan", "now", "once" -> triggerFocus()
                "off", "0", "false" -> setFaceAuto(false)
                else -> {
                    val res = setFaceAuto(true)
                    if (res.ok) triggerFocus() else res
                }
            }
            "brightness", "exposure", "ev" -> {
                val b = value?.trim()?.toFloatOrNull()
                if (b == null) badRequest("Use a brightness value between -1.0 and 1.0.")
                else setBrightness(b)
            }
            "lighting", "awb", "white_balance", "whitebalance", "color" -> {
                if (v == null) badRequest("Use lighting=auto, daylight, cloudy, incandescent, fluorescent or another mode from /status.")
                else setLighting(v)
            }
            "zoom", "set_zoom" -> {
                val zoom = v?.toFloatOrNull()
                if (zoom == null) badRequest("Use a zoom value between 0 and 1.")
                else setZoom(zoom)
            }
            "retry", "retry_camera" -> {
                if (!_state.value.running) badRequest("Camera is not running.")
                else {
                    retryCamera()
                    ControlResult(true, "Retrying the camera.")
                }
            }
            else -> badRequest("Unknown action \"$action\".")
        }
    }

    private fun badRequest(message: String) = ControlResult(false, message)

    private fun statusJson(): String {
        val current = _state.value
        val now = System.currentTimeMillis()
        val liveFps = if (current.running && now - lastFrameWallMs <= 2000) current.fps else 0f
        return JSONObject()
            .put("app", "Lensport")
            .put("version", "1.0")
            .put("running", current.running)
            .put("cameraReady", current.cameraReady)
            .put("facing", current.facing.key)
            .put("activeCamera", current.activeCameraKey)
            .put("cameraKey", current.activeCameraKey)
            .put("cameraId", current.cameras.firstOrNull { it.key == current.activeCameraKey }?.id ?: JSONObject.NULL)
            .put("cameras", camerasJson(current.cameras))
            .put("availableFacings", JSONArray(current.availableFacings.map { it.key }))
            .put("torchAvailable", current.torchAvailable)
            .put("torch", current.torchOn)
            .put("zoom", (current.zoom * 1000f).roundToInt() / 1000.0)
            .put("zoomRatio", (current.zoomRatio * 100f).roundToInt() / 100.0)
            .put("maxZoom", (current.maxZoom * 100f).roundToInt() / 100.0)
            .put("quality", current.quality.key)
            .put("fpsLimit", current.fpsLimit)
            .put("rotation", current.rotation)
            .put("keepScreenOn", current.keepScreenOn)
            .put("faceAuto", current.faceAuto)
            .put("faceAutoAvailable", current.faceAutoAvailable)
            .put("faces", current.faceCount)
            .put("autoFocusAvailable", current.autoFocusAvailable)
            .put("afState", current.afState)
            .put("brightness", (current.brightness * 1000f).roundToInt() / 1000.0)
            .put("exposureEv", (current.exposureEv * 100f).roundToInt() / 100.0)
            .put("exposureMinEv", (current.exposureMinEv * 100f).roundToInt() / 100.0)
            .put("exposureMaxEv", (current.exposureMaxEv * 100f).roundToInt() / 100.0)
            .put("lighting", current.lighting)
            .put("lightingModes", JSONArray(current.lightingModes))
            .put("width", current.frameWidth)
            .put("height", current.frameHeight)
            .put("fps", (liveFps * 10f).roundToInt() / 10.0)
            .put("clients", current.clients)
            .put("port", current.port)
            .put("host", current.host ?: JSONObject.NULL)
            .put("url", current.url ?: JSONObject.NULL)
            .put("error", current.error ?: JSONObject.NULL)
            .put("frameSeq", _frames.value?.seq ?: -1L)
            .toString()
    }

    private fun camerasJson(cameras: List<CameraOption>): JSONArray {
        val array = JSONArray()
        for (camera in cameras) {
            array.put(
                JSONObject()
                    .put("key", camera.key)
                    .put("id", camera.id)
                    .put("facing", camera.facing.key)
                    .put("focalLengthMm", (camera.focalLengthMm * 100f).roundToInt() / 100.0),
            )
        }
        return array
    }

    private fun onFrame(frame: Frame) {
        _frames.value = frame
        lastFrameWallMs = System.currentTimeMillis()
        frameTimes.addLast(frame.timestampMs)
        while (frameTimes.isNotEmpty() && frame.timestampMs - frameTimes.first() > 1000L) {
            frameTimes.removeFirst()
        }
        if (frame.timestampMs - lastFpsAt >= 500L) {
            lastFpsAt = frame.timestampMs
            val newFps = frameTimes.size.toFloat().coerceAtMost(60f)
            if (abs(newFps - publishedFps) >= 0.5f) {
                publishedFps = newFps
                _state.update { if (it.running) it.copy(fps = newFps) else it }
            }
        }
    }

    private fun clearFps() {
        frameTimes.clear()
        publishedFps = 0f
        lastFpsAt = 0L
        lastFrameWallMs = 0L
    }

    /** Nested (not inner) because CameraRuntime is an object; owner identity filters stale callbacks. */
    private class EngineListener : CameraEngine.Listener {
        var owner: CameraEngine? = null

        private fun isCurrent(): Boolean = owner != null && engine === owner

        override fun onOpening(cameras: List<CameraOption>, cameraKey: String, facing: Facing) {
            if (!isCurrent()) return
            clearFps()
            // Keep the previous lens's stats/rows on screen while the new camera opens; onOpened
            // replaces them atomically a moment later. Blanking them made a lens switch look like
            // the whole UI was reloading.
            _state.update {
                it.copy(
                    facing = facing,
                    activeCameraKey = cameraKey,
                    cameras = cameras,
                    startingCamera = true,
                    cameraReady = false,
                    torchOn = false,
                    error = null,
                )
            }
        }

        override fun onOpened(info: CameraInfo) {
            if (!isCurrent()) return
            _state.update {
                it.copy(
                    running = true,
                    startingCamera = false,
                    cameraReady = true,
                    activeCameraKey = info.activeKey,
                    facing = info.facing,
                    cameras = info.cameras,
                    torchAvailable = info.torchAvailable,
                    torchOn = false,
                    zoom = 0f,
                    maxZoom = info.maxZoom,
                    frameWidth = info.width,
                    frameHeight = info.height,
                    faceAutoAvailable = info.faceAutoSupported,
                    faceAuto = info.faceAutoEnabled,
                    faceCount = 0,
                    autoFocusAvailable = info.autoFocusAvailable,
                    afState = if (info.autoFocusAvailable) "idle" else "off",
                    brightness = info.brightness,
                    exposureEv = info.exposureEv,
                    exposureMinEv = info.exposureMinEv,
                    exposureMaxEv = info.exposureMaxEv,
                    lighting = info.lighting,
                    lightingModes = info.lightingModes,
                    error = null,
                )
            }
        }

        override fun onControlsChanged(torchOn: Boolean, zoom: Float) {
            if (!isCurrent()) return
            _state.update {
                if (it.cameraReady) it.copy(torchOn = torchOn, zoom = zoom) else it
            }
        }

        override fun onFaces(count: Int) {
            if (!isCurrent()) return
            _state.update { if (it.cameraReady) it.copy(faceCount = count) else it }
        }

        override fun onFocus(afState: String) {
            if (!isCurrent()) return
            _state.update { if (it.cameraReady) it.copy(afState = afState) else it }
        }

        override fun onFrame(frame: Frame) {
            if (!isCurrent()) return
            this@CameraRuntime.onFrame(frame)
        }

        override fun onError(message: String) {
            if (!isCurrent()) return
            _frames.value = null
            clearFps()
            _state.update {
                it.copy(
                    cameraReady = false,
                    startingCamera = false,
                    torchOn = false,
                    fps = 0f,
                    faceCount = 0,
                    faceAutoAvailable = false,
                    autoFocusAvailable = false,
                    afState = "off",
                    brightness = 0f,
                    exposureEv = 0f,
                    exposureMinEv = 0f,
                    exposureMaxEv = 0f,
                    lighting = "auto",
                    lightingModes = emptyList(),
                    error = message,
                )
            }
        }
    }

    private fun registerNetworkCallback() {
        if (networkCallback != null) return
        val manager = appContext.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
            ?: return
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) = refreshNetwork()
            override fun onLost(network: Network) = refreshNetwork()
            override fun onCapabilitiesChanged(network: Network, caps: NetworkCapabilities) = refreshNetwork()
        }
        networkCallback = callback
        runCatching { manager.registerDefaultNetworkCallback(callback) }
            .onFailure { networkCallback = null }
    }

    private fun unregisterNetworkCallback() {
        val callback = networkCallback ?: return
        networkCallback = null
        val manager = appContext.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
        if (manager != null) runCatching { manager.unregisterNetworkCallback(callback) }
    }

    /** First site-local IPv4 address, preferring ordinary Wi-Fi ranges over cellular/emulator links. */
    private fun localIpv4(): String? {
        return try {
            val addresses = NetworkInterface.getNetworkInterfaces()?.toList().orEmpty()
                .filter { it.isUp && !it.isLoopback }
                .flatMap { it.inetAddresses.toList() }
                .filterIsInstance<Inet4Address>()
                .filter { !it.isLoopbackAddress && it.isSiteLocalAddress }
                .mapNotNull { it.hostAddress }
            addresses.sortedWith(
                compareBy(
                    { if (it.startsWith("192.168.")) 0 else 1 },
                    { if (it.startsWith("10.")) 1 else 0 },
                ),
            ).firstOrNull()
        } catch (_: Exception) {
            null
        }
    }

    private fun generateToken(): String {
        val random = SecureRandom()
        return buildString(TOKEN_LENGTH) {
            repeat(TOKEN_LENGTH) { append(TOKEN_ALPHABET[random.nextInt(TOKEN_ALPHABET.length)]) }
        }
    }

    private fun generateDiscoveryId(): String {
        val random = SecureRandom()
        return buildString(8) {
            repeat(8) { append("0123456789abcdef"[random.nextInt(16)]) }
        }
    }
}
