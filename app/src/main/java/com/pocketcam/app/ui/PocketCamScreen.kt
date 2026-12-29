package com.pocketcam.app.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.graphics.BitmapFactory
import android.os.SystemClock
import java.util.Locale
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Check
import androidx.compose.material.icons.rounded.ContentCopy
import androidx.compose.material.icons.rounded.ErrorOutline
import androidx.compose.material.icons.rounded.Flip
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.RotateRight
import androidx.compose.material.icons.rounded.Stop
import androidx.compose.material.icons.rounded.Videocam
import androidx.compose.material.icons.rounded.Wifi
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.tooling.preview.Preview
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import com.pocketcam.app.R
import com.pocketcam.app.camera.CameraOption
import com.pocketcam.app.camera.Facing
import com.pocketcam.app.camera.Frame
import com.pocketcam.app.camera.Quality
import com.pocketcam.app.camera.RuntimeState
import com.pocketcam.app.ui.theme.LiveIndicator
import com.pocketcam.app.ui.theme.PocketCamTheme
import com.pocketcam.app.ui.theme.VideoBackground
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.filterNotNull
import kotlinx.coroutines.withContext
import kotlin.math.roundToInt

/**
 * One screen, two jobs: start the camera (idle) or monitor and control it while streaming.
 * All state is hoisted; this file contains no networking or camera code.
 */
@Composable
fun PocketCamScreen(
    state: RuntimeState,
    frames: StateFlow<Frame?>,
    hasCameraPermission: Boolean,
    permissionDenied: Boolean,
    onStart: () -> Unit,
    onStop: () -> Unit,
    onRetry: () -> Unit,
    onSelectCamera: (String) -> Unit,
    onTorchChange: (Boolean) -> Unit,
    onQualityChange: (Quality) -> Unit,
    onFpsLimitChange: (Int) -> Unit,
    onRotationChange: (Int) -> Unit,
    onFaceAutoChange: (Boolean) -> Unit,
    onFocusNow: () -> Unit,
    onLightingChange: (String) -> Unit,
    onBrightnessChange: (Float) -> Unit,
    onKeepScreenOnChange: (Boolean) -> Unit,
    onZoomChange: (Float) -> Unit,
    onOpenSettings: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Surface(
        modifier = modifier.fillMaxSize(),
        color = MaterialTheme.colorScheme.background,
    ) {
        if (state.running) {
            ActiveContent(
                state = state,
                frames = frames,
                onStop = onStop,
                onRetry = onRetry,
                onSelectCamera = onSelectCamera,
                onTorchChange = onTorchChange,
                onQualityChange = onQualityChange,
                onFpsLimitChange = onFpsLimitChange,
                onRotationChange = onRotationChange,
                onFaceAutoChange = onFaceAutoChange,
                onFocusNow = onFocusNow,
                onLightingChange = onLightingChange,
                onBrightnessChange = onBrightnessChange,
                onKeepScreenOnChange = onKeepScreenOnChange,
                onZoomChange = onZoomChange,
            )
        } else {
            IdleContent(
                state = state,
                hasCameraPermission = hasCameraPermission,
                permissionDenied = permissionDenied,
                onStart = onStart,
                onOpenSettings = onOpenSettings,
            )
        }
    }
}

@Composable
private fun IdleContent(
    state: RuntimeState,
    hasCameraPermission: Boolean,
    permissionDenied: Boolean,
    onStart: () -> Unit,
    onOpenSettings: () -> Unit,
) {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .windowInsetsPadding(WindowInsets.safeDrawing)
            .padding(horizontal = 16.dp, vertical = 12.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Box(modifier = Modifier.fillMaxWidth().widthIn(max = 720.dp)) {
            AppHeader(state = state)
        }
        Spacer(Modifier.height(24.dp))
        Column(
            modifier = Modifier.widthIn(max = 560.dp).fillMaxWidth(),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            if (!hasCameraPermission && permissionDenied) {
                PermissionCard(onOpenSettings = onOpenSettings)
                Spacer(Modifier.height(16.dp))
            }
            if (state.error != null) {
                ErrorNotice(message = state.error)
                Spacer(Modifier.height(16.dp))
            }
            Surface(
                modifier = Modifier.size(96.dp),
                shape = CircleShape,
                color = MaterialTheme.colorScheme.primaryContainer,
                contentColor = MaterialTheme.colorScheme.onPrimaryContainer,
            ) {
                Box(contentAlignment = Alignment.Center) {
                    Icon(
                        imageVector = Icons.Rounded.Videocam,
                        contentDescription = null,
                        modifier = Modifier.size(48.dp),
                    )
                }
            }
            Spacer(Modifier.height(20.dp))
            Text(
                text = stringResource(R.string.idle_title),
                style = MaterialTheme.typography.headlineMedium,
                fontWeight = FontWeight.SemiBold,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(10.dp))
            Text(
                text = stringResource(R.string.idle_body),
                style = MaterialTheme.typography.bodyLarge,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(20.dp))
            Surface(
                modifier = Modifier.fillMaxWidth(),
                shape = MaterialTheme.shapes.large,
                color = MaterialTheme.colorScheme.surfaceContainerLow,
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth().padding(16.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Icon(
                        imageVector = Icons.Rounded.Wifi,
                        contentDescription = null,
                        tint = MaterialTheme.colorScheme.primary,
                        modifier = Modifier.size(22.dp),
                    )
                    Spacer(Modifier.size(12.dp))
                    Text(
                        text = stringResource(R.string.idle_hint),
                        style = MaterialTheme.typography.bodyMedium,
                    )
                }
            }
            Spacer(Modifier.height(24.dp))
            Button(
                onClick = onStart,
                modifier = Modifier.fillMaxWidth().heightIn(min = 56.dp),
                contentPadding = PaddingValues(horizontal = 24.dp, vertical = 14.dp),
            ) {
                Icon(
                    imageVector = Icons.Rounded.Videocam,
                    contentDescription = null,
                    modifier = Modifier.size(20.dp),
                )
                Spacer(Modifier.size(8.dp))
                Text(text = stringResource(R.string.start_camera), style = MaterialTheme.typography.titleMedium)
            }
        }
    }
}

@Composable
private fun ActiveContent(
    state: RuntimeState,
    frames: StateFlow<Frame?>,
    onStop: () -> Unit,
    onRetry: () -> Unit,
    onSelectCamera: (String) -> Unit,
    onTorchChange: (Boolean) -> Unit,
    onQualityChange: (Quality) -> Unit,
    onFpsLimitChange: (Int) -> Unit,
    onRotationChange: (Int) -> Unit,
    onFaceAutoChange: (Boolean) -> Unit,
    onFocusNow: () -> Unit,
    onLightingChange: (String) -> Unit,
    onBrightnessChange: (Float) -> Unit,
    onKeepScreenOnChange: (Boolean) -> Unit,
    onZoomChange: (Float) -> Unit,
) {
    BoxWithConstraints(
        modifier = Modifier
            .fillMaxSize()
            .windowInsetsPadding(WindowInsets.safeDrawing),
    ) {
        val expanded = maxWidth >= 840.dp
        if (expanded) {
            Column(
                modifier = Modifier.fillMaxSize().padding(horizontal = 24.dp, vertical = 16.dp),
            ) {
                AppHeader(state = state)
                Spacer(Modifier.height(20.dp))
                Row(
                    modifier = Modifier.fillMaxSize(),
                    horizontalArrangement = Arrangement.spacedBy(24.dp),
                ) {
                    Column(
                        modifier = Modifier
                            .weight(1.25f)
                            .fillMaxHeight()
                            .verticalScroll(rememberScrollState()),
                    ) {
                        CameraPreview(
                            frames = frames,
                            state = state,
                            onRetry = onRetry,
                            onRotationChange = onRotationChange,
                            onZoomChange = onZoomChange,
                        )
                        Spacer(Modifier.height(16.dp))
                        AddressCard(state = state)
                        Spacer(Modifier.height(12.dp))
                        FooterNote()
                    }
                    Column(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxHeight()
                            .verticalScroll(rememberScrollState()),
                    ) {
                        RemoteControlsCard(
                            state = state,
                            onSelectCamera = onSelectCamera,
                            onTorchChange = onTorchChange,
                            onQualityChange = onQualityChange,
                            onFpsLimitChange = onFpsLimitChange,
                            onFaceAutoChange = onFaceAutoChange,
                            onFocusNow = onFocusNow,
                            onLightingChange = onLightingChange,
                            onBrightnessChange = onBrightnessChange,
                            onKeepScreenOnChange = onKeepScreenOnChange,
                        )
                        Spacer(Modifier.height(16.dp))
                        StopButton(onStop = onStop)
                    }
                }
            }
        } else {
            Column(
                modifier = Modifier
                    .fillMaxSize()
                    .verticalScroll(rememberScrollState())
                    .padding(horizontal = 16.dp, vertical = 12.dp),
            ) {
                AppHeader(state = state)
                Spacer(Modifier.height(16.dp))
                CameraPreview(
                            frames = frames,
                            state = state,
                            onRetry = onRetry,
                            onRotationChange = onRotationChange,
                            onZoomChange = onZoomChange,
                        )
                Spacer(Modifier.height(14.dp))
                RemoteControlsCard(
                    state = state,
                    onSelectCamera = onSelectCamera,
                    onTorchChange = onTorchChange,
                    onQualityChange = onQualityChange,
                    onFpsLimitChange = onFpsLimitChange,
                    onFaceAutoChange = onFaceAutoChange,
                    onFocusNow = onFocusNow,
                    onLightingChange = onLightingChange,
                    onBrightnessChange = onBrightnessChange,
                    onKeepScreenOnChange = onKeepScreenOnChange,
                )
                Spacer(Modifier.height(14.dp))
                StopButton(onStop = onStop)
                Spacer(Modifier.height(14.dp))
                AddressCard(state = state)
                Spacer(Modifier.height(10.dp))
                FooterNote()
            }
        }
    }
}

@Composable
private fun AppHeader(state: RuntimeState, modifier: Modifier = Modifier) {
    Row(
        modifier = modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Surface(
            modifier = Modifier.size(40.dp),
            shape = CircleShape,
            color = MaterialTheme.colorScheme.primary,
            contentColor = MaterialTheme.colorScheme.onPrimary,
        ) {
            Box(contentAlignment = Alignment.Center) {
                Icon(
                    imageVector = Icons.Rounded.Videocam,
                    contentDescription = null,
                    modifier = Modifier.size(22.dp),
                )
            }
        }
        Spacer(Modifier.size(12.dp))
        Text(
            text = stringResource(R.string.app_name),
            style = MaterialTheme.typography.titleLarge,
            fontWeight = FontWeight.SemiBold,
        )
    }
}

@Composable
private fun StatusBadge(state: RuntimeState) {
    val containerColor: Color
    val contentColor: Color
    val dotColor: Color
    val label: String
    when {
        state.error != null -> {
            containerColor = MaterialTheme.colorScheme.errorContainer
            contentColor = MaterialTheme.colorScheme.onErrorContainer
            dotColor = MaterialTheme.colorScheme.error
            label = stringResource(R.string.status_error)
        }
        state.cameraReady -> {
            containerColor = MaterialTheme.colorScheme.primaryContainer
            contentColor = MaterialTheme.colorScheme.onPrimaryContainer
            dotColor = MaterialTheme.colorScheme.tertiary
            label = stringResource(R.string.status_live)
        }
        else -> {
            containerColor = MaterialTheme.colorScheme.secondaryContainer
            contentColor = MaterialTheme.colorScheme.onSecondaryContainer
            dotColor = contentColor
            label = stringResource(R.string.status_starting)
        }
    }
    Surface(shape = CircleShape, color = containerColor, contentColor = contentColor) {
        Row(
            modifier = Modifier.padding(horizontal = 12.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Box(Modifier.size(8.dp).clip(CircleShape).background(dotColor))
            Spacer(Modifier.size(6.dp))
            Text(text = label, style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.Medium)
        }
    }
}

@Composable
private fun PermissionCard(onOpenSettings: () -> Unit) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        shape = MaterialTheme.shapes.large,
        colors = CardDefaults.cardColors(
            containerColor = MaterialTheme.colorScheme.errorContainer,
            contentColor = MaterialTheme.colorScheme.onErrorContainer,
        ),
    ) {
        Column(
            modifier = Modifier.padding(18.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Icon(
                    imageVector = Icons.Rounded.Lock,
                    contentDescription = null,
                    modifier = Modifier.size(20.dp),
                )
                Spacer(Modifier.size(8.dp))
                Text(
                    text = stringResource(R.string.permission_title),
                    style = MaterialTheme.typography.titleMedium,
                    fontWeight = FontWeight.SemiBold,
                )
            }
            Text(
                text = stringResource(R.string.permission_body),
                style = MaterialTheme.typography.bodyMedium,
            )
            OutlinedButton(onClick = onOpenSettings) {
                Text(text = stringResource(R.string.open_settings))
            }
        }
    }
}

@Composable
private fun ErrorNotice(message: String, modifier: Modifier = Modifier) {
    Card(
        modifier = modifier.fillMaxWidth(),
        shape = MaterialTheme.shapes.large,
        colors = CardDefaults.cardColors(
            containerColor = MaterialTheme.colorScheme.errorContainer,
            contentColor = MaterialTheme.colorScheme.onErrorContainer,
        ),
    ) {
        Row(
            modifier = Modifier.padding(16.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Icon(
                imageVector = Icons.Rounded.ErrorOutline,
                contentDescription = null,
                modifier = Modifier.size(22.dp),
            )
            Spacer(Modifier.size(10.dp))
            Text(text = message, style = MaterialTheme.typography.bodyMedium)
        }
    }
}

@Composable
private fun CameraPreview(
    frames: StateFlow<Frame?>,
    state: RuntimeState,
    onRetry: () -> Unit,
    onRotationChange: (Int) -> Unit,
    onZoomChange: (Float) -> Unit,
    modifier: Modifier = Modifier,
) {
    var bitmap by remember { mutableStateOf<ImageBitmap?>(null) }
    var mirrored by rememberSaveable { mutableStateOf(false) }
    var pinchZoom by remember { mutableStateOf<Float?>(null) }
    val zoomRatio = pinchZoom ?: state.zoomRatio
    val latestZoomRatio by rememberUpdatedState(state.zoomRatio)
    val latestMaxZoom by rememberUpdatedState(state.maxZoom)
    val rotationDescription = stringResource(R.string.rotate_action)
    val zoomDescription = stringResource(R.string.zoom_label)
    val mirrorDescription = stringResource(R.string.mirror_preview_action)
    val zoomResetAction = stringResource(R.string.zoom_reset_action)
    LaunchedEffect(pinchZoom) {
        val target = pinchZoom ?: return@LaunchedEffect
        delay(120)
        if (latestMaxZoom > 1.001f) {
            onZoomChange(((target - 1f) / (latestMaxZoom - 1f)).coerceIn(0f, 1f))
        }
        delay(450)
        if (pinchZoom == target) pinchZoom = null
    }
    val lifecycleOwner = LocalLifecycleOwner.current
    LaunchedEffect(frames, state.running, lifecycleOwner) {
        if (!state.running) {
            bitmap = null
            return@LaunchedEffect
        }
        // Only decode while the Activity is actually visible: screen-off/background streaming
        // must not keep decoding multi-megapixel JPEGs on the phone.
        lifecycleOwner.lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
            var lastDecodeAt = 0L
            frames.filterNotNull().collect { frame ->
                val now = SystemClock.elapsedRealtime()
                // The preview is small; ~9 updates/s looks live and costs a fraction of the CPU.
                if (now - lastDecodeAt < PREVIEW_MIN_INTERVAL_MS) return@collect
                lastDecodeAt = now
                val decoded = withContext(Dispatchers.Default) {
                    val maxDim = maxOf(frame.width, frame.height)
                    val options = BitmapFactory.Options().apply {
                        inSampleSize = when {
                            maxDim > 3000 -> 8
                            maxDim > 1400 -> 4
                            maxDim > 720 -> 2
                            else -> 1
                        }
                    }
                    BitmapFactory.decodeByteArray(frame.data, 0, frame.data.size, options)?.asImageBitmap()
                }
                if (decoded != null) bitmap = decoded
            }
        }
    }
    val currentBitmap = bitmap
    val textColor = MaterialTheme.colorScheme.inverseOnSurface
    Box(
        modifier = modifier
            .fillMaxWidth()
            .aspectRatio(16f / 9f)
            .clip(RoundedCornerShape(24.dp))
            .background(VideoBackground)
            .pointerInput(Unit) {
                detectTransformGestures { _, _, zoomChange, _ ->
                    if (!state.cameraReady || latestMaxZoom <= 1.001f) return@detectTransformGestures
                    val base = pinchZoom ?: latestZoomRatio
                    pinchZoom = (base * zoomChange).coerceIn(1f, latestMaxZoom)
                }
            },
        contentAlignment = Alignment.Center,
    ) {
        when {
            state.error != null -> {
                Column(
                    modifier = Modifier.padding(20.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Icon(
                        imageVector = Icons.Rounded.ErrorOutline,
                        contentDescription = null,
                        tint = textColor,
                        modifier = Modifier.size(34.dp),
                    )
                    Spacer(Modifier.height(8.dp))
                    Text(
                        text = stringResource(R.string.camera_error_title),
                        style = MaterialTheme.typography.titleMedium,
                        color = textColor,
                    )
                    Spacer(Modifier.height(4.dp))
                    Text(
                        text = state.error,
                        style = MaterialTheme.typography.bodySmall,
                        color = textColor.copy(alpha = 0.8f),
                        textAlign = TextAlign.Center,
                        maxLines = 3,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Spacer(Modifier.height(12.dp))
                    FilledTonalButton(onClick = onRetry) {
                        Icon(
                            imageVector = Icons.Rounded.Refresh,
                            contentDescription = null,
                            modifier = Modifier.size(18.dp),
                        )
                        Spacer(Modifier.size(8.dp))
                        Text(text = stringResource(R.string.retry))
                    }
                }
            }
            (state.cameraReady || state.startingCamera) && currentBitmap != null -> {
                Image(
                    bitmap = currentBitmap,
                    contentDescription = stringResource(R.string.preview_description),
                    modifier = Modifier
                        .fillMaxSize()
                        .graphicsLayer { scaleX = if (mirrored) -1f else 1f },
                    contentScale = ContentScale.Fit,
                )
                if (state.startingCamera) {
                    Box(
                        modifier = Modifier
                            .fillMaxSize()
                            .background(Color(0x400E0E10)),
                    )
                }
                PreviewStatusChip(
                    state = state,
                    modifier = Modifier.align(Alignment.TopStart).padding(12.dp),
                )
                Column(
                    modifier = Modifier
                        .align(Alignment.TopEnd)
                        .padding(10.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    Box(
                        modifier = Modifier
                            .size(38.dp)
                            .clip(CircleShape)
                            .background(Color(0x990E0E10))
                            .clickable(
                                enabled = state.cameraReady,
                                onClickLabel = rotationDescription,
                            ) { onRotationChange((state.rotation + 90) % 360) }
                            .semantics { contentDescription = rotationDescription },
                        contentAlignment = Alignment.Center,
                    ) {
                        Icon(
                            imageVector = Icons.Rounded.RotateRight,
                            contentDescription = null,
                            tint = Color(0xFFEDEDED),
                            modifier = Modifier.size(20.dp),
                        )
                    }
                    Box(
                        modifier = Modifier
                            .size(38.dp)
                            .clip(CircleShape)
                            .background(Color(0x990E0E10))
                            .clickable(
                                enabled = state.cameraReady,
                                onClickLabel = mirrorDescription,
                            ) { mirrored = !mirrored }
                            .semantics {
                                contentDescription = mirrorDescription
                                selected = mirrored
                            },
                        contentAlignment = Alignment.Center,
                    ) {
                        Icon(
                            imageVector = Icons.Rounded.Flip,
                            contentDescription = null,
                            tint = if (mirrored) MaterialTheme.colorScheme.tertiary else Color(0xFFEDEDED),
                            modifier = Modifier.size(20.dp),
                        )
                    }
                }
                if (zoomRatio > 1.01f) {
                    Surface(
                        modifier = Modifier
                            .align(Alignment.BottomEnd)
                            .padding(12.dp)
                            .clickable(
                                enabled = state.cameraReady,
                                onClickLabel = zoomResetAction,
                            ) { pinchZoom = null; onZoomChange(0f) }
                            .semantics { contentDescription = zoomDescription },
                        shape = RoundedCornerShape(50),
                        color = Color(0xB30E0E10),
                    ) {
                        Text(
                            text = String.format(Locale.US, "%.1f×", zoomRatio),
                            style = MaterialTheme.typography.labelMedium,
                            fontWeight = FontWeight.SemiBold,
                            color = Color(0xFFEDEDED),
                            modifier = Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                        )
                    }
                }
            }
            else -> {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    CircularProgressIndicator(
                        color = textColor,
                        strokeWidth = 3.dp,
                        modifier = Modifier.size(32.dp),
                    )
                    Spacer(Modifier.height(12.dp))
                    Text(
                        text = stringResource(R.string.preview_starting),
                        style = MaterialTheme.typography.bodyMedium,
                        color = textColor,
                    )
                }
            }
        }
    }
}

@Composable
private fun PreviewStatusChip(state: RuntimeState, modifier: Modifier = Modifier) {
    val fpsText = if (state.fps > 0.5f) {
        String.format(Locale.US, "%d fps", state.fps.roundToInt())
    } else {
        "-- fps"
    }
    val resText = if (state.frameWidth > 0) "${state.frameWidth}×${state.frameHeight}" else ""
    Surface(
        modifier = modifier,
        shape = CircleShape,
        color = MaterialTheme.colorScheme.scrim.copy(alpha = 0.62f),
        contentColor = MaterialTheme.colorScheme.inverseOnSurface,
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 10.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Box(
                Modifier
                    .size(8.dp)
                    .clip(CircleShape)
                    .background(if (state.cameraReady) LiveIndicator else MaterialTheme.colorScheme.outline),
            )
            Spacer(Modifier.size(6.dp))
            Text(
                text = if (state.cameraReady) "LIVE" else "STARTING",
                style = MaterialTheme.typography.labelMedium,
                fontWeight = FontWeight.SemiBold,
            )
            if (state.cameraReady) {
                Spacer(Modifier.size(8.dp))
                Text(
                    text = fpsText,
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.inverseOnSurface.copy(alpha = 0.82f),
                )
                if (resText.isNotEmpty()) {
                    Spacer(Modifier.size(8.dp))
                    Text(
                        text = resText,
                        style = MaterialTheme.typography.labelMedium,
                        color = MaterialTheme.colorScheme.inverseOnSurface.copy(alpha = 0.82f),
                    )
                }
            }
        }
    }
}

@Composable
private fun AddressCard(state: RuntimeState, modifier: Modifier = Modifier) {
    Card(
        modifier = modifier.fillMaxWidth(),
        shape = MaterialTheme.shapes.large,
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainerLow),
    ) {
        Column(modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 10.dp)) {
            CopyRow(
                icon = Icons.Rounded.Wifi,
                label = stringResource(R.string.address_label),
                value = state.url,
                display = state.url ?: stringResource(R.string.address_unavailable),
                copyDescription = stringResource(R.string.copy_address_description),
                monospace = true,
            )
            HorizontalDivider(
                modifier = Modifier.padding(vertical = 2.dp),
                color = MaterialTheme.colorScheme.outlineVariant,
            )
            CopyRow(
                icon = Icons.Rounded.Lock,
                label = stringResource(R.string.pairing_code_label),
                value = state.token.takeIf { it.isNotBlank() },
                display = state.token.ifBlank { stringResource(R.string.pairing_code_placeholder) },
                copyDescription = stringResource(R.string.copy_code_description),
                monospace = true,
                letterSpacing = 2.sp,
            )
        }
    }
}

@Composable
private fun CopyRow(
    icon: ImageVector,
    label: String,
    value: String?,
    display: String,
    copyDescription: String,
    monospace: Boolean,
    letterSpacing: androidx.compose.ui.unit.TextUnit = androidx.compose.ui.unit.TextUnit.Unspecified,
) {
    val context = LocalContext.current
    var copied by remember { mutableStateOf(false) }
    LaunchedEffect(copied) {
        if (copied) {
            delay(1600)
            copied = false
        }
    }
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(
            imageVector = icon,
            contentDescription = null,
            tint = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.size(20.dp),
        )
        Spacer(Modifier.size(12.dp))
        Column(modifier = Modifier.weight(1f)) {
            Text(
                text = label,
                style = MaterialTheme.typography.labelMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Text(
                text = display,
                style = MaterialTheme.typography.titleMedium,
                fontWeight = FontWeight.Medium,
                fontFamily = if (monospace) FontFamily.Monospace else FontFamily.Default,
                letterSpacing = letterSpacing,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
        IconButton(
            onClick = {
                if (value != null) {
                    val clipboard = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
                    clipboard.setPrimaryClip(ClipData.newPlainText(label, value))
                    copied = true
                }
            },
            enabled = value != null,
        ) {
            Icon(
                imageVector = if (copied) Icons.Rounded.Check else Icons.Rounded.ContentCopy,
                contentDescription = if (copied) stringResource(R.string.copied) else copyDescription,
                tint = if (copied) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
private fun RemoteControlsCard(
    state: RuntimeState,
    onSelectCamera: (String) -> Unit,
    onTorchChange: (Boolean) -> Unit,
    onQualityChange: (Quality) -> Unit,
    onFpsLimitChange: (Int) -> Unit,
    onFaceAutoChange: (Boolean) -> Unit,
    onFocusNow: () -> Unit,
    onLightingChange: (String) -> Unit,
    onBrightnessChange: (Float) -> Unit,
    onKeepScreenOnChange: (Boolean) -> Unit,
    modifier: Modifier = Modifier,
) {
    val torchDescription = stringResource(R.string.torch_label)
    val faceAutoDescription = stringResource(R.string.face_auto_label)
    val keepScreenOnDescription = stringResource(R.string.keep_screen_on_label)
    var deckTab by remember { mutableStateOf(0) }
    Card(
        modifier = modifier.fillMaxWidth(),
        shape = MaterialTheme.shapes.large,
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainerLow),
    ) {
        Column(
            modifier = Modifier.padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            StatsRow(state = state)
            ChoiceButtons(
                options = state.cameras,
                selected = state.cameras.firstOrNull { it.key == state.activeCameraKey },
                enabled = state.cameraReady,
                onSelect = { onSelectCamera(it.key) },
                label = { cameraLabel(it.key) },
            )
            ChoiceButtons(
                options = listOf(0, 1, 2),
                selected = deckTab,
                enabled = true,
                onSelect = { deckTab = it },
                label = { stringResource(deckLabel(it)) },
            )
            when (deckTab) {
                0 -> {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = stringResource(R.string.torch_label),
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.Medium,
                            )
                            if (!state.torchAvailable) {
                                Spacer(Modifier.height(2.dp))
                                Text(
                                    text = stringResource(R.string.torch_unavailable),
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                                )
                            }
                        }
                        Switch(
                            checked = state.torchOn,
                            onCheckedChange = onTorchChange,
                            enabled = state.cameraReady && state.torchAvailable,
                            modifier = Modifier.semantics { contentDescription = torchDescription },
                        )
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = stringResource(R.string.face_auto_label),
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.Medium,
                            )
                            Spacer(Modifier.height(2.dp))
                            Text(
                                text = faceAutoStatusText(state),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                        Switch(
                            checked = state.faceAuto && state.faceAutoAvailable,
                            onCheckedChange = onFaceAutoChange,
                            enabled = state.cameraReady && state.faceAutoAvailable,
                            modifier = Modifier.semantics { contentDescription = faceAutoDescription },
                        )
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = stringResource(R.string.focus_label),
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.Medium,
                            )
                            Spacer(Modifier.height(2.dp))
                            Text(
                                text = focusStatusText(state),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                        OutlinedButton(
                            onClick = onFocusNow,
                            enabled = state.cameraReady && state.autoFocusAvailable,
                            contentPadding = PaddingValues(horizontal = 14.dp, vertical = 8.dp),
                        ) {
                            Text(text = stringResource(R.string.focus_now))
                        }
                    }
                }
                1 -> {
                    if (state.lightingModes.isNotEmpty()) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text(
                                    text = stringResource(R.string.lighting_label),
                                    style = MaterialTheme.typography.titleSmall,
                                    fontWeight = FontWeight.Medium,
                                )
                                Spacer(Modifier.height(2.dp))
                                Text(
                                    text = stringResource(R.string.lighting_cycle_hint),
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                                )
                            }
                            OutlinedButton(
                                onClick = {
                                    val modes = state.lightingModes
                                    if (modes.size > 1) {
                                        val index = modes.indexOf(state.lighting).coerceAtLeast(0)
                                        onLightingChange(modes[(index + 1) % modes.size])
                                    }
                                },
                                enabled = state.cameraReady && state.lightingModes.size > 1,
                                contentPadding = PaddingValues(horizontal = 14.dp, vertical = 8.dp),
                            ) {
                                Text(text = stringResource(lightingLabel(state.lighting)))
                            }
                        }
                    }
                    BrightnessControl(state = state, onBrightnessChange = onBrightnessChange)
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = stringResource(R.string.keep_screen_on_label),
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.Medium,
                            )
                            Spacer(Modifier.height(2.dp))
                            Text(
                                text = stringResource(R.string.keep_screen_on_hint),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                        Switch(
                            checked = state.keepScreenOn,
                            onCheckedChange = onKeepScreenOnChange,
                            modifier = Modifier.semantics { contentDescription = keepScreenOnDescription },
                        )
                    }
                }
                else -> {
                    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        SectionLabel(text = stringResource(R.string.quality_label))
                        ChoiceButtons(
                            options = Quality.entries.toList(),
                            selected = state.quality,
                            enabled = state.cameraReady,
                            onSelect = onQualityChange,
                            label = { stringResource(qualityLabel(it)) },
                        )
                    }
                    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        SectionLabel(text = stringResource(R.string.fps_limit_label))
                        ChoiceButtons(
                            options = RuntimeState.FPS_LIMITS,
                            selected = state.fpsLimit,
                            enabled = state.cameraReady,
                            onSelect = onFpsLimitChange,
                            label = { stringResource(fpsLimitLabel(it)) },
                        )
                    }
                    Text(
                        text = stringResource(R.string.stream_hint),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }        }
    }
}

private fun deckLabel(tab: Int): Int = when (tab) {
    0 -> R.string.deck_camera
    1 -> R.string.deck_look
    else -> R.string.deck_stream
}

@Composable
private fun faceAutoStatusText(state: RuntimeState): String = when {
    !state.faceAutoAvailable -> stringResource(R.string.face_auto_unavailable)
    !state.faceAuto -> stringResource(R.string.face_auto_off)
    state.faceCount == 0 -> stringResource(R.string.face_auto_searching)
    !state.autoFocusAvailable && state.faceCount == 1 ->
        stringResource(R.string.face_auto_exposure_one)
    !state.autoFocusAvailable -> stringResource(R.string.face_auto_exposure_many, state.faceCount)
    state.afState == "focusing" && state.faceCount == 1 ->
        stringResource(R.string.face_auto_focusing_one)
    state.afState == "focusing" -> stringResource(R.string.face_auto_focusing_many, state.faceCount)
    state.afState == "focused" && state.faceCount == 1 ->
        stringResource(R.string.face_auto_focused_one)
    state.afState == "focused" -> stringResource(R.string.face_auto_focused_many, state.faceCount)
    state.faceCount == 1 -> stringResource(R.string.face_auto_one)
    else -> stringResource(R.string.face_auto_many, state.faceCount)
}

@Composable
private fun focusStatusText(state: RuntimeState): String = when {
    !state.autoFocusAvailable -> stringResource(R.string.focus_fixed)
    !state.cameraReady -> stringResource(R.string.focus_idle)
    else -> when (state.afState) {
        "focusing" -> stringResource(R.string.focus_focusing)
        "focused" -> stringResource(R.string.focus_focused)
        "not_focused" -> stringResource(R.string.focus_not_focused)
        else -> stringResource(R.string.focus_idle)
    }
}

@Composable
private fun BrightnessControl(state: RuntimeState, onBrightnessChange: (Float) -> Unit) {
    val available = state.cameraReady && (state.exposureMaxEv > 0f || state.exposureMinEv < 0f)
    var dragging by remember { mutableStateOf(false) }
    var dragValue by remember { mutableStateOf(0f) }
    val value = (if (dragging) dragValue else state.brightness).coerceIn(-1f, 1f)
    val ev = if (value >= 0f) value * state.exposureMaxEv else value * kotlin.math.abs(state.exposureMinEv)
    val brightnessDescription = stringResource(R.string.brightness_label)
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            SectionLabel(text = stringResource(R.string.brightness_label))
            Text(
                text = if (available || dragging) String.format(Locale.US, "%+.1f EV", ev) else stringResource(R.string.fps_placeholder),
                style = MaterialTheme.typography.titleSmall,
                fontWeight = FontWeight.Medium,
            )
        }
        Slider(
            value = value,
            onValueChange = {
                dragging = true
                dragValue = it
            },
            onValueChangeFinished = {
                dragging = false
                onBrightnessChange(dragValue)
            },
            enabled = available,
            valueRange = -1f..1f,
            modifier = Modifier
                .fillMaxWidth()
                .semantics { contentDescription = brightnessDescription },
        )
        if (!available) {
            Text(
                text = stringResource(R.string.brightness_unavailable),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

private fun lightingLabel(key: String): Int = when (key) {
    "auto" -> R.string.lighting_auto
    "daylight" -> R.string.lighting_daylight
    "cloudy" -> R.string.lighting_cloudy
    "incandescent" -> R.string.lighting_incandescent
    "fluorescent" -> R.string.lighting_fluorescent
    "warm_fluorescent" -> R.string.lighting_warm_fluorescent
    "twilight" -> R.string.lighting_twilight
    "shade" -> R.string.lighting_shade
    else -> R.string.lighting_auto
}

@Composable
private fun StatsRow(state: RuntimeState) {
    val fpsText = if (state.fps > 0.05f) {
        stringResource(R.string.fps_value, state.fps.roundToInt())
    } else {
        stringResource(R.string.fps_placeholder)
    }
    val resolutionText = if (state.frameWidth > 0) {
        stringResource(R.string.resolution_value, state.frameWidth, state.frameHeight)
    } else {
        stringResource(R.string.fps_placeholder)
    }
    Text(
        text = stringResource(R.string.stats_line, state.clients, fpsText, resolutionText),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
        maxLines = 1,
        overflow = TextOverflow.Ellipsis,
    )
}

@Composable
private fun StatTile(label: String, value: String, modifier: Modifier = Modifier) {
    Surface(
        modifier = modifier,
        shape = RoundedCornerShape(16.dp),
        color = MaterialTheme.colorScheme.surfaceContainerHighest,
    ) {
        Column(modifier = Modifier.padding(horizontal = 10.dp, vertical = 10.dp)) {
            Text(
                text = value,
                style = MaterialTheme.typography.titleSmall,
                fontWeight = FontWeight.SemiBold,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            Spacer(Modifier.height(2.dp))
            Text(
                text = label,
                style = MaterialTheme.typography.labelSmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
    }
}

@Composable
private fun SectionLabel(text: String) {
    Text(
        text = text,
        style = MaterialTheme.typography.labelLarge,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
}

@Composable
private fun <T> ChoiceButtons(
    options: List<T>,
    selected: T?,
    enabled: Boolean,
    onSelect: (T) -> Unit,
    label: @Composable (T) -> String,
    modifier: Modifier = Modifier,
) {
    Row(
        modifier = modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        options.forEach { option ->
            val isSelected = option == selected
            val buttonModifier = Modifier.weight(1f).semantics { this.selected = isSelected }
            val contentPadding = PaddingValues(horizontal = 8.dp, vertical = 8.dp)
            val onClick = { if (!isSelected) onSelect(option) }
            if (isSelected) {
                FilledTonalButton(
                    onClick = onClick,
                    enabled = enabled,
                    modifier = buttonModifier,
                    contentPadding = contentPadding,
                ) {
                    Text(text = label(option), maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            } else {
                OutlinedButton(
                    onClick = onClick,
                    enabled = enabled,
                    modifier = buttonModifier,
                    contentPadding = contentPadding,
                ) {
                    Text(text = label(option), maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            }
        }
    }
}

@Composable
private fun ZoomControl(
    state: RuntimeState,
    onZoomChange: (Float) -> Unit,
    modifier: Modifier = Modifier,
) {
    val zoomAvailable = state.cameraReady && state.maxZoom > 1.001f
    val zoomDescription = stringResource(R.string.zoom_label)
    var dragging by remember { mutableStateOf(false) }
    var dragValue by remember { mutableStateOf(0f) }
    val effectiveZoom = if (dragging) dragValue else state.zoom
    val ratio = 1f + (state.maxZoom - 1f) * effectiveZoom
    Column(modifier = modifier.fillMaxWidth()) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            SectionLabel(text = stringResource(R.string.zoom_label))
            Text(
                text = stringResource(R.string.zoom_value, ratio),
                style = MaterialTheme.typography.titleSmall,
                fontWeight = FontWeight.Medium,
            )
        }
        Slider(
            value = effectiveZoom.coerceIn(0f, 1f),
            onValueChange = {
                dragging = true
                dragValue = it
            },
            onValueChangeFinished = {
                dragging = false
                onZoomChange(dragValue)
            },
            enabled = zoomAvailable,
            valueRange = 0f..1f,
            modifier = Modifier
                .fillMaxWidth()
                .semantics { contentDescription = zoomDescription },
        )
        if (!zoomAvailable) {
            Text(
                text = stringResource(R.string.zoom_unavailable),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
private fun StopButton(onStop: () -> Unit, modifier: Modifier = Modifier) {
    Button(
        onClick = onStop,
        modifier = modifier.fillMaxWidth().heightIn(min = 56.dp),
        contentPadding = PaddingValues(horizontal = 24.dp, vertical = 14.dp),
    ) {
        Icon(
            imageVector = Icons.Rounded.Stop,
            contentDescription = null,
            modifier = Modifier.size(20.dp),
        )
        Spacer(Modifier.size(8.dp))
        Text(text = stringResource(R.string.stop_camera), style = MaterialTheme.typography.titleMedium)
    }
}

@Composable
private fun FooterNote(modifier: Modifier = Modifier) {
    Text(
        text = stringResource(R.string.footer_note),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
        modifier = modifier.padding(horizontal = 4.dp),
    )
}

@Composable
private fun cameraLabel(key: String): String = when (key) {
    "back" -> stringResource(R.string.camera_back)
    "front" -> stringResource(R.string.camera_front)
    else -> {
        val number = key.substringAfterLast('_').toIntOrNull()
        when {
            key.startsWith("back_") && number != null ->
                stringResource(R.string.camera_back_numbered, number)
            key.startsWith("front_") && number != null ->
                stringResource(R.string.camera_front_numbered, number)
            else -> key
        }
    }
}

private fun qualityLabel(quality: Quality): Int = when (quality) {
    Quality.LOW -> R.string.quality_low
    Quality.MEDIUM -> R.string.quality_medium
    Quality.HIGH -> R.string.quality_high
    Quality.ULTRA -> R.string.quality_ultra
}

private fun fpsLimitLabel(limit: Int): Int = when (limit) {
    15 -> R.string.fps_15
    20 -> R.string.fps_20
    else -> R.string.fps_30
}

private fun rotationLabel(degrees: Int): Int = when (degrees) {
    0 -> R.string.rotation_0
    90 -> R.string.rotation_90
    180 -> R.string.rotation_180
    else -> R.string.rotation_270
}

private const val PREVIEW_MIN_INTERVAL_MS = 110L

// region Previews

private val previewState = RuntimeState(
    running = true,
    cameraReady = true,
    facing = Facing.BACK,
    activeCameraKey = "back",
    cameras = listOf(
        CameraOption("back", "0", Facing.BACK, 4.84f),
        CameraOption("back_2", "2", Facing.BACK, 2.02f),
        CameraOption("front", "1", Facing.FRONT, 3.74f),
    ),
    torchAvailable = true,
    torchOn = false,
    maxZoom = 8f,
    zoom = 0.25f,
    quality = Quality.MEDIUM,
    frameWidth = 1280,
    frameHeight = 720,
    fps = 15f,
    clients = 1,
    port = 8080,
    token = "K7M2QX",
    host = "192.168.1.42",
)

@Composable
private fun PreviewScreen(state: RuntimeState, hasCameraPermission: Boolean, permissionDenied: Boolean) {
    PocketCamTheme(dynamicColor = false) {
        PocketCamScreen(
            state = state,
            frames = remember { MutableStateFlow<Frame?>(null) },
            hasCameraPermission = hasCameraPermission,
            permissionDenied = permissionDenied,
            onStart = {},
            onStop = {},
            onRetry = {},
            onSelectCamera = {},
            onTorchChange = {},
            onQualityChange = {},
            onFpsLimitChange = {},
            onRotationChange = {},
            onFaceAutoChange = {},
            onFocusNow = {},
            onLightingChange = {},
            onBrightnessChange = {},
            onKeepScreenOnChange = {},
            onZoomChange = {},
            onOpenSettings = {},
        )
    }
}

@Preview(name = "Idle", showBackground = true, widthDp = 390, heightDp = 844)
@Composable
private fun IdlePreview() {
    PreviewScreen(
        state = RuntimeState(host = "192.168.1.42", token = "K7M2QX"),
        hasCameraPermission = true,
        permissionDenied = false,
    )
}

@Preview(name = "Idle permission needed", showBackground = true, widthDp = 390, heightDp = 844)
@Composable
private fun IdlePermissionPreview() {
    PreviewScreen(
        state = RuntimeState(host = "192.168.1.42", token = "K7M2QX"),
        hasCameraPermission = false,
        permissionDenied = true,
    )
}

@Preview(name = "Active compact", showBackground = true, widthDp = 390, heightDp = 900)
@Composable
private fun ActiveCompactPreview() {
    PreviewScreen(state = previewState, hasCameraPermission = true, permissionDenied = false)
}

@Preview(name = "Active expanded", showBackground = true, widthDp = 1100, heightDp = 760)
@Composable
private fun ActiveExpandedPreview() {
    PreviewScreen(state = previewState, hasCameraPermission = true, permissionDenied = false)
}

@Preview(name = "Camera error compact", showBackground = true, widthDp = 390, heightDp = 844)
@Composable
private fun ErrorPreview() {
    PreviewScreen(
        state = previewState.copy(
            cameraReady = false,
            error = "The camera is being used by another app.",
        ),
        hasCameraPermission = true,
        permissionDenied = false,
    )
}

// endregion
