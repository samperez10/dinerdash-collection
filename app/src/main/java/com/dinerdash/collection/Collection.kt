package com.dinerdash.collection

import androidx.activity.compose.BackHandler
import androidx.compose.animation.Crossfade
import androidx.compose.animation.core.tween
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ArrowBack
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.tooling.preview.Preview
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.text.DateFormat
import java.util.Date

data class GameEntry(
    val id: String,
    val title: String,
    val subtitle: String,
    val year: String,
    val iconRes: Int,
    val playable: Boolean,
    val aspectFill: Boolean = true,
    val hideCursor: Boolean = true,
    val dragLift: Boolean = true,
    val muted: Boolean = false,
    val cheatsEnabled: Boolean = false,
    val playedMs: Long = 0L,
    val savedAtMs: Long = 0L,
    val saveBytes: Long = 0L
) {
    val displayName: String
        get() = if (subtitle.isNotEmpty() && title == "Diner Dash") "$title: $subtitle" else title
}

data class GlobalDefaults(
    val aspectFill: Boolean = true,
    val hideCursor: Boolean = true,
    val dragLift: Boolean = true,
    val muted: Boolean = false,
    val keepScreenAwake: Boolean = true,
    val confirmExit: Boolean = true,
    val cheatsEnabled: Boolean = false
)

private val TabularStyle = TextStyle(fontFeatureSettings = "tnum")

@Composable
fun Collection(
    theme: String,
    versionName: String,
    games: List<GameEntry>,
    featuredId: String,
    defaults: GlobalDefaults,
    onTheme: (String) -> Unit,
    onDefaultAspectFill: (Boolean) -> Unit,
    onDefaultHideCursor: (Boolean) -> Unit,
    onDefaultDragLift: (Boolean) -> Unit,
    onDefaultMuted: (Boolean) -> Unit,
    onKeepScreenAwake: (Boolean) -> Unit,
    onConfirmExit: (Boolean) -> Unit,
    onDefaultCheatsEnabled: (Boolean) -> Unit,
    onGameAspectFill: (String, Boolean) -> Unit,
    onGameHideCursor: (String, Boolean) -> Unit,
    onGameDragLift: (String, Boolean) -> Unit,
    onGameMuted: (String, Boolean) -> Unit,
    onGameCheatsEnabled: (String, Boolean) -> Unit,
    onExportSave: (String) -> Unit,
    onImportSave: (String) -> Unit,
    onResetSave: (String) -> Unit,
    onPlay: (String) -> Unit
) {
    DinerTheme(themeMode = theme) {
        val palette = LocalDinerPalette.current
        val reducedMotion = LocalReducedMotion.current

        var page by rememberSaveable { mutableStateOf("Play") }
        var previous by rememberSaveable { mutableStateOf("Play") }
        var selectedGameId by rememberSaveable { mutableStateOf(featuredId) }
        var pendingResetGame by remember { mutableStateOf<GameEntry?>(null) }

        val openDetails: (String) -> Unit = { id ->
            selectedGameId = id
            if (page != "Details") previous = page
            page = "Details"
        }
        val back: () -> Unit = {
            page = if (page == "Details") previous else "Play"
        }
        BackHandler(enabled = page != "Play", onBack = back)

        val playableGames = remember(games) { games.filter { it.playable } }
        val spotlightGame = playableGames.find { it.id == featuredId } ?: playableGames.first()
        val detailGame = games.find { it.id == selectedGameId } ?: spotlightGame

        val tabs = remember {
            listOf(
                NavTab("Play", "Play", Icons.Default.Home),
                NavTab("Library", "Library", LauncherIcons.GridLibrary),
                NavTab("Settings", "Settings", Icons.Default.Settings)
            )
        }

        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(palette.bgCanvas)
                .statusBarsPadding()
        ) {
            Box(
                modifier = Modifier.fillMaxSize(),
                contentAlignment = Alignment.TopCenter
            ) {
                Crossfade(
                    targetState = page,
                    animationSpec = tween(if (reducedMotion) 0 else 150),
                    label = "launcherPage",
                    modifier = Modifier
                        .widthIn(max = 920.dp)
                        .fillMaxSize()
                ) { current ->
                    when (current) {
                        "Play" -> PlayScreen(
                            versionName = versionName,
                            spotlight = spotlightGame,
                            installed = playableGames,
                            onPlay = onPlay,
                            onDetails = openDetails
                        )
                        "Library" -> LibraryScreen(
                            games = games,
                            onOpenDetails = openDetails
                        )
                        "Settings" -> SettingsScreen(
                            theme = theme,
                            versionName = versionName,
                            defaults = defaults,
                            games = playableGames,
                            onTheme = onTheme,
                            onDefaultAspectFill = onDefaultAspectFill,
                            onDefaultHideCursor = onDefaultHideCursor,
                            onDefaultDragLift = onDefaultDragLift,
                            onDefaultMuted = onDefaultMuted,
                            onKeepScreenAwake = onKeepScreenAwake,
                            onConfirmExit = onConfirmExit,
                            onDefaultCheatsEnabled = onDefaultCheatsEnabled,
                            onExportSave = onExportSave,
                            onImportSave = onImportSave,
                            onRequestResetSave = { pendingResetGame = it }
                        )
                        "Details" -> GameDetailsScreen(
                            game = detailGame,
                            onBack = back,
                            onPlay = { onPlay(detailGame.id) },
                            onAspectFill = { onGameAspectFill(detailGame.id, it) },
                            onHideCursor = { onGameHideCursor(detailGame.id, it) },
                            onDragLift = { onGameDragLift(detailGame.id, it) },
                            onMuted = { onGameMuted(detailGame.id, it) },
                            onCheatsEnabled = { onGameCheatsEnabled(detailGame.id, it) },
                            onExportSave = { onExportSave(detailGame.id) },
                            onImportSave = { onImportSave(detailGame.id) },
                            onRequestResetSave = { pendingResetGame = detailGame }
                        )
                    }
                }
            }

            if (page != "Details") {
                FloatingPillNavBar(
                    tabs = tabs,
                    selectedId = page,
                    onSelect = { page = it },
                    modifier = Modifier.align(Alignment.BottomCenter)
                )
            }
        }

        pendingResetGame?.let { target ->
            AlertDialog(
                onDismissRequest = { pendingResetGame = null },
                containerColor = palette.bgSurface,
                titleContentColor = palette.textPrimary,
                textContentColor = palette.textSecondary,
                shape = RoundedCornerShape(24.dp),
                title = {
                    Text(
                        text = "Delete ${target.displayName} save?",
                        fontWeight = FontWeight.Bold,
                        fontSize = 18.sp
                    )
                },
                text = {
                    Text(
                        text = "This permanently removes your saved profile and progress for ${target.displayName}. This cannot be undone.",
                        fontSize = 14.sp,
                        lineHeight = 20.sp
                    )
                },
                dismissButton = {
                    TextButton(onClick = { pendingResetGame = null }) {
                        Text("Cancel", color = palette.textSecondary)
                    }
                },
                confirmButton = {
                    Button(
                        onClick = {
                            onResetSave(target.id)
                            pendingResetGame = null
                        },
                        colors = ButtonDefaults.buttonColors(
                            containerColor = palette.dangerSolid,
                            contentColor = Color.White
                        ),
                        shape = RoundedCornerShape(12.dp)
                    ) {
                        Text("Delete save", fontWeight = FontWeight.SemiBold)
                    }
                }
            )
        }
    }
}

@Composable
private fun PlayScreen(
    versionName: String,
    spotlight: GameEntry,
    installed: List<GameEntry>,
    onPlay: (String) -> Unit,
    onDetails: (String) -> Unit
) {
    val palette = LocalDinerPalette.current
    val scroll = rememberScrollState()

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(scroll)
            .padding(horizontal = 20.dp)
            .padding(top = 16.dp, bottom = 112.dp),
        verticalArrangement = Arrangement.spacedBy(24.dp)
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text(
                text = "Diner Dash Collection",
                color = palette.textPrimary,
                fontSize = 23.sp,
                fontWeight = FontWeight.Bold,
                letterSpacing = (-0.3).sp
            )
            Text(
                text = "v$versionName",
                color = palette.textSecondary,
                fontSize = 12.5.sp,
                style = TabularStyle
            )
        }

        BoxWithConstraints(Modifier.fillMaxWidth()) {
            val wide = maxWidth >= 640.dp
            if (wide) {
                Row(
                    horizontalArrangement = Arrangement.spacedBy(20.dp),
                    verticalAlignment = Alignment.Top
                ) {
                    Column(Modifier.weight(1.08f)) {
                        SpotlightCard(
                            game = spotlight,
                            onPlay = { onPlay(spotlight.id) },
                            onDetails = { onDetails(spotlight.id) }
                        )
                    }
                    Column(
                        Modifier.weight(0.92f),
                        verticalArrangement = Arrangement.spacedBy(12.dp)
                    ) {
                        SectionHeading("Collection")
                        InstalledShelf(installed, onPlay, onDetails)
                    }
                }
            } else {
                Column(verticalArrangement = Arrangement.spacedBy(24.dp)) {
                    SpotlightCard(
                        game = spotlight,
                        onPlay = { onPlay(spotlight.id) },
                        onDetails = { onDetails(spotlight.id) }
                    )
                    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                        SectionHeading("Collection")
                        InstalledShelf(installed, onPlay, onDetails)
                    }
                }
            }
        }
    }
}

@Composable
private fun SpotlightCard(
    game: GameEntry,
    onPlay: () -> Unit,
    onDetails: () -> Unit
) {
    val palette = LocalDinerPalette.current
    val fontScale = LocalDensity.current.fontScale
    val outerShape = RoundedCornerShape(24.dp)

    Surface(
        shape = outerShape,
        color = palette.bgSurface,
        border = BorderStroke(1.dp, palette.borderSubtle)
    ) {
        BoxWithConstraints(Modifier.fillMaxWidth().padding(16.dp)) {
            val stackHeader = maxWidth < 310.dp || fontScale >= 1.5f
            Column(verticalArrangement = Arrangement.spacedBy(16.dp)) {
                if (stackHeader) {
                    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                        GameIconTile(game.iconRes, size = 80.dp, corner = 18.dp)
                        SpotlightMeta(game)
                    }
                } else {
                    Row(
                        horizontalArrangement = Arrangement.spacedBy(16.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        GameIconTile(game.iconRes, size = 88.dp, corner = 18.dp)
                        SpotlightMeta(game, Modifier.weight(1f))
                    }
                }

                // Single primary filled CTA per view + trailing game-options icon button
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Button(
                        onClick = onPlay,
                        shape = RoundedCornerShape(12.dp),
                        colors = ButtonDefaults.buttonColors(
                            containerColor = palette.accentSolid,
                            contentColor = palette.onAccent
                        ),
                        contentPadding = PaddingValues(horizontal = 20.dp, vertical = 14.dp),
                        modifier = Modifier
                            .weight(1f)
                            .heightIn(min = 50.dp)
                            .pressScale()
                    ) {
                        Icon(
                            imageVector = Icons.Default.PlayArrow,
                            contentDescription = null,
                            modifier = Modifier.size(20.dp)
                        )
                        Spacer(Modifier.width(6.dp))
                        Text(
                            text = if (game.playedMs > 0L) "Continue" else "Play",
                            fontSize = 15.sp,
                            fontWeight = FontWeight.SemiBold
                        )
                    }
                    Surface(
                        onClick = onDetails,
                        shape = RoundedCornerShape(12.dp),
                        color = palette.bgSurfaceElevated,
                        border = BorderStroke(1.dp, palette.borderSubtle),
                        modifier = Modifier
                            .size(50.dp)
                            .pressScale()
                            .semantics { contentDescription = "Open ${game.title} options" }
                    ) {
                        Box(contentAlignment = Alignment.Center) {
                            Icon(
                                imageVector = LauncherIcons.Sliders,
                                contentDescription = null,
                                tint = palette.textPrimary,
                                modifier = Modifier.size(20.dp)
                            )
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun SpotlightMeta(game: GameEntry, modifier: Modifier = Modifier) {
    val palette = LocalDinerPalette.current
    Column(modifier = modifier, verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(
            text = game.title,
            color = palette.textPrimary,
            fontSize = 20.sp,
            fontWeight = FontWeight.Bold,
            letterSpacing = (-0.2).sp
        )
        if (game.subtitle.isNotEmpty()) {
            Text(
                text = game.subtitle,
                color = palette.textSecondary,
                fontSize = 13.5.sp,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis
            )
        }
        Spacer(Modifier.height(4.dp))
        Row(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            MetaChip(text = game.year)
            MetaChip(text = formatPlaytimeShort(game.playedMs))
        }
    }
}

@Composable
private fun InstalledShelf(
    games: List<GameEntry>,
    onPlay: (String) -> Unit,
    onDetails: (String) -> Unit
) {
    val palette = LocalDinerPalette.current
    Surface(
        shape = RoundedCornerShape(20.dp),
        color = palette.bgSurface,
        border = BorderStroke(1.dp, palette.borderSubtle)
    ) {
        Column {
            games.forEachIndexed { idx, game ->
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .pressScale()
                        .clickable { onPlay(game.id) }
                        .semantics(mergeDescendants = true) {
                            contentDescription = "Launch ${game.title}"
                        }
                        .padding(horizontal = 14.dp, vertical = 12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(14.dp)
                ) {
                    GameIconTile(game.iconRes, size = 56.dp, corner = 13.dp)
                    Column(
                        modifier = Modifier.weight(1f),
                        verticalArrangement = Arrangement.spacedBy(2.dp)
                    ) {
                        Text(
                            text = game.title,
                            color = palette.textPrimary,
                            fontSize = 15.5.sp,
                            fontWeight = FontWeight.SemiBold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis
                        )
                        val meta = if (game.subtitle.isNotEmpty()) {
                            "${game.subtitle} (${game.year})"
                        } else {
                            game.year
                        }
                        Text(
                            text = meta,
                            color = palette.textSecondary,
                            fontSize = 12.5.sp,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                            style = TabularStyle
                        )
                    }
                    Surface(
                        onClick = { onDetails(game.id) },
                        shape = CircleShape,
                        color = palette.bgSurfaceElevated,
                        modifier = Modifier
                            .size(40.dp)
                            .pressScale()
                            .semantics { contentDescription = "Open ${game.title} options" }
                    ) {
                        Box(contentAlignment = Alignment.Center) {
                            Icon(
                                imageVector = LauncherIcons.Sliders,
                                contentDescription = null,
                                tint = palette.textSecondary,
                                modifier = Modifier.size(18.dp)
                            )
                        }
                    }
                }
                if (idx < games.lastIndex) {
                    HorizontalDivider(
                        modifier = Modifier.padding(horizontal = 14.dp),
                        color = palette.borderSubtle
                    )
                }
            }
        }
    }
}

@Composable
private fun LibraryScreen(
    games: List<GameEntry>,
    onOpenDetails: (String) -> Unit
) {
    val palette = LocalDinerPalette.current
    val scroll = rememberScrollState()

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(scroll)
            .padding(horizontal = 20.dp)
            .padding(top = 16.dp, bottom = 112.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp)
    ) {
        Text(
            text = "Library",
            color = palette.textPrimary,
            fontSize = 23.sp,
            fontWeight = FontWeight.Bold,
            letterSpacing = (-0.3).sp
        )

        LibraryIconGrid(games = games, onSelect = { onOpenDetails(it.id) })
    }
}

@Composable
private fun LibraryIconGrid(
    games: List<GameEntry>,
    onSelect: ((GameEntry) -> Unit)?
) {
    val palette = LocalDinerPalette.current
    BoxWithConstraints(Modifier.fillMaxWidth()) {
        val cols = when {
            maxWidth >= 720.dp -> 4
            maxWidth >= 480.dp -> 3
            else -> 2
        }
        Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
            games.chunked(cols).forEach { rowItems ->
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(12.dp)
                ) {
                    rowItems.forEach { game ->
                        val clickable = game.playable && onSelect != null
                        Surface(
                            shape = RoundedCornerShape(22.dp),
                            color = palette.bgSurface,
                            border = BorderStroke(1.dp, palette.borderSubtle),
                            modifier = Modifier
                                .weight(1f)
                                .pressScale(enabled = clickable)
                                .let { base ->
                                    if (clickable) {
                                        base
                                            .clip(RoundedCornerShape(22.dp))
                                            .clickable { onSelect?.invoke(game) }
                                    } else base
                                }
                                .semantics(mergeDescendants = true) {
                                    contentDescription = if (game.playable) {
                                        "${game.title}, playable, tap for options"
                                    } else {
                                        "${game.title}, coming soon"
                                    }
                                }
                        ) {
                            Column(
                                modifier = Modifier
                                    .padding(12.dp)
                                    .alpha(if (game.playable) 1f else 0.72f),
                                verticalArrangement = Arrangement.spacedBy(10.dp)
                            ) {
                                Box(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .aspectRatio(1f)
                                        .clip(RoundedCornerShape(14.dp))
                                        .border(1.dp, palette.imageOutline, RoundedCornerShape(14.dp))
                                ) {
                                    Image(
                                        painter = painterResource(game.iconRes),
                                        contentDescription = null,
                                        contentScale = ContentScale.Crop,
                                        modifier = Modifier.fillMaxSize()
                                    )
                                }
                                Column(verticalArrangement = Arrangement.spacedBy(3.dp)) {
                                    Text(
                                        text = if (game.subtitle.isNotEmpty() && game.id != "dd1") {
                                            game.subtitle
                                        } else {
                                            game.title
                                        },
                                        color = palette.textPrimary,
                                        fontSize = 14.sp,
                                        fontWeight = FontWeight.SemiBold,
                                        maxLines = 1,
                                        overflow = TextOverflow.Ellipsis
                                    )
                                    Row(
                                        horizontalArrangement = Arrangement.SpaceBetween,
                                        verticalAlignment = Alignment.CenterVertically,
                                        modifier = Modifier.fillMaxWidth()
                                    ) {
                                        Text(
                                            text = game.year,
                                            color = palette.textSecondary,
                                            fontSize = 12.sp,
                                            style = TabularStyle
                                        )
                                        if (!game.playable) {
                                            Text(
                                                text = "Soon",
                                                color = palette.textSecondary,
                                                fontSize = 11.sp,
                                                fontWeight = FontWeight.Medium,
                                                modifier = Modifier
                                                    .clip(RoundedCornerShape(6.dp))
                                                    .background(palette.bgSurfaceElevated)
                                                    .padding(horizontal = 7.dp, vertical = 2.dp)
                                            )
                                        }
                                    }
                                }
                            }
                        }
                    }
                    repeat(cols - rowItems.size) {
                        Spacer(Modifier.weight(1f))
                    }
                }
            }
        }
    }
}

@Composable
private fun GameDetailsScreen(
    game: GameEntry,
    onBack: () -> Unit,
    onPlay: () -> Unit,
    onAspectFill: (Boolean) -> Unit,
    onHideCursor: (Boolean) -> Unit,
    onDragLift: (Boolean) -> Unit,
    onMuted: (Boolean) -> Unit,
    onCheatsEnabled: (Boolean) -> Unit,
    onExportSave: () -> Unit,
    onImportSave: () -> Unit,
    onRequestResetSave: () -> Unit
) {
    val palette = LocalDinerPalette.current
    val scroll = rememberScrollState()

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(scroll)
            .navigationBarsPadding()
            .padding(horizontal = 20.dp)
            .padding(top = 12.dp, bottom = 32.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp)
    ) {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            IconButton(
                onClick = onBack,
                modifier = Modifier.size(48.dp)
            ) {
                Icon(
                    imageVector = Icons.Default.ArrowBack,
                    contentDescription = "Back",
                    tint = palette.textPrimary
                )
            }
            Text(
                text = game.displayName,
                color = palette.textPrimary,
                fontSize = 20.sp,
                fontWeight = FontWeight.Bold
            )
        }

        // Compact icon + Launch header (zero screenshots, zero blurb clutter)
        Surface(
            shape = RoundedCornerShape(24.dp),
            color = palette.bgSurface,
            border = BorderStroke(1.dp, palette.borderSubtle)
        ) {
            Column(
                modifier = Modifier.fillMaxWidth().padding(16.dp),
                verticalArrangement = Arrangement.spacedBy(16.dp)
            ) {
                Row(
                    horizontalArrangement = Arrangement.spacedBy(16.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    GameIconTile(game.iconRes, size = 84.dp, corner = 18.dp)
                    SpotlightMeta(game, Modifier.weight(1f))
                }
                Button(
                    onClick = onPlay,
                    shape = RoundedCornerShape(12.dp),
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accentSolid,
                        contentColor = palette.onAccent
                    ),
                    modifier = Modifier
                        .fillMaxWidth()
                        .heightIn(min = 50.dp)
                        .pressScale()
                ) {
                    Icon(Icons.Default.PlayArrow, null, Modifier.size(20.dp))
                    Spacer(Modifier.width(6.dp))
                    Text(
                        text = if (game.playedMs > 0L) "Continue" else "Play",
                        fontSize = 15.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                }
            }
        }

        // Per-game Gameplay & controls
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionHeading("Gameplay & controls")
            Surface(
                shape = RoundedCornerShape(20.dp),
                color = palette.bgSurface,
                border = BorderStroke(1.dp, palette.borderSubtle)
            ) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(14.dp)) {
                    DisplayModeRow(aspectFill = game.aspectFill, onChange = onAspectFill)
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Mute game audio",
                        subtitle = "Start muted; toggle anytime in Quick menu",
                        checked = game.muted,
                        onCheckedChange = onMuted
                    )
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Hide mouse cursor",
                        subtitle = "Hide desktop cursor graphics during touch play",
                        checked = game.hideCursor,
                        onCheckedChange = onHideCursor
                    )
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Lift dragged customers",
                        subtitle = "Shift dragged customers slightly above your finger",
                        checked = game.dragLift,
                        onCheckedChange = onDragLift
                    )
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Enable cheats",
                        subtitle = "Show this game's cheats in the in-game Quick menu",
                        checked = game.cheatsEnabled,
                        onCheckedChange = onCheatsEnabled
                    )
                }
            }
        }

        // Per-game Save data card
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionHeading("Save data")
            Surface(
                shape = RoundedCornerShape(20.dp),
                color = palette.bgSurface,
                border = BorderStroke(1.dp, palette.borderSubtle)
            ) {
                SaveGameRow(
                    game = game,
                    showHeader = false,
                    onExport = onExportSave,
                    onImport = onImportSave,
                    onReset = onRequestResetSave
                )
            }
        }
    }
}

@Composable
private fun SettingsScreen(
    theme: String,
    versionName: String,
    defaults: GlobalDefaults,
    games: List<GameEntry>,
    onTheme: (String) -> Unit,
    onDefaultAspectFill: (Boolean) -> Unit,
    onDefaultHideCursor: (Boolean) -> Unit,
    onDefaultDragLift: (Boolean) -> Unit,
    onDefaultMuted: (Boolean) -> Unit,
    onKeepScreenAwake: (Boolean) -> Unit,
    onConfirmExit: (Boolean) -> Unit,
    onDefaultCheatsEnabled: (Boolean) -> Unit,
    onExportSave: (String) -> Unit,
    onImportSave: (String) -> Unit,
    onRequestResetSave: (GameEntry) -> Unit
) {
    val palette = LocalDinerPalette.current
    val scroll = rememberScrollState()
    val totalPlayed = remember(games) { games.sumOf { it.playedMs } }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(scroll)
            .padding(horizontal = 20.dp)
            .padding(top = 16.dp, bottom = 112.dp),
        verticalArrangement = Arrangement.spacedBy(24.dp)
    ) {
        Text(
            text = "Settings",
            color = palette.textPrimary,
            fontSize = 23.sp,
            fontWeight = FontWeight.Bold,
            letterSpacing = (-0.3).sp
        )

        // 1. Appearance
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionHeading("Appearance")
            Surface(
                shape = RoundedCornerShape(20.dp),
                color = palette.bgSurface,
                border = BorderStroke(1.dp, palette.borderSubtle)
            ) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    Text(
                        text = "Theme",
                        color = palette.textPrimary,
                        fontSize = 14.5.sp,
                        fontWeight = FontWeight.Medium
                    )
                    SegmentedControl(
                        options = listOf("System", "Light", "Dark"),
                        selected = theme,
                        onSelect = onTheme
                    )
                }
            }
        }

        // 2. Gameplay & controls
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionHeading("Gameplay & controls")
            Surface(
                shape = RoundedCornerShape(20.dp),
                color = palette.bgSurface,
                border = BorderStroke(1.dp, palette.borderSubtle)
            ) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(14.dp)) {
                    DisplayModeRow(aspectFill = defaults.aspectFill, onChange = onDefaultAspectFill)
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Mute game audio",
                        subtitle = "Start games muted; toggle anytime in Quick menu",
                        checked = defaults.muted,
                        onCheckedChange = onDefaultMuted
                    )
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Hide mouse cursor",
                        subtitle = "Hide desktop cursor graphics during touch play",
                        checked = defaults.hideCursor,
                        onCheckedChange = onDefaultHideCursor
                    )
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Lift dragged customers",
                        subtitle = "Shift dragged customers slightly above your finger",
                        checked = defaults.dragLift,
                        onCheckedChange = onDefaultDragLift
                    )
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Keep screen awake",
                        subtitle = "Prevent the display from dimming while playing",
                        checked = defaults.keepScreenAwake,
                        onCheckedChange = onKeepScreenAwake
                    )
                    HorizontalDivider(color = palette.borderSubtle)
                    SettingSwitchRow(
                        title = "Confirm before exiting",
                        subtitle = "Ask before closing a game when pressing Back",
                        checked = defaults.confirmExit,
                        onCheckedChange = onConfirmExit
                    )
                }
            }
        }

        // 3. Cheats
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionHeading("Cheats")
            Surface(
                shape = RoundedCornerShape(20.dp),
                color = palette.bgSurface,
                border = BorderStroke(1.dp, palette.borderSubtle)
            ) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(14.dp)) {
                    SettingSwitchRow(
                        title = "Enable cheats",
                        subtitle = "Show per-game cheats in the in-game Quick menu",
                        checked = defaults.cheatsEnabled,
                        onCheckedChange = onDefaultCheatsEnabled
                    )
                }
            }
        }

        // 4. Saves & backup
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionHeading("Saves & backup")
            Surface(
                shape = RoundedCornerShape(20.dp),
                color = palette.bgSurface,
                border = BorderStroke(1.dp, palette.borderSubtle)
            ) {
                Column {
                    games.forEachIndexed { idx, game ->
                        SaveGameRow(
                            game = game,
                            showHeader = true,
                            onExport = { onExportSave(game.id) },
                            onImport = { onImportSave(game.id) },
                            onReset = { onRequestResetSave(game) }
                        )
                        if (idx < games.lastIndex) {
                            HorizontalDivider(
                                modifier = Modifier.padding(horizontal = 14.dp),
                                color = palette.borderSubtle
                            )
                        }
                    }
                }
            }
        }

        // 5. About & credits
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionHeading("About")
            Surface(
                shape = RoundedCornerShape(20.dp),
                color = palette.bgSurface,
                border = BorderStroke(1.dp, palette.borderSubtle)
            ) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    AboutRow("Version", versionName)
                    HorizontalDivider(color = palette.borderSubtle)
                    AboutRow("Total playtime", formatPlaytimeShort(totalPlayed))
                    HorizontalDivider(color = palette.borderSubtle)
                    AboutRow("Ported by", "xnote12")
                    HorizontalDivider(color = palette.borderSubtle)
                    AboutRow("Original games", "Gamelab / PlayFirst")
                }
            }
        }
    }
}

@Composable
private fun SaveGameRow(
    game: GameEntry,
    showHeader: Boolean,
    onExport: () -> Unit,
    onImport: () -> Unit,
    onReset: () -> Unit
) {
    val palette = LocalDinerPalette.current
    val hasSave = game.savedAtMs > 0L

    Column(
        modifier = Modifier.fillMaxWidth().padding(14.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        if (showHeader) {
            Row(
                horizontalArrangement = Arrangement.spacedBy(12.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                GameIconTile(game.iconRes, size = 40.dp, corner = 10.dp)
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                    Text(
                        text = game.displayName,
                        color = palette.textPrimary,
                        fontSize = 14.5.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                    SaveStatusText(hasSave, game.savedAtMs, game.saveBytes)
                }
            }
        } else {
            SaveStatusText(hasSave, game.savedAtMs, game.saveBytes)
        }

        Row(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            if (hasSave) {
                OutlinedButton(
                    onClick = onExport,
                    shape = RoundedCornerShape(10.dp),
                    border = BorderStroke(1.dp, palette.borderSubtle),
                    contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp),
                    modifier = Modifier.heightIn(min = 40.dp).pressScale()
                ) {
                    Icon(LauncherIcons.ExportArrow, null, Modifier.size(16.dp), tint = palette.textPrimary)
                    Spacer(Modifier.width(6.dp))
                    Text("Export", color = palette.textPrimary, fontSize = 13.sp, fontWeight = FontWeight.Medium)
                }
            }
            OutlinedButton(
                onClick = onImport,
                shape = RoundedCornerShape(10.dp),
                border = BorderStroke(1.dp, palette.borderSubtle),
                contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp),
                modifier = Modifier.heightIn(min = 40.dp).pressScale()
            ) {
                Icon(LauncherIcons.ImportArrow, null, Modifier.size(16.dp), tint = palette.textPrimary)
                Spacer(Modifier.width(6.dp))
                Text("Import", color = palette.textPrimary, fontSize = 13.sp, fontWeight = FontWeight.Medium)
            }
            Spacer(Modifier.weight(1f))
            if (hasSave) {
                Surface(
                    onClick = onReset,
                    shape = RoundedCornerShape(10.dp),
                    color = palette.dangerTint,
                    modifier = Modifier
                        .size(40.dp)
                        .pressScale()
                        .semantics { contentDescription = "Delete ${game.displayName} save" }
                ) {
                    Box(contentAlignment = Alignment.Center) {
                        Icon(
                            imageVector = Icons.Default.Delete,
                            contentDescription = null,
                            tint = palette.onDangerTint,
                            modifier = Modifier.size(18.dp)
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun SaveStatusText(hasSave: Boolean, savedAtMs: Long, saveBytes: Long) {
    val palette = LocalDinerPalette.current
    val text = if (hasSave) {
        val dateStr = DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT)
            .format(Date(savedAtMs))
        val sizeStr = if (saveBytes >= 1024L) {
            String.format("%.1f KB", saveBytes / 1024.0)
        } else {
            "$saveBytes B"
        }
        "Saved $dateStr ($sizeStr)"
    } else {
        "No saved profile yet"
    }
    Text(
        text = text,
        color = palette.textSecondary,
        fontSize = 12.5.sp,
        style = TabularStyle
    )
}

@Composable
private fun DisplayModeRow(aspectFill: Boolean, onChange: (Boolean) -> Unit) {
    val palette = LocalDinerPalette.current
    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        Text(
            text = "Display mode",
            color = palette.textPrimary,
            fontSize = 14.5.sp,
            fontWeight = FontWeight.Medium
        )
        SegmentedControl(
            options = listOf("Fill", "4:3"),
            selected = if (aspectFill) "Fill" else "4:3",
            onSelect = { onChange(it == "Fill") }
        )
    }
}

@Composable
private fun SegmentedControl(
    options: List<String>,
    selected: String,
    onSelect: (String) -> Unit
) {
    val palette = LocalDinerPalette.current
    val outer = RoundedCornerShape(14.dp)
    val inner = RoundedCornerShape(10.dp)
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(outer)
            .background(palette.bgSurfaceElevated)
            .padding(4.dp),
        horizontalArrangement = Arrangement.spacedBy(4.dp)
    ) {
        options.forEach { choice ->
            val isSelected = choice == selected
            Box(
                modifier = Modifier
                    .weight(1f)
                    .heightIn(min = 40.dp)
                    .clip(inner)
                    .background(if (isSelected) palette.bgSurface else Color.Transparent)
                    .then(
                        if (isSelected) Modifier.border(1.dp, palette.borderSubtle, inner)
                        else Modifier
                    )
                    .selectable(selected = isSelected, role = Role.RadioButton) { onSelect(choice) }
                    .padding(horizontal = 8.dp, vertical = 8.dp),
                contentAlignment = Alignment.Center
            ) {
                Text(
                    text = choice,
                    color = if (isSelected) palette.textPrimary else palette.textSecondary,
                    fontSize = 13.5.sp,
                    fontWeight = if (isSelected) FontWeight.SemiBold else FontWeight.Medium,
                    maxLines = 1
                )
            }
        }
    }
}

@Composable
private fun SettingSwitchRow(
    title: String,
    subtitle: String,
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit
) {
    val palette = LocalDinerPalette.current
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .heightIn(min = 48.dp)
            .toggleable(value = checked, role = Role.Switch, onValueChange = onCheckedChange),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(
                text = title,
                color = palette.textPrimary,
                fontSize = 14.5.sp,
                fontWeight = FontWeight.Medium
            )
            Text(
                text = subtitle,
                color = palette.textSecondary,
                fontSize = 12.5.sp,
                lineHeight = 17.sp
            )
        }
        Switch(
            checked = checked,
            onCheckedChange = null,
            colors = SwitchDefaults.colors(
                checkedThumbColor = palette.onAccent,
                checkedTrackColor = palette.accentSolid,
                uncheckedThumbColor = palette.textSecondary,
                uncheckedTrackColor = palette.bgSurfaceElevated,
                uncheckedBorderColor = palette.borderSubtle
            )
        )
    }
}

@Composable
private fun AboutRow(label: String, value: String) {
    val palette = LocalDinerPalette.current
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalAlignment = Alignment.CenterVertically
    ) {
        Text(text = label, color = palette.textSecondary, fontSize = 14.sp)
        Text(
            text = value,
            color = palette.textPrimary,
            fontSize = 14.sp,
            fontWeight = FontWeight.Medium,
            style = TabularStyle
        )
    }
}

@Composable
private fun SectionHeading(text: String) {
    val palette = LocalDinerPalette.current
    Text(
        text = text,
        color = palette.textPrimary,
        fontSize = 15.5.sp,
        fontWeight = FontWeight.SemiBold
    )
}

@Composable
private fun MetaChip(text: String) {
    val palette = LocalDinerPalette.current
    Text(
        text = text,
        color = palette.textSecondary,
        fontSize = 12.sp,
        fontWeight = FontWeight.Medium,
        style = TabularStyle,
        modifier = Modifier
            .clip(RoundedCornerShape(8.dp))
            .background(palette.bgSurfaceElevated)
            .padding(horizontal = 9.dp, vertical = 4.dp)
    )
}

@Composable
private fun GameIconTile(iconRes: Int, size: Dp, corner: Dp) {
    val palette = LocalDinerPalette.current
    val shape = RoundedCornerShape(corner)
    Box(
        modifier = Modifier
            .size(size)
            .clip(shape)
            .border(1.dp, palette.imageOutline, shape)
    ) {
        Image(
            painter = painterResource(iconRes),
            contentDescription = null,
            contentScale = ContentScale.Crop,
            modifier = Modifier.fillMaxSize()
        )
    }
}

private fun formatPlaytimeShort(playedMs: Long): String {
    if (playedMs <= 0L) return "Not played"
    val mins = playedMs / 60000L
    if (mins == 0L) return "< 1m played"
    val hrs = mins / 60L
    val rem = mins % 60L
    return if (hrs > 0L) "${hrs}h ${rem}m" else "${rem}m played"
}

@Preview(showBackground = true, widthDp = 390, heightDp = 800)
@Preview(showBackground = true, widthDp = 800, heightDp = 390)
@Composable
private fun CollectionPreviewLight() {
    val sample = listOf(
        GameEntry("dd1", "Diner Dash", "Original", "2004", R.drawable.ic_game_dd1, true, playedMs = 840000L),
        GameEntry("dd2", "Diner Dash 2", "Restaurant Rescue", "2006", R.drawable.ic_game_dd2, true),
        GameEntry("dd3", "Diner Dash 3", "Flo on the Go", "2006", R.drawable.ic_game_dd3, false),
        GameEntry("dd4", "Diner Dash 4", "Hometown Hero", "2007", R.drawable.ic_game_dd4, false),
        GameEntry("dd5", "Diner Dash 5", "BOOM!", "2010", R.drawable.ic_game_dd5, false),
        GameEntry("dd6", "Diner Dash 6", "Flo Through Time", "2011", R.drawable.ic_game_dd6, false)
    )
    Collection(
        theme = "Light",
        versionName = "0.1.0",
        games = sample,
        featuredId = "dd2",
        defaults = GlobalDefaults(),
        onTheme = {},
        onDefaultAspectFill = {},
        onDefaultHideCursor = {},
        onDefaultDragLift = {},
        onDefaultMuted = {},
        onKeepScreenAwake = {},
        onConfirmExit = {},
        onDefaultCheatsEnabled = {},
        onGameAspectFill = { _, _ -> },
        onGameHideCursor = { _, _ -> },
        onGameDragLift = { _, _ -> },
        onGameMuted = { _, _ -> },
        onGameCheatsEnabled = { _, _ -> },
        onExportSave = {},
        onImportSave = {},
        onResetSave = {},
        onPlay = {}
    )
}
