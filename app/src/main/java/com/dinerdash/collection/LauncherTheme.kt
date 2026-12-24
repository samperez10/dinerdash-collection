package com.dinerdash.collection

import android.app.Activity
import android.provider.Settings
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.waitForUpOrCancellation
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.composed
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.path
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.unit.dp
import androidx.core.view.WindowCompat

@Immutable
data class DinerPalette(
    val isDark: Boolean,
    val bgCanvas: Color,
    val bgSurface: Color,
    val bgSurfaceElevated: Color,
    val borderSubtle: Color,
    val textPrimary: Color,
    val textSecondary: Color,
    val accentSolid: Color,
    val onAccent: Color,
    val accentTint: Color,
    val onAccentTint: Color,
    val dangerSolid: Color,
    val dangerTint: Color,
    val onDangerTint: Color,
    val imageOutline: Color,
    val pillShadow: Color
)

val LightDinerPalette = DinerPalette(
    isDark = false,
    bgCanvas = Color(0xFFF8F6F1),          // Warm porcelain tile
    bgSurface = Color(0xFFFFFFFF),         // Clean elevated card
    bgSurfaceElevated = Color(0xFFF2EDE4), // Warm cream pill / dock surface
    borderSubtle = Color(0xFFE4DDD2),      // Soft warm hairline
    textPrimary = Color(0xFF18191D),       // 17.56:1 on white, 16.26:1 on canvas
    textSecondary = Color(0xFF555A64),     // 6.92:1 on white
    accentSolid = Color(0xFFC42B33),       // Diner cherry red (5.61:1 with white)
    onAccent = Color(0xFFFFFFFF),
    accentTint = Color(0xFFFCE8E9),
    onAccentTint = Color(0xFFB8242C),      // 6.4:1 on accentTint
    dangerSolid = Color(0xFFB3261E),
    dangerTint = Color(0xFFFCEAE8),
    onDangerTint = Color(0xFF9E1F18),
    imageOutline = Color.Black.copy(alpha = 0.10f),
    pillShadow = Color.Black.copy(alpha = 0.14f)
)

val DarkDinerPalette = DinerPalette(
    isDark = true,
    bgCanvas = Color(0xFF121316),          // Warm espresso dark
    bgSurface = Color(0xFF1B1D22),         // Diner booth slate card
    bgSurfaceElevated = Color(0xFF22252C), // Floating dock / elevated surface
    borderSubtle = Color(0xFF2E323C),      // Crisp dark divider
    textPrimary = Color(0xFFF7F3EB),       // Warm cream ink (15.24:1 on card)
    textSecondary = Color(0xFFA9AFB8),     // 7.64:1 on card
    accentSolid = Color(0xFFC9333A),       // Diner cherry red (5.23:1 with white)
    onAccent = Color(0xFFFFFFFF),
    accentTint = Color(0xFF331B1E),
    onAccentTint = Color(0xFFFF8A8F),      // 6.5:1 on accentTint
    dangerSolid = Color(0xFFD93F3A),
    dangerTint = Color(0xFF381C1B),
    onDangerTint = Color(0xFFFF8A85),
    imageOutline = Color.White.copy(alpha = 0.10f),
    pillShadow = Color.Black.copy(alpha = 0.45f)
)

val LocalDinerPalette = staticCompositionLocalOf { LightDinerPalette }
val LocalReducedMotion = staticCompositionLocalOf { false }

@Composable
fun rememberReducedMotion(): Boolean {
    val view = LocalView.current
    if (view.isInEditMode) return false
    val context = LocalContext.current
    return remember(context) {
        runCatching {
            Settings.Global.getFloat(
                context.contentResolver,
                Settings.Global.ANIMATOR_DURATION_SCALE,
                1f
            ) == 0f
        }.getOrDefault(false)
    }
}

@Composable
fun DinerTheme(
    themeMode: String,
    content: @Composable () -> Unit
) {
    val dark = themeMode == "Dark" || (themeMode == "System" && isSystemInDarkTheme())
    val palette = if (dark) DarkDinerPalette else LightDinerPalette
    val reducedMotion = rememberReducedMotion()
    val view = LocalView.current
    if (!view.isInEditMode) {
        SideEffect {
            val window = (view.context as? Activity)?.window ?: return@SideEffect
            WindowCompat.getInsetsController(window, view).apply {
                isAppearanceLightStatusBars = !dark
                isAppearanceLightNavigationBars = !dark
            }
        }
    }

    val m3Scheme = if (dark) {
        darkColorScheme(
            primary = palette.accentSolid,
            onPrimary = palette.onAccent,
            secondary = palette.accentSolid,
            background = palette.bgCanvas,
            surface = palette.bgSurface,
            surfaceVariant = palette.bgSurfaceElevated,
            onBackground = palette.textPrimary,
            onSurface = palette.textPrimary,
            onSurfaceVariant = palette.textSecondary,
            outline = palette.borderSubtle,
            error = palette.dangerSolid
        )
    } else {
        lightColorScheme(
            primary = palette.accentSolid,
            onPrimary = palette.onAccent,
            secondary = palette.accentSolid,
            background = palette.bgCanvas,
            surface = palette.bgSurface,
            surfaceVariant = palette.bgSurfaceElevated,
            onBackground = palette.textPrimary,
            onSurface = palette.textPrimary,
            onSurfaceVariant = palette.textSecondary,
            outline = palette.borderSubtle,
            error = palette.dangerSolid
        )
    }

    CompositionLocalProvider(
        LocalDinerPalette provides palette,
        LocalReducedMotion provides reducedMotion
    ) {
        MaterialTheme(colorScheme = m3Scheme, content = content)
    }
}

/**
 * Tactile 0.96f press scale over 150ms ease-out. Disabled controls never scale;
 * respects system reduced-motion preference.
 */
fun Modifier.pressScale(enabled: Boolean = true): Modifier = composed {
    val reducedMotion = LocalReducedMotion.current
    if (!enabled || reducedMotion) return@composed this
    var pressed by remember { mutableStateOf(false) }
    val scale by animateFloatAsState(
        targetValue = if (pressed) 0.96f else 1f,
        animationSpec = tween(durationMillis = 150, easing = FastOutSlowInEasing),
        label = "pressScale"
    )
    this
        .graphicsLayer {
            scaleX = scale
            scaleY = scale
        }
        .pointerInput(enabled) {
            awaitPointerEventScope {
                while (true) {
                    awaitFirstDown(requireUnconsumed = false)
                    pressed = true
                    waitForUpOrCancellation()
                    pressed = false
                }
            }
        }
}

/**
 * Crisp 24dp stroke icons tailored to the launcher so we never bloat the APK
 * with material-icons-extended.
 */
object LauncherIcons {
    val GridLibrary: ImageVector by lazy {
        ImageVector.Builder("GridLibrary", 24.dp, 24.dp, 24f, 24f).apply {
            val s = SolidColor(Color.Black)
            path(stroke = s, strokeLineWidth = 2f, strokeLineCap = StrokeCap.Round, strokeLineJoin = StrokeJoin.Round) {
                moveTo(4f, 4f); lineTo(10f, 4f); lineTo(10f, 10f); lineTo(4f, 10f); close()
                moveTo(14f, 4f); lineTo(20f, 4f); lineTo(20f, 10f); lineTo(14f, 10f); close()
                moveTo(4f, 14f); lineTo(10f, 14f); lineTo(10f, 20f); lineTo(4f, 20f); close()
                moveTo(14f, 14f); lineTo(20f, 14f); lineTo(20f, 20f); lineTo(14f, 20f); close()
            }
        }.build()
    }

    val Sliders: ImageVector by lazy {
        ImageVector.Builder("Sliders", 24.dp, 24.dp, 24f, 24f).apply {
            val s = SolidColor(Color.Black)
            path(stroke = s, strokeLineWidth = 2f, strokeLineCap = StrokeCap.Round, strokeLineJoin = StrokeJoin.Round) {
                moveTo(4f, 7f); lineTo(20f, 7f)
                moveTo(4f, 17f); lineTo(20f, 17f)
                moveTo(9f, 4.5f); lineTo(9f, 9.5f)
                moveTo(15f, 14.5f); lineTo(15f, 19.5f)
            }
        }.build()
    }

    val ExportArrow: ImageVector by lazy {
        ImageVector.Builder("ExportArrow", 24.dp, 24.dp, 24f, 24f).apply {
            val s = SolidColor(Color.Black)
            path(stroke = s, strokeLineWidth = 2f, strokeLineCap = StrokeCap.Round, strokeLineJoin = StrokeJoin.Round) {
                moveTo(12f, 15f); lineTo(12f, 4f)
                moveTo(8f, 8f); lineTo(12f, 4f); lineTo(16f, 8f)
                moveTo(5f, 16f); lineTo(5f, 19f); lineTo(19f, 19f); lineTo(19f, 16f)
            }
        }.build()
    }

    val ImportArrow: ImageVector by lazy {
        ImageVector.Builder("ImportArrow", 24.dp, 24.dp, 24f, 24f).apply {
            val s = SolidColor(Color.Black)
            path(stroke = s, strokeLineWidth = 2f, strokeLineCap = StrokeCap.Round, strokeLineJoin = StrokeJoin.Round) {
                moveTo(12f, 4f); lineTo(12f, 15f)
                moveTo(8f, 11f); lineTo(12f, 15f); lineTo(16f, 11f)
                moveTo(5f, 16f); lineTo(5f, 19f); lineTo(19f, 19f); lineTo(19f, 16f)
            }
        }.build()
    }
}
