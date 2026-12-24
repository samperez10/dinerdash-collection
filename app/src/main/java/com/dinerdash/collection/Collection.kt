package com.dinerdash.collection

import androidx.activity.compose.BackHandler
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
    theme: String, fill: Boolean, played: Long, onTheme: (String) -> Unit,
    onFill: (Boolean) -> Unit, onPlay: () -> Unit
) {
    val dark = theme == "Dark" || (theme == "System" && isSystemInDarkTheme())
    val colors = if (dark) darkColorScheme(
        primary = Color(0xFF74E4D4), onPrimary = Color(0xFF003832),
        background = Color(0xFF101819), surfaceVariant = Color(0xFF203334),
        onSurfaceVariant = Color(0xFFE2F5F2)
    ) else lightColorScheme(
        primary = Color(0xFF00695E), onPrimary = Color.White,
        background = Color(0xFFF5FAF9), surfaceVariant = Color(0xFFD6F3EC),
        onSurfaceVariant = Color(0xFF103734)
    )
    var details by rememberSaveable { mutableStateOf(false) }
    var settings by rememberSaveable { mutableStateOf(false) }
    BackHandler(details) { details = false }
    MaterialTheme(colorScheme = colors) {
        Surface(Modifier.fillMaxSize(), color = colors.background) {
            Column(
                Modifier.safeDrawingPadding().widthIn(max = 780.dp)
                    .verticalScroll(rememberScrollState()).padding(20.dp),
                verticalArrangement = Arrangement.spacedBy(18.dp)
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    if (details) IconButton(onClick = { details = false }) {
                        Icon(Icons.Default.ArrowBack, "Back to collection")
                    }
                    Text(if (details) "Game details" else "Diner Dash Collection",
                        Modifier.weight(1f), style = MaterialTheme.typography.headlineSmall,
                        fontWeight = FontWeight.Bold)
                    IconButton(onClick = { settings = true }) {
                        Icon(Icons.Default.Settings, "Appearance")
                    }
                }
                GameBanner(played, onPlay)
                if (details) {
                    Row(Modifier.fillMaxWidth().heightIn(min = 56.dp)
                        .toggleable(fill, role = Role.Switch, onValueChange = onFill), verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text("Fill screen", style = MaterialTheme.typography.titleMedium)
                            Text(if (fill) "Full screen" else "Original 4:3", style = MaterialTheme.typography.bodyMedium)
                        }
                        Switch(checked = fill, onCheckedChange = null)
                    }
                } else {
                    OutlinedButton(onClick = { details = true }, modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp)) {
                        Text("Game details")
                    }
                }
                Screenshots()
            }
        }
        if (settings) {
            AlertDialog(onDismissRequest = { settings = false },
                title = { Text("Appearance") },
                text = {
                    Column {
                        listOf("System", "Light", "Dark").forEach { choice ->
                            Row(Modifier.fillMaxWidth().heightIn(min = 52.dp)
                                .selectable(choice == theme, role = Role.RadioButton) { onTheme(choice) }, verticalAlignment = Alignment.CenterVertically) {
                                RadioButton(choice == theme, onClick = null)
                                Text(choice, Modifier.padding(start = 16.dp))
                            }
                        }
                    }
                }, confirmButton = { TextButton(onClick = { settings = false }) { Text("Done") } })
        }
    }
}

@Composable
private fun GameBanner(played: Long, onPlay: () -> Unit) {
    val minutes = played / 60000
    Surface(shape = RoundedCornerShape(28.dp), color = MaterialTheme.colorScheme.surfaceVariant) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f).padding(start = 20.dp, top = 24.dp, bottom = 24.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Text("Diner Dash", style = MaterialTheme.typography.headlineMedium, fontWeight = FontWeight.Bold)
                Text(when {
                    played == 0L -> "2004 · 50 levels"
                    minutes == 0L -> "Played under a minute"
                    else -> "Played ${minutes / 60}h ${minutes % 60}m"
                })
                Button(onClick = onPlay, modifier = Modifier.heightIn(min = 52.dp)) {
                    Icon(Icons.Default.PlayArrow, null)
                    Text("Play", Modifier.padding(start = 6.dp))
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
        Dialog(onDismissRequest = { selected = -1 }) {
            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                Image(painterResource(shots[selected].first), shots[selected].second, Modifier.fillMaxWidth())
                Button(onClick = { selected = -1 }) { Text("Close") }
            }
        }
    }
}

@Preview(showBackground = true, widthDp = 390, heightDp = 800)
@Composable
private fun HomePreview() {
    Collection("Light", true, 0L, {}, {}, {})
}

@Preview(showBackground = true, widthDp = 390, heightDp = 800)
@Composable
private fun LibraryPreview() {
    val titles = listOf("Diner Dash", "Restaurant Rescue", "Flo on the Go", "Hometown Hero", "Boom!", "Flo Through Time")
    MaterialTheme {
        Column(Modifier.padding(16.dp)) {
            Text("Library", style = MaterialTheme.typography.headlineLarge)
            LazyVerticalGrid(GridCells.Adaptive(148.dp), verticalArrangement = Arrangement.spacedBy(16.dp),
                horizontalArrangement = Arrangement.spacedBy(12.dp), contentPadding = PaddingValues(vertical = 20.dp)) {
                items(titles.size) { index ->
                    Column {
                        Surface(shape = RoundedCornerShape(20.dp), color = MaterialTheme.colorScheme.surfaceVariant) {
                            Box(Modifier.fillMaxWidth().aspectRatio(4f / 3f), contentAlignment = Alignment.Center) {
                                if (index == 0) Image(painterResource(R.drawable.dd1_portrait), null)
                                else Text("DD${index + 1}", style = MaterialTheme.typography.displaySmall)
                            }
                        }
                        Text(titles[index], Modifier.padding(top = 8.dp), style = MaterialTheme.typography.titleMedium)
                    }
                }
            }
        }
    }
}
