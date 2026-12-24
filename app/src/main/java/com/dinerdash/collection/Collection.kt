package com.dinerdash.collection

import android.app.Activity
import androidx.activity.compose.BackHandler
import androidx.compose.animation.Crossfade
import androidx.compose.foundation.Image
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ArrowBack
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.List
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.tooling.preview.Preview
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.core.view.WindowCompat
import java.text.DateFormat
import java.util.Date

data class GameEntry(
    val id: String,
    val title: String,
    val shortTitle: String,
    val subtitle: String,
    val portraitRes: Int,
    val screenshots: List<Pair<Int, String>>,
    val fill: Boolean,
    val played: Long,
    val saved: Long
)

@Composable
fun Collection(
    theme: String,
    games: List<GameEntry>,
    onTheme: (String) -> Unit,
    onFill: (String, Boolean) -> Unit,
    onExport: (String) -> Unit,
    onPlay: (String) -> Unit
) {
    val dark = theme == "Dark" || (theme == "System" && isSystemInDarkTheme())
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
    val colors = if (dark) darkColorScheme(
        primary = Color(0xFF74E4D4), secondary = Color(0xFF74E4D4), onPrimary = Color(0xFF003832),
        background = Color(0xFF101819), surfaceVariant = Color(0xFF203334),
        onSurfaceVariant = Color(0xFFE2F5F2)
    ) else lightColorScheme(
        primary = Color(0xFF00695E), secondary = Color(0xFF00695E), onPrimary = Color.White,
        background = Color(0xFFF5FAF9), surfaceVariant = Color(0xFFD6F3EC),
        onSurfaceVariant = Color(0xFF103734)
    )
    var page by rememberSaveable { mutableStateOf("Home") }
    var previous by rememberSaveable { mutableStateOf("Home") }
    var selectedGameId by rememberSaveable { mutableStateOf(games.firstOrNull()?.id ?: "dd1") }

    val openDetails: (String) -> Unit = { id ->
        selectedGameId = id
        previous = page
        page = "Game details"
    }
    val back = { page = if (page == "Game details") previous else "Home" }
    BackHandler(page != "Home", onBack = back)

    val selectedGame = games.find { it.id == selectedGameId } ?: games.first()

    MaterialTheme(colorScheme = colors) {
        Scaffold(
            containerColor = colors.background,
            bottomBar = {
                if (page != "Game details") {
                    NavigationBar(containerColor = colors.background) {
                        val sections = listOf(
                            "Home" to Icons.Default.Home,
                            "Library" to Icons.Default.List,
                            "Settings" to Icons.Default.Settings
                        )
                        sections.forEach { (name, icon) ->
                            NavigationBarItem(
                                selected = page == name,
                                onClick = { page = name },
                                icon = { Icon(icon, null) },
                                label = { Text(name) },
                                colors = NavigationBarItemDefaults.colors(
                                    indicatorColor = colors.surfaceVariant,
                                    selectedIconColor = colors.onSurfaceVariant
                                )
                            )
                        }
                    }
                }
            }
        ) { insets ->
            Box(
                Modifier.fillMaxSize().padding(insets).consumeWindowInsets(insets),
                contentAlignment = Alignment.TopCenter
            ) {
                Crossfade(
                    targetState = page,
                    label = "Collection screen",
                    modifier = Modifier.widthIn(max = 920.dp).fillMaxWidth()
                ) { current ->
                    Column(Modifier.padding(horizontal = 20.dp)) {
                        Row(
                            Modifier.fillMaxWidth().padding(vertical = 12.dp),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            if (current == "Game details") {
                                IconButton(onClick = back) { Icon(Icons.Default.ArrowBack, "Back") }
                            }
                            Text(
                                when (current) {
                                    "Home" -> "Diner Dash Collection"
                                    "Game details" -> selectedGame.title
                                    else -> current
                                },
                                style = MaterialTheme.typography.headlineSmall,
                                fontWeight = FontWeight.Bold
                            )
                        }
                        when (current) {
                            "Library" -> Library(games, openDetails)
                            "Settings" -> Appearance(theme, onTheme)
                            "Game details" -> GameDetailsScreen(
                                game = selectedGame,
                                onPlay = { onPlay(selectedGame.id) },
                                onFill = { onFill(selectedGame.id, it) },
                                onExport = { onExport(selectedGame.id) }
                            )
                            else -> HomeScreen(
                                games = games,
                                onPlay = onPlay,
                                onDetails = openDetails
                            )
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun HomeScreen(
    games: List<GameEntry>,
    onPlay: (String) -> Unit,
    onDetails: (String) -> Unit
) {
    val scroll = rememberScrollState()
    BoxWithConstraints(Modifier.fillMaxWidth().verticalScroll(scroll)) {
        val wide = maxWidth >= 640.dp
        if (wide) {
            Column(verticalArrangement = Arrangement.spacedBy(20.dp)) {
                games.chunked(2).forEach { rowGames ->
                    Row(horizontalArrangement = Arrangement.spacedBy(20.dp)) {
                        rowGames.forEach { game ->
                            Column(
                                Modifier.weight(1f),
                                verticalArrangement = Arrangement.spacedBy(12.dp)
                            ) {
                                GameBanner(game, onPlay = { onPlay(game.id) })
                                OutlinedButton(
                                    onClick = { onDetails(game.id) },
                                    modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp)
                                ) {
                                    Text("Game details")
                                }
                            }
                        }
                        if (rowGames.size == 1) Spacer(Modifier.weight(1f))
                    }
                }
                Spacer(Modifier.height(16.dp))
            }
        } else {
            Column(verticalArrangement = Arrangement.spacedBy(20.dp)) {
                games.forEach { game ->
                    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                        GameBanner(game, onPlay = { onPlay(game.id) })
                        OutlinedButton(
                            onClick = { onDetails(game.id) },
                            modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp)
                        ) {
                            Text("Game details")
                        }
                    }
                }
                Spacer(Modifier.height(16.dp))
            }
        }
    }
}

@Composable
private fun GameDetailsScreen(
    game: GameEntry,
    onPlay: () -> Unit,
    onFill: (Boolean) -> Unit,
    onExport: () -> Unit
) {
    val scroll = rememberScrollState()
    BoxWithConstraints(Modifier.fillMaxWidth().verticalScroll(scroll)) {
        val hero: @Composable () -> Unit = {
            GameBanner(game, onPlay = onPlay)
        }
        val extras: @Composable () -> Unit = {
            GameSettings(game.fill, onFill, game.saved, onExport)
            if (game.screenshots.isNotEmpty()) {
                Screenshots(game.screenshots)
            }
            Spacer(Modifier.height(16.dp))
        }
        val gaps = Arrangement.spacedBy(16.dp)
        if (maxWidth >= 640.dp) {
            Row(horizontalArrangement = Arrangement.spacedBy(24.dp)) {
                Column(Modifier.weight(1f), verticalArrangement = gaps) { hero() }
                Column(Modifier.weight(1f), verticalArrangement = gaps) { extras() }
            }
        } else {
            Column(verticalArrangement = gaps) {
                hero()
                extras()
            }
        }
    }
}

@Composable
private fun Appearance(theme: String, onTheme: (String) -> Unit) {
    Column(Modifier.verticalScroll(rememberScrollState())) {
        Text("Appearance", style = MaterialTheme.typography.titleMedium)
        listOf("System", "Light", "Dark").forEach { choice ->
            Row(
                Modifier.fillMaxWidth().heightIn(min = 56.dp)
                    .selectable(choice == theme, role = Role.RadioButton) { onTheme(choice) },
                verticalAlignment = Alignment.CenterVertically
            ) {
                RadioButton(choice == theme, onClick = null)
                Text(if (choice == "System") "Use device theme" else choice, Modifier.padding(start = 16.dp))
            }
        }
    }
}

@Composable
private fun GameSettings(fill: Boolean, onFill: (Boolean) -> Unit, saved: Long, onExport: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().heightIn(min = 56.dp)
            .toggleable(fill, role = Role.Switch, onValueChange = onFill),
        verticalAlignment = Alignment.CenterVertically
    ) {
        Column(Modifier.weight(1f)) {
            Text("Fill screen", style = MaterialTheme.typography.titleMedium)
            Text(if (fill) "Full screen" else "Original 4:3", style = MaterialTheme.typography.bodyMedium)
        }
        Switch(checked = fill, onCheckedChange = null)
    }
    HorizontalDivider()
    Text("Save data", style = MaterialTheme.typography.titleMedium)
    if (saved > 0) {
        Text("Last saved " + DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT).format(Date(saved)))
        OutlinedButton(onClick = onExport) { Text("Export save") }
    } else {
        Text("No saved profile yet")
    }
}

@Composable
private fun GameBanner(game: GameEntry, onPlay: () -> Unit) {
    val minutes = game.played / 60000
    Surface(shape = RoundedCornerShape(28.dp), color = MaterialTheme.colorScheme.surfaceVariant) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Column(
                Modifier.weight(1.25f).padding(start = 20.dp, top = 24.dp, bottom = 24.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                Text(game.title, style = MaterialTheme.typography.headlineSmall, fontWeight = FontWeight.Bold)
                Text(
                    when {
                        game.played == 0L -> game.subtitle
                        minutes == 0L -> "Played under a minute"
                        else -> "Played ${minutes / 60}h ${minutes % 60}m"
                    }
                )
                Button(onClick = onPlay, modifier = Modifier.heightIn(min = 52.dp)) {
                    Icon(Icons.Default.PlayArrow, null)
                    Text(if (game.played > 0) "Play again" else "Play", Modifier.padding(start = 6.dp))
                }
            }
            Image(
                painterResource(game.portraitRes),
                null,
                Modifier.weight(0.75f).height(230.dp).align(Alignment.Bottom),
                contentScale = ContentScale.Fit,
                alignment = Alignment.BottomCenter
            )
        }
    }
}

@Composable
private fun Screenshots(shots: List<Pair<Int, String>>) {
    var selected by rememberSaveable { mutableIntStateOf(-1) }
    Text("Screenshots", style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.SemiBold)
    LazyRow(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        items(shots.size) { index ->
            val (art, name) = shots[index]
            Surface(onClick = { selected = index }, shape = RoundedCornerShape(18.dp)) {
                Image(painterResource(art), name, Modifier.width(224.dp).aspectRatio(4f / 3f))
            }
        }
    }
    if (selected in shots.indices) {
        Dialog(onDismissRequest = { selected = -1 }, properties = DialogProperties(usePlatformDefaultWidth = false)) {
            Column(Modifier.fillMaxSize().safeDrawingPadding(), horizontalAlignment = Alignment.CenterHorizontally) {
                Image(painterResource(shots[selected].first), shots[selected].second, Modifier.fillMaxWidth().weight(1f))
                Button(onClick = { selected = -1 }) { Text("Close") }
            }
        }
    }
}

@Composable
private fun Library(games: List<GameEntry>, onOpen: (String) -> Unit) {
    LazyVerticalGrid(
        columns = GridCells.Adaptive(156.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
        horizontalArrangement = Arrangement.spacedBy(12.dp),
        contentPadding = PaddingValues(vertical = 8.dp)
    ) {
        items(games.size) { index ->
            val game = games[index]
            Surface(
                onClick = { onOpen(game.id) },
                shape = RoundedCornerShape(20.dp),
                color = MaterialTheme.colorScheme.surfaceVariant
            ) {
                Column {
                    Box(Modifier.fillMaxWidth().aspectRatio(4f / 3f), contentAlignment = Alignment.Center) {
                        Image(painterResource(game.portraitRes), null, contentScale = ContentScale.Fit)
                    }
                    Text(game.shortTitle, Modifier.padding(14.dp), style = MaterialTheme.typography.titleMedium)
                }
            }
        }
    }
}

@Preview(showBackground = true, widthDp = 390, heightDp = 800)
@Preview(showBackground = true, widthDp = 800, heightDp = 390)
@Composable
private fun HomePreview() {
    val previewGames = listOf(
        GameEntry("dd1", "Diner Dash", "Diner Dash", "2004 · 50 levels", R.drawable.dd1_portrait, emptyList(), true, 0L, 0L),
        GameEntry("dd2", "Diner Dash 2", "Restaurant Rescue", "2006 · 50 levels", R.drawable.dd2_portrait, emptyList(), true, 0L, 0L)
    )
    Collection("Light", previewGames, {}, { _, _ -> }, {}, {})
}
