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
    private val display by lazy { getSharedPreferences("dinerdash_android_prefs", MODE_PRIVATE) }
    private val save by lazy { File(filesDir, "dinerdash_save/lunchprefs.pref") }
    private var fill by mutableStateOf(true)
    private var played by mutableLongStateOf(0L)
    private var saved by mutableLongStateOf(0L)
    private val export = registerForActivityResult(CreateDocument("application/octet-stream")) { uri ->
        if (uri == null) return@registerForActivityResult
        lifecycleScope.launch {
            val result = try {
                withContext(Dispatchers.IO) {
                    save.inputStream().use { source ->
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
        setContent {
            var theme by remember { mutableStateOf(preferences.getString("theme", "System") ?: "System") }
            Collection(
                theme = theme, fill = fill, played = played, saved = saved,
                onTheme = {
                    theme = it
                    preferences.edit().putString("theme", it).apply()
                },
                onFill = {
                    fill = it
                    display.edit().putBoolean("aspect_fill", it).apply()
                },
                onExport = { export.launch("lunchprefs.pref") },
                onPlay = { startActivity(Intent(this, GameActivity::class.java)) }
            )
        }
    }

    override fun onResume() {
        super.onResume()
        fill = display.getBoolean("aspect_fill", true)
        played = preferences.getLong("dd1.played", 0)
        saved = save.lastModified()
    }
}
