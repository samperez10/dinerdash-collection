package com.dinerdash.collection

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

data class NavTab(
    val id: String,
    val label: String,
    val icon: ImageVector
)

/**
 * Floating pill navigation dock centered above the bottom navigation bar inset.
 * Uses concentric radii (32dp dock, 6dp padding, 26dp active pill) and 150ms
 * color-only transitions (instant when reduced motion is enabled).
 */
@Composable
fun FloatingPillNavBar(
    tabs: List<NavTab>,
    selectedId: String,
    onSelect: (String) -> Unit,
    modifier: Modifier = Modifier
) {
    val palette = LocalDinerPalette.current
    val reducedMotion = LocalReducedMotion.current
    val dockShape = RoundedCornerShape(32.dp)
    val pillShape = RoundedCornerShape(26.dp)

    Box(
        modifier = modifier
            .fillMaxWidth()
            .navigationBarsPadding()
            .padding(horizontal = 20.dp, vertical = 14.dp),
        contentAlignment = Alignment.Center
    ) {
        Surface(
            shape = dockShape,
            color = palette.bgSurfaceElevated,
            border = BorderStroke(1.dp, palette.borderSubtle),
            modifier = Modifier.shadow(
                elevation = if (palette.isDark) 16.dp else 10.dp,
                shape = dockShape,
                ambientColor = palette.pillShadow,
                spotColor = palette.pillShadow
            )
        ) {
            Row(
                modifier = Modifier.padding(6.dp),
                horizontalArrangement = Arrangement.spacedBy(4.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                tabs.forEach { tab ->
                    val active = tab.id == selectedId
                    val animMs = if (reducedMotion) 0 else 150
                    val pillBg by animateColorAsState(
                        targetValue = if (active) palette.accentTint else Color.Transparent,
                        animationSpec = tween(animMs),
                        label = "navPillBg"
                    )
                    val contentColor by animateColorAsState(
                        targetValue = if (active) palette.onAccentTint else palette.textSecondary,
                        animationSpec = tween(animMs),
                        label = "navPillFg"
                    )
                    val interaction = remember { MutableInteractionSource() }
                    Row(
                        modifier = Modifier
                            .pressScale(enabled = !active)
                            .heightIn(min = 48.dp)
                            .clip(pillShape)
                            .background(pillBg)
                            .semantics(mergeDescendants = true) {
                                role = Role.Tab
                                selected = active
                                contentDescription = tab.label
                            }
                            .clickable(
                                interactionSource = interaction,
                                indication = null
                            ) { onSelect(tab.id) }
                            .padding(horizontal = if (active) 18.dp else 16.dp, vertical = 10.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        Icon(
                            imageVector = tab.icon,
                            contentDescription = null,
                            tint = contentColor,
                            modifier = Modifier.size(20.dp)
                        )
                        if (active) {
                            Text(
                                text = tab.label,
                                color = contentColor,
                                fontSize = 13.5.sp,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 1
                            )
                        }
                    }
                }
            }
        }
    }
}
