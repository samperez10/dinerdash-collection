package com.dinerdash.collection

import android.content.Intent
import android.os.Bundle
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts.CreateDocument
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
    private val dd1Display by lazy { getSharedPreferences("dinerdash_android_prefs", MODE_PRIVATE) }
    private val dd2Display by lazy { getSharedPreferences(DD2Activity.PREFS_NAME, MODE_PRIVATE) }

    private val dd1Save by lazy { File(filesDir, "dinerdash_save/lunchprefs.pref") }
    private val dd2Save by lazy { File(filesDir, "dd2_save/prefs.dat") }

    private var dd1Fill by mutableStateOf(true)
    private var dd1Played by mutableLongStateOf(0L)
    private var dd1Saved by mutableLongStateOf(0L)

    private var dd2Fill by mutableStateOf(true)
    private var dd2Played by mutableLongStateOf(0L)
    private var dd2Saved by mutableLongStateOf(0L)

    private var exportTargetGame = "dd1"

    private val export = registerForActivityResult(CreateDocument("application/octet-stream")) { uri ->
        if (uri == null) return@registerForActivityResult
        val sourceFile = if (exportTargetGame == "dd2") dd2Save else dd1Save
        lifecycleScope.launch {
            val result = try {
                withContext(Dispatchers.IO) {
                    sourceFile.inputStream().use { source ->
                        val output = contentResolver.openOutputStream(uri) ?: throw IOException()
                        output.use { source.copyTo(it) }
                    }
                }
                "Save exported"
            } catch (_: IOException) {
                "Couldn’t export save. Try another folder."
            } catch (_: SecurityException) {
                "Choose a folder you can write to."
            }
            Toast.makeText(this@LauncherActivity, result, Toast.LENGTH_LONG).show()
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        val dd1Shots = listOf(
            R.drawable.gameplay_order to "Taking orders",
            R.drawable.gameplay_kitchen to "Serving food",
            R.drawable.career_map to "Career map"
        )
        val dd2Shots = listOf(
            R.drawable.dd2_story_intro to "Story intro",
            R.drawable.dd2_dinertown_map to "DinerTown map",
            R.drawable.dd2_darlas_cafe to "Darla's Cafe"
        )
        setContent {
            var theme by remember { mutableStateOf(preferences.getString("theme", "System") ?: "System") }
            val games = listOf(
                GameEntry(
                    id = "dd1",
                    title = "Diner Dash",
                    shortTitle = "Diner Dash",
                    subtitle = "2004 · 50 levels",
                    portraitRes = R.drawable.dd1_portrait,
                    screenshots = dd1Shots,
                    fill = dd1Fill,
                    played = dd1Played,
                    saved = dd1Saved
                ),
                GameEntry(
                    id = "dd2",
                    title = "Diner Dash 2",
                    shortTitle = "Restaurant Rescue",
                    subtitle = "2006 · 50 levels · 5 restaurants",
                    portraitRes = R.drawable.dd2_portrait,
                    screenshots = dd2Shots,
                    fill = dd2Fill,
                    played = dd2Played,
                    saved = dd2Saved
                )
            )
            Collection(
                theme = theme,
                games = games,
                onTheme = {
                    theme = it
                    preferences.edit().putString("theme", it).apply()
                },
                onFill = { gameId, fill ->
                    if (gameId == "dd2") {
                        dd2Fill = fill
                        dd2Display.edit().putBoolean(DD2Activity.KEY_ASPECT_FILL, fill).apply()
                    } else {
                        dd1Fill = fill
                        dd1Display.edit().putBoolean("aspect_fill", fill).apply()
                    }
                },
                onExport = { gameId ->
                    exportTargetGame = gameId
                    export.launch(if (gameId == "dd2") "prefs.dat" else "lunchprefs.pref")
                },
                onPlay = { gameId ->
                    val target = if (gameId == "dd2") DD2Activity::class.java else GameActivity::class.java
                    startActivity(Intent(this, target))
                }
            )
        }
    }

    override fun onResume() {
        super.onResume()
        dd1Fill = dd1Display.getBoolean("aspect_fill", true)
        dd1Played = preferences.getLong("dd1.played", 0L)
        dd1Saved = dd1Save.lastModified()

        dd2Fill = dd2Display.getBoolean(DD2Activity.KEY_ASPECT_FILL, true)
        dd2Played = preferences.getLong("dd2.played", 0L)
        dd2Saved = dd2Save.lastModified()
    }
}
