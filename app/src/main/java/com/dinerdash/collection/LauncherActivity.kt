package com.dinerdash.collection

import android.content.Intent
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.runtime.*
import com.dinerdash.android.GameActivity

class LauncherActivity : ComponentActivity() {
    private val preferences by lazy { getSharedPreferences("collection", MODE_PRIVATE) }
    private val display by lazy { getSharedPreferences("dinerdash_android_prefs", MODE_PRIVATE) }
    private var fill by mutableStateOf(true)
    private var played by mutableLongStateOf(0L)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            var theme by remember { mutableStateOf(preferences.getString("theme", "System") ?: "System") }
            Collection(
                theme = theme, fill = fill, played = played,
                onTheme = {
                    theme = it
                    preferences.edit().putString("theme", it).apply()
                },
                onFill = {
                    fill = it
                    display.edit().putBoolean("aspect_fill", it).apply()
                },
                onPlay = {
                    startActivity(Intent(this, GameActivity::class.java))
                }
            )
        }
    }

    override fun onResume() {
        super.onResume()
        fill = display.getBoolean("aspect_fill", true)
        played = preferences.getLong("dd1.played", 0)
    }
}
