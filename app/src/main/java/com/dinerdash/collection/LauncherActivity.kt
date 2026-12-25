package com.dinerdash.collection

import android.content.Intent
import android.content.SharedPreferences
import android.os.Bundle
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts.CreateDocument
import androidx.activity.result.contract.ActivityResultContracts.OpenDocument
import androidx.compose.runtime.*
import androidx.lifecycle.lifecycleScope
import com.dinerdash.android.GameActivity
import java.io.File
import java.io.IOException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class LauncherActivity : ComponentActivity() {
    private val preferences by lazy { getSharedPreferences("collection", MODE_PRIVATE) }
    private val dd1Prefs by lazy { getSharedPreferences("dinerdash_android_prefs", MODE_PRIVATE) }
    private val dd2Prefs by lazy { getSharedPreferences(DD2Activity.PREFS_NAME, MODE_PRIVATE) }
    private val dd3Prefs by lazy { getSharedPreferences(DD3Activity.PREFS_NAME, MODE_PRIVATE) }
    private val dd4Prefs by lazy { getSharedPreferences(DD4Activity.PREFS_NAME, MODE_PRIVATE) }
    private val dd5Prefs by lazy { getSharedPreferences(DD5Activity.PREFS_NAME, MODE_PRIVATE) }
    private val dd6Prefs by lazy { getSharedPreferences(DD6Activity.PREFS_NAME, MODE_PRIVATE) }

    private val dd1Save by lazy { File(filesDir, "dinerdash_save/lunchprefs.pref") }
    private val dd2Save by lazy { File(filesDir, "dd2_save/prefs.dat") }
    private val dd3Save by lazy { File(filesDir, "dd3_save/prefs.dat") }
    private val dd4Save by lazy { File(filesDir, "dd4_save/playfirst/dinerdashhometownhero/prefsdb.dat") }
    private val dd5Save by lazy { File(filesDir, "dd5_save/playfirst/diner-dash-5-boom-collectors/prefsdb.dat") }
    private val dd6Save by lazy { File(filesDir, "dd6_save/playfirst/dinerdash4flothroughtime/prefs.dat") }

    private var themeMode by mutableStateOf("System")
    private var featuredId by mutableStateOf("dd2")
    private var defaults by mutableStateOf(GlobalDefaults())
    private var games by mutableStateOf<List<GameEntry>>(emptyList())

    private var pendingSaveGameId = "dd1"

    private val exportLauncher = registerForActivityResult(CreateDocument("application/octet-stream")) { uri ->
        if (uri == null) return@registerForActivityResult
        val sourceFile = saveFileFor(pendingSaveGameId)
        lifecycleScope.launch {
            val message = try {
                if (!sourceFile.exists()) throw IOException("Missing save file")
                withContext(Dispatchers.IO) {
                    sourceFile.inputStream().use { input ->
                        val output = contentResolver.openOutputStream(uri) ?: throw IOException()
                        output.use { input.copyTo(it) }
                    }
                }
                "Save exported"
            } catch (_: IOException) {
                "Unable to export save. Choose another folder and try again."
            } catch (_: SecurityException) {
                "Choose a writable folder and try again."
            }
            Toast.makeText(this@LauncherActivity, message, Toast.LENGTH_LONG).show()
        }
    }

    private val importLauncher = registerForActivityResult(OpenDocument()) { uri ->
        if (uri == null) return@registerForActivityResult
        val targetFile = saveFileFor(pendingSaveGameId)
        lifecycleScope.launch {
            val message = try {
                withContext(Dispatchers.IO) {
                    targetFile.parentFile?.mkdirs()
                    val input = contentResolver.openInputStream(uri) ?: throw IOException()
                    val bytes = input.use { it.readBytes() }
                    if (bytes.isEmpty() || bytes.size > 4 * 1024 * 1024) {
                        throw IOException("Invalid save size")
                    }
                    targetFile.writeBytes(bytes)
                }
                refreshState()
                "Save imported"
            } catch (_: IOException) {
                "Unable to import save. Select a valid save file."
            } catch (_: SecurityException) {
                "Cannot read that file. Choose another location."
            }
            Toast.makeText(this@LauncherActivity, message, Toast.LENGTH_LONG).show()
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        refreshState()

        val versionName = runCatching {
            packageManager.getPackageInfo(packageName, 0).versionName ?: "0.1"
        }.getOrDefault("0.1")

        setContent {
            Collection(
                theme = themeMode,
                versionName = versionName,
                games = games,
                featuredId = featuredId,
                defaults = defaults,
                onTheme = { next ->
                    themeMode = next
                    preferences.edit().putString("theme", next).apply()
                },
                onDefaultAspectFill = { enabled ->
                    preferences.edit().putBoolean("default.aspect_fill", enabled).apply()
                    dd1Prefs.edit().putBoolean("aspect_fill", enabled).apply()
                    dd2Prefs.edit().putBoolean(DD2Activity.KEY_ASPECT_FILL, enabled).apply()
                    dd3Prefs.edit().putBoolean(DD3Activity.KEY_ASPECT_FILL, enabled).apply()
                    dd4Prefs.edit().putBoolean(DD4Activity.KEY_ASPECT_FILL, enabled).apply()
                    dd5Prefs.edit().putBoolean(DD5Activity.KEY_ASPECT_FILL, enabled).apply()
                    dd6Prefs.edit().putBoolean(DD6Activity.KEY_ASPECT_FILL, enabled).apply()
                    refreshState()
                },
                onDefaultHideCursor = { enabled ->
                    preferences.edit().putBoolean("default.hide_cursor", enabled).apply()
                    dd1Prefs.edit().putBoolean("hide_cursor", enabled).apply()
                    dd2Prefs.edit().putBoolean("hide_cursor", enabled).apply()
                    dd3Prefs.edit().putBoolean("hide_cursor", enabled).apply()
                    dd4Prefs.edit().putBoolean("hide_cursor", enabled).apply()
                    dd5Prefs.edit().putBoolean("hide_cursor", enabled).apply()
                    dd6Prefs.edit().putBoolean("hide_cursor", enabled).apply()
                    refreshState()
                },
                onDefaultDragLift = { enabled ->
                    preferences.edit().putBoolean("default.drag_lift", enabled).apply()
                    allGamePrefs().forEach { it.edit().putBoolean("drag_lift", enabled).apply() }
                    refreshState()
                },
                onDefaultMuted = { enabled ->
                    preferences.edit().putBoolean("default.muted", enabled).apply()
                    allGamePrefs().forEach { it.edit().putBoolean("muted", enabled).apply() }
                    refreshState()
                },
                onKeepScreenAwake = { enabled ->
                    preferences.edit().putBoolean("keep_screen_awake", enabled).apply()
                    refreshState()
                },
                onConfirmExit = { enabled ->
                    preferences.edit().putBoolean("confirm_exit", enabled).apply()
                    refreshState()
                },
                onDefaultCheatsEnabled = { enabled ->
                    preferences.edit().putBoolean("default.cheats_enabled", enabled).apply()
                    allGamePrefs().forEach { it.edit().putBoolean("cheats_enabled", enabled).apply() }
                    refreshState()
                },
                onGameAspectFill = { id, enabled ->
                    prefsFor(id).edit().putBoolean("aspect_fill", enabled).apply()
                    refreshState()
                },
                onGameHideCursor = { id, enabled ->
                    prefsFor(id).edit().putBoolean("hide_cursor", enabled).apply()
                    refreshState()
                },
                onGameDragLift = { id, enabled ->
                    prefsFor(id).edit().putBoolean("drag_lift", enabled).apply()
                    refreshState()
                },
                onGameMuted = { id, enabled ->
                    prefsFor(id).edit().putBoolean("muted", enabled).apply()
                    refreshState()
                },
                onGameCheatsEnabled = { id, enabled ->
                    prefsFor(id).edit().putBoolean("cheats_enabled", enabled).apply()
                    refreshState()
                },
                onExportSave = { id ->
                    pendingSaveGameId = id
                    val filename = when (id) {
                        "dd1" -> "lunchprefs.pref"
                        "dd4", "dd5" -> "prefsdb.dat"
                        else -> "prefs.dat"
                    }
                    exportLauncher.launch(filename)
                },
                onImportSave = { id ->
                    pendingSaveGameId = id
                    importLauncher.launch(arrayOf("*/*"))
                },
                onResetSave = { id ->
                    val file = saveFileFor(id)
                    val deleted = !file.exists() || file.delete()
                    refreshState()
                    Toast.makeText(
                        this,
                        if (deleted) "Save deleted" else "Unable to delete save",
                        Toast.LENGTH_SHORT
                    ).show()
                },
                onPlay = { id ->
                    preferences.edit().putString("last_played", id).apply()
                    featuredId = id
                    val target = when (id) {
                        "dd2" -> DD2Activity::class.java
                        "dd3" -> DD3Activity::class.java
                        "dd4" -> DD4Activity::class.java
                        "dd5" -> DD5Activity::class.java
                        "dd6" -> DD6Activity::class.java
                        else -> GameActivity::class.java
                    }
                    startActivity(Intent(this, target))
                }
            )
        }
    }

    override fun onResume() {
        super.onResume()
        refreshState()
    }

    private fun allGamePrefs(): List<SharedPreferences> =
        listOf(dd1Prefs, dd2Prefs, dd3Prefs, dd4Prefs, dd5Prefs, dd6Prefs)

    private fun prefsFor(id: String): SharedPreferences = when (id) {
        "dd2" -> dd2Prefs
        "dd3" -> dd3Prefs
        "dd4" -> dd4Prefs
        "dd5" -> dd5Prefs
        "dd6" -> dd6Prefs
        else -> dd1Prefs
    }

    private fun saveFileFor(id: String): File = when (id) {
        "dd2" -> dd2Save
        "dd3" -> dd3Save
        "dd4" -> dd4Save
        "dd5" -> dd5Save
        "dd6" -> dd6Save
        else -> dd1Save
    }

    private fun refreshState() {
        themeMode = preferences.getString("theme", "System") ?: "System"
        featuredId = preferences.getString("last_played", null) ?: "dd1"
        defaults = GlobalDefaults(
            aspectFill = preferences.getBoolean("default.aspect_fill", dd1Prefs.getBoolean("aspect_fill", true)),
            hideCursor = preferences.getBoolean("default.hide_cursor", dd1Prefs.getBoolean("hide_cursor", true)),
            dragLift = preferences.getBoolean("default.drag_lift", dd1Prefs.getBoolean("drag_lift", true)),
            muted = preferences.getBoolean("default.muted", false),
            keepScreenAwake = preferences.getBoolean("keep_screen_awake", true),
            confirmExit = preferences.getBoolean("confirm_exit", true),
            cheatsEnabled = preferences.getBoolean("default.cheats_enabled", false)
        )

        val dd1Exists = dd1Save.exists()
        val dd2Exists = dd2Save.exists()
        val dd3Exists = dd3Save.exists()
        val dd4Exists = dd4Save.exists()
        val dd5Exists = dd5Save.exists()
        val dd6Exists = dd6Save.exists()

        games = listOf(
            GameEntry(
                id = "dd1",
                title = "Diner Dash",
                subtitle = "",
                year = "2004",
                iconRes = R.drawable.ic_game_dd1,
                playable = true,
                aspectFill = dd1Prefs.getBoolean("aspect_fill", defaults.aspectFill),
                hideCursor = dd1Prefs.getBoolean("hide_cursor", defaults.hideCursor),
                dragLift = dd1Prefs.getBoolean("drag_lift", defaults.dragLift),
                muted = dd1Prefs.getBoolean("muted", defaults.muted),
                cheatsEnabled = dd1Prefs.getBoolean("cheats_enabled", defaults.cheatsEnabled),
                playedMs = preferences.getLong("dd1.played", 0L),
                savedAtMs = if (dd1Exists) dd1Save.lastModified() else 0L,
                saveBytes = if (dd1Exists) dd1Save.length() else 0L
            ),
            GameEntry(
                id = "dd2",
                title = "Diner Dash 2",
                subtitle = "Restaurant Rescue",
                year = "2006",
                iconRes = R.drawable.ic_game_dd2,
                playable = true,
                aspectFill = dd2Prefs.getBoolean(DD2Activity.KEY_ASPECT_FILL, defaults.aspectFill),
                hideCursor = dd2Prefs.getBoolean("hide_cursor", defaults.hideCursor),
                dragLift = dd2Prefs.getBoolean("drag_lift", defaults.dragLift),
                muted = dd2Prefs.getBoolean("muted", defaults.muted),
                cheatsEnabled = dd2Prefs.getBoolean("cheats_enabled", defaults.cheatsEnabled),
                playedMs = preferences.getLong("dd2.played", 0L),
                savedAtMs = if (dd2Exists) dd2Save.lastModified() else 0L,
                saveBytes = if (dd2Exists) dd2Save.length() else 0L
            ),
            GameEntry(
                id = "dd3",
                title = "Diner Dash 3",
                subtitle = "Flo on the Go",
                year = "2006",
                iconRes = R.drawable.ic_game_dd3,
                playable = true,
                aspectFill = dd3Prefs.getBoolean(DD3Activity.KEY_ASPECT_FILL, defaults.aspectFill),
                hideCursor = dd3Prefs.getBoolean("hide_cursor", defaults.hideCursor),
                dragLift = dd3Prefs.getBoolean("drag_lift", defaults.dragLift),
                muted = dd3Prefs.getBoolean("muted", defaults.muted),
                cheatsEnabled = dd3Prefs.getBoolean("cheats_enabled", defaults.cheatsEnabled),
                playedMs = preferences.getLong("dd3.played", 0L),
                savedAtMs = if (dd3Exists) dd3Save.lastModified() else 0L,
                saveBytes = if (dd3Exists) dd3Save.length() else 0L
            ),
            GameEntry(
                id = "dd4",
                title = "Diner Dash 4",
                subtitle = "Hometown Hero",
                year = "2007",
                iconRes = R.drawable.ic_game_dd4,
                playable = true,
                aspectFill = dd4Prefs.getBoolean(DD4Activity.KEY_ASPECT_FILL, defaults.aspectFill),
                hideCursor = dd4Prefs.getBoolean("hide_cursor", defaults.hideCursor),
                dragLift = dd4Prefs.getBoolean("drag_lift", defaults.dragLift),
                muted = dd4Prefs.getBoolean("muted", defaults.muted),
                cheatsEnabled = dd4Prefs.getBoolean("cheats_enabled", defaults.cheatsEnabled),
                playedMs = preferences.getLong("dd4.played", 0L),
                savedAtMs = if (dd4Exists) dd4Save.lastModified() else 0L,
                saveBytes = if (dd4Exists) dd4Save.length() else 0L
            ),
            GameEntry(
                id = "dd5",
                title = "Diner Dash 5",
                subtitle = "BOOM!",
                year = "2010",
                iconRes = R.drawable.ic_game_dd5,
                playable = true,
                aspectFill = dd5Prefs.getBoolean(DD5Activity.KEY_ASPECT_FILL, defaults.aspectFill),
                hideCursor = dd5Prefs.getBoolean("hide_cursor", defaults.hideCursor),
                dragLift = dd5Prefs.getBoolean("drag_lift", defaults.dragLift),
                muted = dd5Prefs.getBoolean("muted", defaults.muted),
                cheatsEnabled = dd5Prefs.getBoolean("cheats_enabled", defaults.cheatsEnabled),
                playedMs = preferences.getLong("dd5.played", 0L),
                savedAtMs = if (dd5Exists) dd5Save.lastModified() else 0L,
                saveBytes = if (dd5Exists) dd5Save.length() else 0L
            ),
            GameEntry(
                id = "dd6",
                title = "Diner Dash",
                subtitle = "Flo Through Time",
                year = "2008",
                iconRes = R.drawable.ic_game_dd6,
                playable = true,
                aspectFill = dd6Prefs.getBoolean(DD6Activity.KEY_ASPECT_FILL, defaults.aspectFill),
                hideCursor = dd6Prefs.getBoolean("hide_cursor", defaults.hideCursor),
                dragLift = dd6Prefs.getBoolean("drag_lift", defaults.dragLift),
                muted = dd6Prefs.getBoolean("muted", defaults.muted),
                cheatsEnabled = dd6Prefs.getBoolean("cheats_enabled", defaults.cheatsEnabled),
                playedMs = preferences.getLong("dd6.played", 0L),
                savedAtMs = if (dd6Exists) dd6Save.lastModified() else 0L,
                saveBytes = if (dd6Exists) dd6Save.length() else 0L
            )
        )
    }
}
