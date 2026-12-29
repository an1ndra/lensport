package com.pocketcam.app.camera

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.ImageFormat
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.Rect
import android.hardware.camera2.CameraAccessException
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.MeteringRectangle
import android.hardware.camera2.params.StreamConfigurationMap
import android.media.ImageReader
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.util.Log
import android.util.Range
import android.util.Size
import android.view.Surface
import android.view.WindowManager
import com.pocketcam.app.R
import java.io.ByteArrayOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Owns a Camera2 device and repeatedly captures JPEG frames into [ImageReader].
 *
 * Everything except [release] runs on a single camera handler thread, so the fields below are
 * never shared between threads. [release] posts the teardown, waits for it, then quits the thread.
 */
class CameraEngine(
    private val context: Context,
    private val listener: Listener,
    initialFacing: Facing = Facing.BACK,
    initialQuality: Quality = Quality.HIGH,
    initialFpsLimit: Int = RuntimeState.DEFAULT_FPS_LIMIT,
    initialRotation: Int = 0,
    initialFaceAuto: Boolean = true,
) {
    interface Listener {
        fun onOpening(cameras: List<CameraOption>, cameraKey: String, facing: Facing)
        fun onOpened(info: CameraInfo)
        fun onControlsChanged(torchOn: Boolean, zoom: Float)
        fun onFaces(count: Int)
        fun onFocus(afState: String)
        fun onFrame(frame: Frame)
        fun onError(message: String)
    }

    private val thread = HandlerThread("PocketCam-Camera").apply { start() }
    private val handler = Handler(thread.looper)
    private val cameraManager = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager

    private var cameraDevice: CameraDevice? = null
    private var captureSession: CameraCaptureSession? = null
    private var imageReader: ImageReader? = null
    private var requestBuilder: CaptureRequest.Builder? = null
    private var characteristics: CameraCharacteristics? = null
    private var cameraId: String? = null

    private var facing: Facing = initialFacing
    private var quality: Quality = initialQuality
    private var fpsLimit: Int = initialFpsLimit
    private var rotationOffset: Int = ((initialRotation % 360) + 360) % 360
    private var faceAutoEnabled: Boolean = initialFaceAuto
    private var faceAutoSupported: Boolean = false
    private var faceDetectMode: Int = CaptureRequest.STATISTICS_FACE_DETECT_MODE_OFF
    private var autoFocusAvailable: Boolean = false
    private var preferredAfMode: Int = CaptureRequest.CONTROL_AF_MODE_OFF
    private var faceAfMode: Int = CaptureRequest.CONTROL_AF_MODE_OFF
    private var lastAfTriggerAtMs: Long = 0L
    private var lastAfLabel: String = ""
    private var activeArray: Rect? = null
    private var meteredFace: Rect? = null
    private var lastFaceCount: Int = -1
    private var exposureRange: Range<Int> = Range(0, 0)
    private var exposureStep: Float = 0f
    private var exposureIndex: Int = 0
    private var brightnessNorm: Float = 0f
    private var awbModes: Map<String, Int> = emptyMap()
    private var lightingKey: String = "auto"
    private var cameras: List<CameraOption> = emptyList()
    /** Generic fallback so the app still works on devices/emulators that expose no Camera2 device. */
    private var synthetic = false
    private var syntheticWidth = 1280
    private var syntheticHeight = 720
    private var syntheticCounter = 0L
    /** Key of the lens we are using or trying to open; kept across retries and quality changes. */
    private var cameraKey: String = if (initialFacing == Facing.FRONT) "front" else "back"
    private var torchOn = false
    private var zoom = 0f
    private var maxZoom = 1f
    private var hasFlash = false
    private var frameWidth = 0
    private var frameHeight = 0
    private var frameSeq = 0L
    private var nextEmitAtMs = 0L
    /** Incremented for every open/close so callbacks from a previous camera are ignored. */
    private var generation = 0
    private var released = false

    fun start() {
        handler.post { if (!released) openCamera(cameraKey) }
    }

    fun retry() {
        handler.post { if (!released) openCamera(cameraKey) }
    }

    fun setCamera(key: String) {
        handler.post {
            if (released) return@post
            openCamera(key)
        }
    }

    fun setBrightness(normalized: Float) {
        handler.post {
            if (released) return@post
            val b = normalized.coerceIn(-1f, 1f)
            brightnessNorm = b
            if (exposureStep > 0f && exposureRange.lower != exposureRange.upper) {
                val idx = if (b >= 0f) {
                    (b * exposureRange.upper).roundToInt()
                } else {
                    (b * abs(exposureRange.lower)).roundToInt()
                }
                exposureIndex = idx.coerceIn(exposureRange.lower, exposureRange.upper)
                requestBuilder?.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, exposureIndex)
                applyRepeatingRequest()
            }
        }
    }

    fun setLighting(key: String) {
        handler.post {
            if (released) return@post
            val mode = awbModes[key] ?: return@post
            lightingKey = key
            requestBuilder?.set(CaptureRequest.CONTROL_AWB_MODE, mode)
            applyRepeatingRequest()
        }
    }

    fun setQuality(newQuality: Quality) {
        handler.post {
            if (released) return@post
            quality = newQuality
            // Always reopen: this is also the retry path after an earlier open failure.
            openCamera(cameraKey)
        }
    }

    fun setFpsLimit(limit: Int) {
        handler.post {
            if (released) return@post
            fpsLimit = limit.coerceIn(10, 30)
            openCamera(cameraKey)
        }
    }

    fun setRotation(degrees: Int) {
        handler.post {
            if (released) return@post
            rotationOffset = ((degrees % 360) + 360) % 360
            openCamera(cameraKey)
        }
    }

    fun setFaceAuto(enabled: Boolean) {
        handler.post {
            if (released) return@post
            faceAutoEnabled = enabled
            val builder = requestBuilder
            if (builder != null) {
                builder.set(
                    CaptureRequest.STATISTICS_FACE_DETECT_MODE,
                    if (enabled && faceAutoSupported) faceDetectMode
                    else CaptureRequest.STATISTICS_FACE_DETECT_MODE_OFF,
                )
                if (!enabled || !faceAutoSupported) {
                    meteredFace = null
                    lastFaceCount = -1
                    setDefaultMetering(builder)
                    builder.set(CaptureRequest.CONTROL_AF_MODE, preferredAfMode)
                    listener.onFaces(0)
                }
                applyRepeatingRequest()
                if (enabled && faceAutoSupported && autoFocusAvailable) triggerAfScan(force = true)
            } else if (!enabled) {
                lastFaceCount = -1
                listener.onFaces(0)
            }
        }
    }

    fun setTorch(on: Boolean) {
        handler.post {
            if (released) return@post
            if (!hasFlash) return@post
            torchOn = on
            if (applyRepeatingRequest()) {
                listener.onControlsChanged(torchOn, zoom)
            }
        }
    }

    fun setZoom(normalized: Float) {
        handler.post {
            if (released) return@post
            zoom = normalized.coerceIn(0f, 1f)
            if (maxZoom <= 1.001f) zoom = 0f
            if (applyRepeatingRequest()) {
                listener.onControlsChanged(torchOn, zoom)
            }
        }
    }

    /** Blocks briefly until the camera is closed, so a following start cannot race the old device. */
    fun release() {
        val latch = CountDownLatch(1)
        val posted = handler.post {
            released = true
            closeCamera()
            latch.countDown()
        }
        if (posted) {
            try {
                latch.await(2500, TimeUnit.MILLISECONDS)
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
            }
        }
        thread.quitSafely()
    }

    @SuppressLint("MissingPermission") // Checked by CameraService before this engine is created.
    private fun openCamera(preferredKey: String) {
        if (released) return
        closeCamera()
        val requestGeneration = generation

        try {
            val options = enumerateCameras()
            if (options.isEmpty()) {
                openSynthetic()
                return
            }
            cameras = options
            val chosen = options.firstOrNull { it.key == preferredKey }
                ?: options.firstOrNull { it.key == "back" }
                ?: options.firstOrNull { it.facing == Facing.BACK }
                ?: options.firstOrNull { it.key == "front" }
                ?: options.first()
            cameraKey = chosen.key
            facing = chosen.facing
            listener.onOpening(options, chosen.key, chosen.facing)

            val chars = cameraManager.getCameraCharacteristics(chosen.id)
            val map = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
                ?: throw IllegalStateException("No stream configuration map")
            val sizes = map.getOutputSizes(ImageFormat.JPEG)?.toList().orEmpty()
            if (sizes.isEmpty()) {
                listener.onError(context.getString(R.string.error_no_camera))
                return
            }
            val size = chooseSize(sizes, quality)
            val reader = ImageReader.newInstance(size.width, size.height, ImageFormat.JPEG, 2)

            cameraId = chosen.id
            characteristics = chars
            activeArray = chars.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)
            val faceModes = chars.get(CameraCharacteristics.STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES)
                ?: IntArray(0)
            faceDetectMode = when {
                CaptureRequest.STATISTICS_FACE_DETECT_MODE_SIMPLE in faceModes ->
                    CaptureRequest.STATISTICS_FACE_DETECT_MODE_SIMPLE
                CaptureRequest.STATISTICS_FACE_DETECT_MODE_FULL in faceModes ->
                    CaptureRequest.STATISTICS_FACE_DETECT_MODE_FULL
                else -> CaptureRequest.STATISTICS_FACE_DETECT_MODE_OFF
            }
            faceAutoSupported = faceDetectMode != CaptureRequest.STATISTICS_FACE_DETECT_MODE_OFF
            val afModes = chars.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES) ?: IntArray(0)
            preferredAfMode = when {
                CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE in afModes ->
                    CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE
                CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO in afModes ->
                    CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO
                CaptureRequest.CONTROL_AF_MODE_AUTO in afModes -> CaptureRequest.CONTROL_AF_MODE_AUTO
                else -> CaptureRequest.CONTROL_AF_MODE_OFF
            }
            faceAfMode = preferredAfMode
            autoFocusAvailable = preferredAfMode != CaptureRequest.CONTROL_AF_MODE_OFF
            lastAfTriggerAtMs = 0L
            lastAfLabel = ""
            meteredFace = null
            lastFaceCount = -1

            val compRange = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
                ?: Range(0, 0)
            val compStep = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP)
            exposureRange = compRange
            exposureStep = if (compRange.lower != compRange.upper) {
                (compStep?.toFloat() ?: 0f).coerceAtLeast(0f)
            } else {
                0f
            }
            exposureIndex = 0
            brightnessNorm = 0f
            val awbAvailable = chars.get(CameraCharacteristics.CONTROL_AWB_AVAILABLE_MODES)
                ?.toSet() ?: emptySet()
            awbModes = LIGHTING_OPTIONS.filter { it.second in awbAvailable }.toMap()
            lightingKey = if ("auto" in awbModes) "auto" else (LIGHTING_OPTIONS.firstOrNull { it.first in awbModes }?.first ?: "")
            imageReader = reader
            hasFlash = chars.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true
            maxZoom = (chars.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 1f)
                .coerceAtLeast(1f)
            torchOn = false
            zoom = 0f
            frameWidth = size.width
            frameHeight = size.height
            nextEmitAtMs = 0L
            reader.setOnImageAvailableListener({ r -> onImageAvailable(r) }, handler)

            cameraManager.openCamera(
                chosen.id,
                object : CameraDevice.StateCallback() {
                    override fun onOpened(camera: CameraDevice) {
                        if (released || requestGeneration != generation) {
                            camera.close()
                            return
                        }
                        cameraDevice = camera
                        createSession(camera, requestGeneration)
                    }

                    override fun onDisconnected(camera: CameraDevice) {
                        camera.close()
                        if (requestGeneration != generation || released) return
                        cameraDevice = null
                        captureSession = null
                        requestBuilder = null
                        listener.onError(context.getString(R.string.error_camera_in_use))
                    }

                    override fun onError(camera: CameraDevice, error: Int) {
                        camera.close()
                        if (requestGeneration != generation || released) return
                        cameraDevice = null
                        captureSession = null
                        requestBuilder = null
                        listener.onError(mapDeviceError(error))
                    }
                },
                handler,
            )
        } catch (_: SecurityException) {
            listener.onError(context.getString(R.string.error_camera_permission))
        } catch (e: CameraAccessException) {
            listener.onError(mapAccessError(e.reason))
        } catch (_: Exception) {
            listener.onError(context.getString(R.string.error_camera_device))
        }
    }

    /**
     * Public Camera2 cameras with facing back/front, in stable key order:
     * back, back_2, ..., front, front_2, ...  Hidden physical sub-cameras are not in cameraIdList.
     */
    private fun enumerateCameras(): List<CameraOption> {
        val counters = mutableMapOf<Facing, Int>()
        val options = mutableListOf<CameraOption>()
        for (id in cameraManager.cameraIdList) {
            val chars = cameraManager.getCameraCharacteristics(id)
            val lens = chars.get(CameraCharacteristics.LENS_FACING)
            val cameraFacing = when (lens) {
                CameraCharacteristics.LENS_FACING_BACK -> Facing.BACK
                CameraCharacteristics.LENS_FACING_FRONT -> Facing.FRONT
                else -> null
            } ?: continue
            val index = (counters[cameraFacing] ?: 0) + 1
            counters[cameraFacing] = index
            val key = when {
                cameraFacing == Facing.BACK && index == 1 -> "back"
                cameraFacing == Facing.FRONT && index == 1 -> "front"
                cameraFacing == Facing.BACK -> "back_$index"
                else -> "front_$index"
            }
            val focalLength = chars.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)
                ?.firstOrNull() ?: 0f
            options += CameraOption(key = key, id = id, facing = cameraFacing, focalLengthMm = focalLength)
        }
        return options.sortedWith(
            compareBy<CameraOption> { if (it.facing == Facing.BACK) 0 else 1 }.thenBy { it.key },
        )
    }

    @Suppress("DEPRECATION") // The surface-list overload still works on every API level we support.
    private fun createSession(camera: CameraDevice, requestGeneration: Int) {
        val reader = imageReader ?: return
        val chars = characteristics ?: return
        try {
            camera.createCaptureSession(
                listOf(reader.surface),
                object : CameraCaptureSession.StateCallback() {
                    override fun onConfigured(session: CameraCaptureSession) {
                        if (released || requestGeneration != generation) {
                            session.close()
                            return
                        }
                        captureSession = session
                        try {
                            val builder = camera.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
                            builder.addTarget(reader.surface)
                            builder.set(
                                CaptureRequest.CONTROL_MODE,
                                CaptureRequest.CONTROL_MODE_AUTO,
                            )
                            builder.set(CaptureRequest.CONTROL_AF_MODE, preferredAfMode)
                            builder.set(
                                CaptureRequest.CONTROL_AF_TRIGGER,
                                CaptureRequest.CONTROL_AF_TRIGGER_IDLE,
                            )
                            builder.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
                            // Without this, many phones (including this iQOO) default to [15,15] fps.
                            pickTargetFpsRange(chars, fpsLimit)?.let { range ->
                                builder.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, range)
                            }
                            builder.set(CaptureRequest.FLASH_MODE, CaptureRequest.FLASH_MODE_OFF)
                            // Phone-side clarity: strongest edge enhancement the HAL offers, and the
                            // lightest noise reduction so detail is not smeared before JPEG encoding.
                            val edgeModes = chars.get(CameraCharacteristics.EDGE_AVAILABLE_EDGE_MODES)
                                ?: IntArray(0)
                            if (CaptureRequest.EDGE_MODE_HIGH_QUALITY in edgeModes) {
                                builder.set(CaptureRequest.EDGE_MODE, CaptureRequest.EDGE_MODE_HIGH_QUALITY)
                            } else if (CaptureRequest.EDGE_MODE_FAST in edgeModes) {
                                builder.set(CaptureRequest.EDGE_MODE, CaptureRequest.EDGE_MODE_FAST)
                            }
                            val nrModes = chars.get(
                                CameraCharacteristics.NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES,
                            ) ?: IntArray(0)
                            if (CaptureRequest.NOISE_REDUCTION_MODE_MINIMAL in nrModes) {
                                builder.set(CaptureRequest.NOISE_REDUCTION_MODE, CaptureRequest.NOISE_REDUCTION_MODE_MINIMAL)
                            } else if (CaptureRequest.NOISE_REDUCTION_MODE_FAST in nrModes) {
                                builder.set(CaptureRequest.NOISE_REDUCTION_MODE, CaptureRequest.NOISE_REDUCTION_MODE_FAST)
                            }
                            // Extra phone-side clarity from the ISP: best lens aberration and shading
                            // correction plus hot-pixel correction where the HAL supports them.
                            val aberrationModes = chars.get(
                                CameraCharacteristics.COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES,
                            ) ?: IntArray(0)
                            if (CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE_HIGH_QUALITY in aberrationModes) {
                                builder.set(
                                    CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE,
                                    CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE_HIGH_QUALITY,
                                )
                            }
                            val shadingModes = chars.get(CameraCharacteristics.SHADING_AVAILABLE_MODES)
                                ?: IntArray(0)
                            if (CaptureRequest.SHADING_MODE_HIGH_QUALITY in shadingModes) {
                                builder.set(
                                    CaptureRequest.SHADING_MODE,
                                    CaptureRequest.SHADING_MODE_HIGH_QUALITY,
                                )
                            }
                            val hotPixelModes = chars.get(
                                CameraCharacteristics.HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES,
                            ) ?: IntArray(0)
                            if (CaptureRequest.HOT_PIXEL_MODE_HIGH_QUALITY in hotPixelModes) {
                                builder.set(
                                    CaptureRequest.HOT_PIXEL_MODE,
                                    CaptureRequest.HOT_PIXEL_MODE_HIGH_QUALITY,
                                )
                            }
                            builder.set(
                                CaptureRequest.STATISTICS_FACE_DETECT_MODE,
                                if (faceAutoEnabled && faceAutoSupported) faceDetectMode
                                else CaptureRequest.STATISTICS_FACE_DETECT_MODE_OFF,
                            )
                            if (exposureStep > 0f) {
                                builder.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, exposureIndex)
                            }
                            awbModes[lightingKey]?.let { mode ->
                                builder.set(CaptureRequest.CONTROL_AWB_MODE, mode)
                            }
                            builder.set(CaptureRequest.JPEG_QUALITY, JPEG_QUALITY)
                            builder.set(
                                CaptureRequest.JPEG_ORIENTATION,
                                (jpegOrientation(chars, facing) + rotationOffset) % 360,
                            )
                            builder.set(CaptureRequest.SCALER_CROP_REGION, cropRegionFor(0f))
                            requestBuilder = builder
                            torchOn = false
                            zoom = 0f
                            session.setRepeatingRequest(builder.build(), captureCallback, handler)

                            listener.onOpened(
                                CameraInfo(
                                    activeKey = cameraKey,
                                    facing = facing,
                                    cameras = cameras,
                                    torchAvailable = hasFlash,
                                    maxZoom = maxZoom,
                                    width = frameWidth,
                                    height = frameHeight,
                                    faceAutoSupported = faceAutoSupported,
                                    faceAutoEnabled = faceAutoEnabled && faceAutoSupported,
                                    autoFocusAvailable = autoFocusAvailable,
                                    brightness = brightnessNorm,
                                    exposureEv = exposureIndex * exposureStep,
                                    exposureMinEv = exposureRange.lower * exposureStep,
                                    exposureMaxEv = exposureRange.upper * exposureStep,
                                    lighting = lightingKey,
                                    lightingModes = awbModes.keys.toList(),
                                ),
                            )
                        } catch (e: CameraAccessException) {
                            listener.onError(mapAccessError(e.reason))
                        } catch (_: Exception) {
                            listener.onError(context.getString(R.string.error_camera_device))
                        }
                    }

                    override fun onConfigureFailed(session: CameraCaptureSession) {
                        if (requestGeneration == generation && !released) {
                            listener.onError(context.getString(R.string.error_camera_device))
                        }
                    }
                },
                handler,
            )
        } catch (e: CameraAccessException) {
            listener.onError(mapAccessError(e.reason))
        } catch (_: Exception) {
            listener.onError(context.getString(R.string.error_camera_device))
        }
    }

    private val captureCallback = object : CameraCaptureSession.CaptureCallback() {
        override fun onCaptureCompleted(
            session: CameraCaptureSession,
            request: CaptureRequest,
            result: TotalCaptureResult,
        ) {
            if (autoFocusAvailable) {
                val label = afStateLabel(
                    result.get(CaptureResult.CONTROL_AF_STATE) ?: CaptureRequest.CONTROL_AF_STATE_INACTIVE,
                )
                if (label != lastAfLabel) {
                    lastAfLabel = label
                    Log.i(TAG, "AF state -> $label")
                    listener.onFocus(label)
                }
            }
            if (!faceAutoEnabled || !faceAutoSupported) return
            val faces = result.get(CaptureResult.STATISTICS_FACES)
            var best: Rect? = null
            var bestArea = 0
            if (faces != null) {
                for (face in faces) {
                    val b = face.bounds
                    if (b.width() <= 0 || b.height() <= 0) continue
                    val area = b.width() * b.height()
                    if (area > bestArea) {
                        bestArea = area
                        best = Rect(b)
                    }
                }
            }
            val count = faces?.size ?: 0
            if (count != lastFaceCount) {
                lastFaceCount = count
                listener.onFaces(count)
            }
            // Re-target AF/AE only when the dominant face moves or changes size noticeably.
            val candidate = best
            val previous = meteredFace
            val needsUpdate = if (candidate == null || previous == null) {
                (candidate == null) != (previous == null)
            } else {
                val active = activeArray
                val drift = (if (active != null) maxOf(active.width(), active.height()) else 2000) * 0.07f
                val moved = abs(candidate.exactCenterX() - previous.exactCenterX()) > drift ||
                    abs(candidate.exactCenterY() - previous.exactCenterY()) > drift
                val sizeChanged = abs(candidate.width() - previous.width()) > previous.width() * 0.25f ||
                    abs(candidate.height() - previous.height()) > previous.height() * 0.25f
                moved || sizeChanged
            }
            if (needsUpdate) {
                meteredFace = candidate
                handler.post {
                    if (released) return@post
                    val builder = requestBuilder ?: return@post
                    val active = activeArray
                    if (candidate != null && active != null) {
                        val clipped = Rect(candidate)
                        if (clipped.intersect(active)) {
                            val region = MeteringRectangle(clipped, 1000)
                            builder.set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(region))
                            builder.set(CaptureRequest.CONTROL_AE_REGIONS, arrayOf(region))
                            builder.set(CaptureRequest.CONTROL_AF_MODE, faceAfMode)
                            applyRepeatingRequest()
                            // Region changes alone do not reliably restart a passive AF scan on
                            // every HAL, so explicitly trigger an AF scan on the face.
                            triggerAfScan(force = true)
                        } else {
                            setDefaultMetering(builder)
                            builder.set(CaptureRequest.CONTROL_AF_MODE, preferredAfMode)
                            applyRepeatingRequest()
                        }
                    } else {
                        setDefaultMetering(builder)
                        builder.set(CaptureRequest.CONTROL_AF_MODE, preferredAfMode)
                        applyRepeatingRequest()
                        triggerAfScan(force = false)
                    }
                }
            }
        }
    }

    /** Forces a manual/face AF scan on hardware that supports autofocus (back lens only). */
    fun triggerFocus() {
        handler.post {
            if (released) return@post
            if (!autoFocusAvailable) return@post
            val builder = requestBuilder ?: return@post
            if (meteredFace == null) setDefaultMetering(builder)
            triggerAfScan(force = true)
        }
    }

    /**
     * Issues a one-shot AF_TRIGGER_START capture while the repeating request keeps AF_TRIGGER_IDLE.
     * In CONTINUOUS_PICTURE/VIDEO modes this restarts the passive scan; it is rate-limited so a
     * moving face does not keep the lens hunting continuously.
     */
    private fun triggerAfScan(force: Boolean) {
        if (!autoFocusAvailable) return
        val session = captureSession ?: return
        val builder = requestBuilder ?: return
        val now = SystemClock.elapsedRealtime()
        if (!force && now - lastAfTriggerAtMs < 600L) return
        if (now - lastAfTriggerAtMs < 350L) return
        lastAfTriggerAtMs = now
        try {
            builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_START)
            val startRequest = builder.build()
            builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
            session.capture(startRequest, captureCallback, handler)
            Log.i(TAG, "AF trigger START sent (faces=${lastFaceCount}, region=${meteredFace != null})")
            applyRepeatingRequest()
        } catch (_: CameraAccessException) {
            builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
        } catch (_: Exception) {
            builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
        }
    }

    private fun setDefaultMetering(builder: CaptureRequest.Builder) {
        val active = activeArray ?: return
        if (active.width() <= 0 || active.height() <= 0) return
        val full = MeteringRectangle(active, 1000)
        builder.set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(full))
        builder.set(CaptureRequest.CONTROL_AE_REGIONS, arrayOf(full))
    }

    private fun applyRepeatingRequest(): Boolean {
        val session = captureSession ?: return false
        val builder = requestBuilder ?: return false
        return try {
            builder.set(
                CaptureRequest.SCALER_CROP_REGION,
                cropRegionFor(zoom),
            )
            if (hasFlash) {
                builder.set(
                    CaptureRequest.FLASH_MODE,
                    if (torchOn) CaptureRequest.FLASH_MODE_TORCH else CaptureRequest.FLASH_MODE_OFF,
                )
            }
            session.setRepeatingRequest(builder.build(), captureCallback, handler)
            true
        } catch (e: CameraAccessException) {
            listener.onError(mapAccessError(e.reason))
            false
        } catch (_: Exception) {
            listener.onError(context.getString(R.string.error_camera_device))
            false
        }
    }

    private fun onImageAvailable(reader: ImageReader) {
        val image = try {
            reader.acquireLatestImage()
        } catch (_: IllegalStateException) {
            null
        } ?: return
        try {
            val now = SystemClock.elapsedRealtime()
            // The iQOO's HAL may emit 30 fps even when asked for a slower AE range, so pace
            // emitted frames with a drift-correcting schedule: 15/20/30 fps really means that.
            val interval = (1000L / fpsLimit).coerceAtLeast(8L)
            if (nextEmitAtMs != 0L && now + 2L < nextEmitAtMs) return
            if (nextEmitAtMs == 0L || now - nextEmitAtMs >= 2L * interval) {
                nextEmitAtMs = now + interval
            } else {
                nextEmitAtMs += interval
            }
            val buffer = image.planes[0].buffer
            val bytes = ByteArray(buffer.remaining())
            buffer.get(bytes)
            if (released) return
            listener.onFrame(
                Frame(
                    data = bytes,
                    seq = ++frameSeq,
                    timestampMs = System.currentTimeMillis(),
                    width = image.width,
                    height = image.height,
                ),
            )
        } finally {
            image.close()
        }
    }

    /**
     * Generic no-hardware fallback: a paced synthetic test pattern in the same JPEG frame shape
     * as Camera2. Keeps every Linux client, snapshot and the UI usable on emulators or devices
     * without a camera; real phones with cameras never enter this path.
     */
    private fun openSynthetic() {
        synthetic = true
        syntheticCounter = 0L
        cameraKey = "back"
        facing = Facing.BACK
        val landscapeW = when (quality) {
            Quality.LOW -> 640
            Quality.MEDIUM -> 960
            Quality.HIGH -> 1280
            Quality.ULTRA -> 1280
        }
        val landscapeH = ((landscapeW * 9 / 16) / 2) * 2
        val swap = rotationOffset % 180 != 0
        syntheticWidth = if (swap) landscapeH else landscapeW
        syntheticHeight = if (swap) landscapeW else landscapeH
        val option = CameraOption(key = "back", id = "synthetic", facing = Facing.BACK, focalLengthMm = 0f)
        cameras = listOf(option)
        listener.onOpening(cameras, "back", Facing.BACK)
        listener.onOpened(
            CameraInfo(
                activeKey = "back",
                facing = Facing.BACK,
                cameras = cameras,
                torchAvailable = false,
                maxZoom = 1f,
                width = syntheticWidth,
                height = syntheticHeight,
                faceAutoSupported = false,
                faceAutoEnabled = false,
                autoFocusAvailable = false,
                brightness = 0f,
                exposureEv = 0f,
                exposureMinEv = 0f,
                exposureMaxEv = 0f,
                lighting = "auto",
                lightingModes = listOf("auto"),
            ),
        )
        listener.onFaces(0)
        listener.onFocus("off")
        nextEmitAtMs = 0L
        handler.removeCallbacks(syntheticRunnable)
        handler.post(syntheticRunnable)
    }

    private val syntheticRunnable = object : Runnable {
        override fun run() {
            if (released || !synthetic) return
            val now = SystemClock.elapsedRealtime()
            val interval = (1000L / fpsLimit.coerceIn(5, 30)).coerceAtLeast(8L)
            if (nextEmitAtMs != 0L && now < nextEmitAtMs) {
                handler.postDelayed(this, (nextEmitAtMs - now).coerceAtLeast(2))
                return
            }
            if (nextEmitAtMs == 0L || now - nextEmitAtMs >= 2L * interval) nextEmitAtMs = now + interval
            else nextEmitAtMs += interval
            val bytes = renderSyntheticJpeg() ?: return
            frameSeq++
            listener.onFrame(
                Frame(
                    data = bytes,
                    seq = frameSeq,
                    timestampMs = System.currentTimeMillis(),
                    width = syntheticWidth,
                    height = syntheticHeight,
                ),
            )
            handler.postDelayed(this, 6)
        }
    }

    private fun renderSyntheticJpeg(): ByteArray? {
        try {
            val w = syntheticWidth
            val h = syntheticHeight
            val swap = rotationOffset % 180 != 0
            val landW = if (swap) h else w
            val landH = if (swap) w else h
            val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
            val canvas = Canvas(bmp)
            canvas.drawColor(Color.rgb(12, 16, 19))
            canvas.save()
            if (rotationOffset != 0) {
                canvas.translate(w / 2f, h / 2f)
                canvas.rotate(rotationOffset.toFloat())
                canvas.translate(-landW / 2f, -landH / 2f)
            }
            val idx = syntheticCounter++
            val phase = ((idx % 90L) / 90f)
            val bg = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                shader = LinearGradient(
                    0f, 0f, landW.toFloat(), landH.toFloat(),
                    intArrayOf(Color.rgb(23, 36, 42), Color.rgb(12, 17, 21)),
                    null, Shader.TileMode.CLAMP,
                )
            }
            canvas.drawRect(0f, 0f, landW.toFloat(), landH.toFloat(), bg)
            // Subtle moving portrait oval so viewer-side blur on Linux has something to soften.
            val oval = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.rgb(42, 63, 70) }
            canvas.drawOval(
                landW * 0.25f, landH * 0.16f, landW * 0.75f, landH * 0.62f, oval,
            )
            val orb = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = Color.rgb(95, 212, 196)
                alpha = 200
            }
            canvas.drawCircle(landW * (0.12f + 0.76f * phase), landH * 0.24f, landH * 0.075f, orb)
            val fg = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = Color.rgb(242, 242, 242)
                typeface = Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD)
            }
            fg.textSize = landH * 0.115f
            canvas.drawText("POCKETCAM", landW * 0.5f, landH * 0.72f, fg.apply {
                textAlign = Paint.Align.CENTER
            })
            val sub = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = Color.rgb(170, 180, 184)
                textAlign = Paint.Align.CENTER
                textSize = landH * 0.045f
            }
            canvas.drawText("Generic test pattern — no physical camera on this device", landW * 0.5f, landH * 0.79f, sub)
            val clock = SimpleDateFormat("HH:mm:ss", Locale.US).format(Date())
            canvas.drawText("${quality.key} · ${fpsLimit} fps · $clock · rotation $rotationOffset°", landW * 0.5f, landH * 0.86f, sub)
            canvas.drawRect(
                landW * 0.10f, landH * 0.90f, landW * (0.10f + 0.80f * phase), landH * 0.915f, orb,
            )
            canvas.restore()
            val out = ByteArrayOutputStream()
            bmp.compress(Bitmap.CompressFormat.JPEG, 90, out)
            bmp.recycle()
            return out.toByteArray()
        } catch (_: Exception) {
            return null
        }
    }

    private fun closeCamera() {
        synthetic = false
        handler.removeCallbacks(syntheticRunnable)
        generation++
        runCatching { captureSession?.close() }
        captureSession = null
        runCatching { cameraDevice?.close() }
        cameraDevice = null
        runCatching { imageReader?.close() }
        imageReader = null
        requestBuilder = null
        characteristics = null
        nextEmitAtMs = 0L
        autoFocusAvailable = false
        meteredFace = null
        lastAfLabel = ""
        lastFaceCount = -1
    }

    private fun cropRegionFor(normalizedZoom: Float): Rect {
        val active = characteristics?.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)
            ?: return Rect(0, 0, 1, 1)
        val ratio = 1f + (maxZoom - 1f) * normalizedZoom.coerceIn(0f, 1f)
        val width = (active.width() / ratio).roundToInt().coerceIn(1, active.width())
        val height = (active.height() / ratio).roundToInt().coerceIn(1, active.height())
        val left = active.left + (active.width() - width) / 2
        val top = active.top + (active.height() - height) / 2
        return Rect(left, top, left + width, top + height)
    }

    private fun chooseSize(sizes: List<Size>, quality: Quality): Size {
        val targetWidth = quality.targetWidth
        val targetHeight = quality.targetHeight
        val targetRatio = targetWidth.toDouble() / targetHeight
        val targetArea = targetWidth.toLong() * targetHeight
        return sizes.minByOrNull { size ->
            val ratio = size.width.toDouble() / size.height
            val ratioPenalty = abs(ratio - targetRatio) * 500_000.0
            val areaPenalty = abs(size.width.toLong() * size.height - targetArea) / 1000.0
            val orientationPenalty = if (size.width >= size.height) 0.0 else 2000.0
            ratioPenalty + areaPenalty + orientationPenalty
        } ?: sizes.first()
    }

    @Suppress("DEPRECATION") // defaultDisplay.rotation is still the simplest source in a Service.
    private fun jpegOrientation(chars: CameraCharacteristics, currentFacing: Facing): Int {
        val sensor = chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 0
        val rotation = try {
            val windowManager = context.getSystemService(Context.WINDOW_SERVICE) as WindowManager
            when (windowManager.defaultDisplay.rotation) {
                Surface.ROTATION_90 -> 90
                Surface.ROTATION_180 -> 180
                Surface.ROTATION_270 -> 270
                else -> 0
            }
        } catch (_: Exception) {
            0
        }
        return if (currentFacing == Facing.FRONT) {
            (sensor + rotation) % 360
        } else {
            (sensor - rotation + 360) % 360
        }
    }

    /**
     * Picks an AE range that respects [maxFps]: an exact fixed range such as [20,20] when offered,
     * otherwise the fastest range whose upper bound is still within the limit. If every range is
     * faster than the limit, uses the slowest one and drops the extra frames in [onImageAvailable].
     */
    private fun pickTargetFpsRange(chars: CameraCharacteristics, maxFps: Int): Range<Int>? {
        val ranges = chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)
            ?.toList()
            .orEmpty()
        if (ranges.isEmpty()) return null
        ranges.firstOrNull { it.lower == maxFps && it.upper == maxFps }?.let { return it }
        val within = ranges.filter { it.upper <= maxFps }
        if (within.isNotEmpty()) {
            return within.maxWithOrNull(compareBy<Range<Int>> { it.upper }.thenBy { it.lower })
        }
        return ranges.minByOrNull { it.upper }
    }

    private fun mapAccessError(reason: Int): String = context.getString(
        when (reason) {
            CameraAccessException.CAMERA_IN_USE,
            CameraAccessException.MAX_CAMERAS_IN_USE,
            -> R.string.error_camera_in_use
            CameraAccessException.CAMERA_DISABLED -> R.string.error_camera_disabled
            CameraAccessException.CAMERA_DISCONNECTED,
            CameraAccessException.CAMERA_ERROR,
            -> R.string.error_camera_device
            else -> R.string.error_camera_unknown
        },
        reason,
    )

    private fun mapDeviceError(error: Int): String = context.getString(
        when (error) {
            CameraDevice.StateCallback.ERROR_CAMERA_IN_USE,
            CameraDevice.StateCallback.ERROR_MAX_CAMERAS_IN_USE,
            -> R.string.error_camera_in_use
            CameraDevice.StateCallback.ERROR_CAMERA_DISABLED -> R.string.error_camera_disabled
            else -> R.string.error_camera_device
        },
    )

    private companion object {
        const val JPEG_QUALITY: Byte = 92

        const val TAG = "PocketCam"

        fun afStateLabel(state: Int): String = when (state) {
            CaptureRequest.CONTROL_AF_STATE_PASSIVE_SCAN,
            CaptureRequest.CONTROL_AF_STATE_ACTIVE_SCAN,
            -> "focusing"
            CaptureRequest.CONTROL_AF_STATE_FOCUSED_LOCKED,
            CaptureRequest.CONTROL_AF_STATE_PASSIVE_FOCUSED,
            -> "focused"
            CaptureRequest.CONTROL_AF_STATE_NOT_FOCUSED_LOCKED,
            CaptureRequest.CONTROL_AF_STATE_PASSIVE_UNFOCUSED,
            -> "not_focused"
            CaptureRequest.CONTROL_AF_STATE_INACTIVE -> "idle"
            else -> "idle"
        }

        val LIGHTING_OPTIONS = listOf(
            "auto" to CaptureRequest.CONTROL_AWB_MODE_AUTO,
            "daylight" to CaptureRequest.CONTROL_AWB_MODE_DAYLIGHT,
            "cloudy" to CaptureRequest.CONTROL_AWB_MODE_CLOUDY_DAYLIGHT,
            "incandescent" to CaptureRequest.CONTROL_AWB_MODE_INCANDESCENT,
            "fluorescent" to CaptureRequest.CONTROL_AWB_MODE_FLUORESCENT,
            "warm_fluorescent" to CaptureRequest.CONTROL_AWB_MODE_WARM_FLUORESCENT,
            "twilight" to CaptureRequest.CONTROL_AWB_MODE_TWILIGHT,
            "shade" to CaptureRequest.CONTROL_AWB_MODE_SHADE,
        )
    }
}
