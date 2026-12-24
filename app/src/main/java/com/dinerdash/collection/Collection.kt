package com.dinerdash.collection

import android.app.Activity
import androidx.compose.ui.platform.LocalView
import androidx.core.view.WindowCompat
import androidx.activity.compose.BackHandler
import androidx.compose.animation.Crossfade
import androidx.compose.ui.window.DialogProperties
import java.text.DateFormat
import java.util.Date
import androidx.compose.foundation.*
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.selection.selectable
import androidx.compose.ui.semantics.Role
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.grid.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.tooling.preview.Preview
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog

private val shots = listOf(
    R.drawable.gameplay_order to "Taking orders",
    R.drawable.gameplay_kitchen to "Serving food",
    R.drawable.career_map to "Career map"
)

@Composable
fun Collection(
    theme: String, fill: Boolean, played: Long, saved: Long, onExport: () -> Unit, onTheme: (String) -> Unit,
    onFill: (Boolean) -> Unit, onPlay: () -> Unit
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
    val openDetails = {
        previous = page
        page = "Game details"
    }
    val back = { page = if (page == "Game details") previous else "Home" }
    BackHandler(page != "Home", onBack = back)
    MaterialTheme(colorScheme = colors) {
        Scaffold(
            containerColor = colors.background,
            bottomBar = {
                if (page != "Game details") {
                    NavigationBar(containerColor = colors.background) {
                        val sections = listOf("Home" to Icons.Default.Home,
                            "Library" to Icons.Default.List, "Settings" to Icons.Default.Settings)
                        sections.forEach { (name, icon) ->
                            NavigationBarItem(selected = page == name, onClick = { page = name },
                                icon = { Icon(icon, null) }, label = { Text(name) },
                                colors = NavigationBarItemDefaults.colors(
                                    indicatorColor = colors.surfaceVariant,
                                    selectedIconColor = colors.onSurfaceVariant))
                        }
                    }
                }
            }
        ) { insets ->
            Box(Modifier.fillMaxSize().padding(insets).consumeWindowInsets(insets),
                contentAlignment = Alignment.TopCenter) {
                Crossfade(targetState = page, label = "Collection screen",
                    modifier = Modifier.widthIn(max = 920.dp).fillMaxWidth()) { current ->
                    Column(Modifier.padding(horizontal = 20.dp)) {
                        Row(Modifier.fillMaxWidth().padding(vertical = 12.dp),
                            verticalAlignment = Alignment.CenterVertically) {
                            if (current == "Game details") {
                                IconButton(onClick = back) { Icon(Icons.Default.ArrowBack, "Back") }
                            }
                            Text(if (current == "Home") "Diner Dash Collection" else current,
                                style = MaterialTheme.typography.headlineSmall, fontWeight = FontWeight.Bold)
                        }
                        when (current) {
                            "Library" -> Library(listOf("Diner Dash"), openDetails)
                            "Settings" -> Appearance(theme, onTheme)
                            else -> {
                                val details = current == "Game details"
                                val scroll = rememberScrollState()
                                BoxWithConstraints(Modifier.fillMaxWidth().verticalScroll(scroll)) {
                                    val hero: @Composable () -> Unit = {
                                        GameBanner(played, onPlay)
                                        if (!details) {
                                            OutlinedButton(onClick = openDetails,
                                                modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp)) {
                                                Text("Game details")
                                            }
                                        }
                                    }
                                    val extras: @Composable () -> Unit = {
                                        if (details) GameSettings(fill, onFill, saved, onExport)
                                        Screenshots()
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
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun Appearance(theme: String, onTheme: (String) -> Unit) {
    Column(Modifier.verticalScroll(rememberScrollState())) {
        Text("Appearance", style = MaterialTheme.typography.titleMedium)
        listOf("System", "Light", "Dark").forEach { choice ->
            Row(Modifier.fillMaxWidth().heightIn(min = 56.dp)
                .selectable(choice == theme, role = Role.RadioButton) { onTheme(choice) },
                verticalAlignment = Alignment.CenterVertically) {
                RadioButton(choice == theme, onClick = null)
                Text(if (choice == "System") "Use device theme" else choice, Modifier.padding(start = 16.dp))
            }
        }
    }
}

@Composable
private fun GameSettings(fill: Boolean, onFill: (Boolean) -> Unit, saved: Long, onExport: () -> Unit) {
    Row(Modifier.fillMaxWidth().heightIn(min = 56.dp)
        .toggleable(fill, role = Role.Switch, onValueChange = onFill),
        verticalAlignment = Alignment.CenterVertically) {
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
private fun GameBanner(played: Long, onPlay: () -> Unit) {
    val minutes = played / 60000
    Surface(shape = RoundedCornerShape(28.dp), color = MaterialTheme.colorScheme.surfaceVariant) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1.2f).padding(start = 20.dp, top = 24.dp, bottom = 24.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Text("Diner Dash", style = MaterialTheme.typography.headlineMedium, fontWeight = FontWeight.Bold)
                Text(when {
                    played == 0L -> "2004 · 50 levels"
                    minutes == 0L -> "Played under a minute"
                    else -> "Played ${minutes / 60}h ${minutes % 60}m"
                })
                Button(onClick = onPlay, modifier = Modifier.heightIn(min = 52.dp)) {
                    Icon(Icons.Default.PlayArrow, null)
                    Text(if (played > 0) "Play again" else "Play", Modifier.padding(start = 6.dp))
                }
            }
            Image(painterResource(R.drawable.dd1_portrait), null,
                Modifier.weight(0.8f).height(244.dp).align(Alignment.Bottom),
                contentScale = ContentScale.Fit, alignment = Alignment.BottomCenter)
        }
    }
}

@Composable
private fun Screenshots() {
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
    if (selected >= 0) {
        Dialog(onDismissRequest = { selected = -1 }, properties = DialogProperties(usePlatformDefaultWidth = false)) {
            Column(Modifier.fillMaxSize().safeDrawingPadding(), horizontalAlignment = Alignment.CenterHorizontally) {
                Image(painterResource(shots[selected].first), shots[selected].second, Modifier.fillMaxWidth().weight(1f))
                Button(onClick = { selected = -1 }) { Text("Close") }
            }
        }
    }
}

@Composable
private fun Library(titles: List<String>, onOpen: () -> Unit) {
    LazyVerticalGrid(
        columns = GridCells.Adaptive(148.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
        horizontalArrangement = Arrangement.spacedBy(12.dp),
        contentPadding = PaddingValues(vertical = 8.dp)
    ) {
        items(titles.size) { index ->
            Surface(onClick = onOpen, shape = RoundedCornerShape(20.dp),
                color = MaterialTheme.colorScheme.surfaceVariant) {
                Column {
                    Box(Modifier.fillMaxWidth().aspectRatio(4f / 3f), contentAlignment = Alignment.Center) {
                        if (index == 0) Image(painterResource(R.drawable.dd1_portrait), null)
                        else Text("DD${index + 1}", style = MaterialTheme.typography.displaySmall)
                    }
                    Text(titles[index], Modifier.padding(14.dp), style = MaterialTheme.typography.titleMedium)
                }
            }
        }
    }
}

@Preview(showBackground = true, widthDp = 390, heightDp = 800)
@Preview(showBackground = true, widthDp = 800, heightDp = 390)
@Composable
private fun HomePreview() {
    Collection("Light", true, 0L, 0L, {}, {}, {}, {})
}

@Preview(showBackground = true, widthDp = 390, heightDp = 800)
@Composable
private fun LibraryPreview() {
    MaterialTheme {
        Library(listOf("Diner Dash", "Restaurant Rescue", "Flo on the Go",
            "Hometown Hero", "Boom!", "Flo Through Time")) {}
    }
}
