package com.pocketcam.app.ui.theme

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp

// Quiet graphite (dark) and cool neutral paper (light) ramps. Teal is a signal accent only
// (live dot, focus, selected marks); primary buttons use the off-white/ink neutral.
private val DarkColors = darkColorScheme(
    primary = Color(0xFFEDEDED),
    onPrimary = Color(0xFF141415),
    primaryContainer = Color(0xFF232327),
    onPrimaryContainer = Color(0xFFEDEDED),
    secondary = Color(0xFFB4B4B9),
    onSecondary = Color(0xFF141415),
    secondaryContainer = Color(0xFF232327),
    onSecondaryContainer = Color(0xFFEDEDED),
    tertiary = Color(0xFF5FD4C4),
    onTertiary = Color(0xFF06231F),
    tertiaryContainer = Color(0xFF103A35),
    onTertiaryContainer = Color(0xFFB9F0E8),
    error = Color(0xFFF47C7C),
    onError = Color(0xFF2A0A0A),
    errorContainer = Color(0xFF3B1818),
    onErrorContainer = Color(0xFFFFDAD6),
    background = Color(0xFF0E0E10),
    onBackground = Color(0xFFEDEDED),
    surface = Color(0xFF0E0E10),
    onSurface = Color(0xFFEDEDED),
    surfaceVariant = Color(0xFF19191C),
    onSurfaceVariant = Color(0xFFA1A1A6),
    outline = Color(0xFF55555B),
    outlineVariant = Color(0xFF2C2C30),
    inverseSurface = Color(0xFFEDEDED),
    inverseOnSurface = Color(0xFF1B1B1E),
    inversePrimary = Color(0xFF1F1F22),
    surfaceDim = Color(0xFF0B0B0D),
    surfaceBright = Color(0xFF2A2A2E),
    surfaceContainerLowest = Color(0xFF09090B),
    surfaceContainerLow = Color(0xFF141416),
    surfaceContainer = Color(0xFF18181B),
    surfaceContainerHigh = Color(0xFF1C1C1F),
    surfaceContainerHighest = Color(0xFF232327),
    scrim = Color(0xFF000000),
)

private val LightColors = lightColorScheme(
    primary = Color(0xFF16181A),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFFE6E8EB),
    onPrimaryContainer = Color(0xFF16181A),
    secondary = Color(0xFF5B6066),
    onSecondary = Color(0xFFFFFFFF),
    secondaryContainer = Color(0xFFE6E8EB),
    onSecondaryContainer = Color(0xFF16181A),
    tertiary = Color(0xFF0B8F84),
    onTertiary = Color(0xFFFFFFFF),
    tertiaryContainer = Color(0xFFC8EFEA),
    onTertiaryContainer = Color(0xFF06231F),
    error = Color(0xFFBA1A1A),
    onError = Color(0xFFFFFFFF),
    errorContainer = Color(0xFFFFDAD6),
    onErrorContainer = Color(0xFF410002),
    background = Color(0xFFF4F5F7),
    onBackground = Color(0xFF15171A),
    surface = Color(0xFFF4F5F7),
    onSurface = Color(0xFF15171A),
    surfaceVariant = Color(0xFFE7E9EC),
    onSurfaceVariant = Color(0xFF5C6268),
    outline = Color(0xFF858B91),
    outlineVariant = Color(0xFFC8CCD1),
    inverseSurface = Color(0xFF2D3034),
    inverseOnSurface = Color(0xFFF1F2F4),
    inversePrimary = Color(0xFFD0D3D7),
    surfaceDim = Color(0xFFD8DBDF),
    surfaceBright = Color(0xFFF9FAFB),
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFF0F2F4),
    surfaceContainer = Color(0xFFEBEDEF),
    surfaceContainerHigh = Color(0xFFE5E7EA),
    surfaceContainerHighest = Color(0xFFDFE2E5),
    scrim = Color(0xFF000000),
)

/** Letterbox colour behind camera frames; black reads as video rather than UI. */
val VideoBackground = Color(0xFF050506)

/** Recording-style live dot drawn over black video; intentionally not a Material role. */
val LiveIndicator = Color(0xFFFF5A5F)

private val PocketCamShapes = Shapes(
    extraSmall = RoundedCornerShape(4.dp),
    small = RoundedCornerShape(8.dp),
    medium = RoundedCornerShape(12.dp),
    large = RoundedCornerShape(16.dp),
    extraLarge = RoundedCornerShape(20.dp),
)

@Composable
fun PocketCamTheme(
    darkTheme: Boolean = isSystemInDarkTheme(),
    @Suppress("UNUSED_PARAMETER") dynamicColor: Boolean = false,
    content: @Composable () -> Unit,
) {
    MaterialTheme(
        colorScheme = if (darkTheme) DarkColors else LightColors,
        shapes = PocketCamShapes,
        content = content,
    )
}
