package com.dinerdash.collection

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.res.AssetManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.FrameLayout
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import com.dinerdash.android.FloatingMenuOverlay
import com.dinerdash.android.GameSurfaceView
import java.io.File

class DD5Activity : Activity(), SurfaceHolder.Callback {

    companion object {
        private var nativeLoaded = false
        private var nativeLoadError: String? = null

        init {
            try {
                System.loadLibrary("dinerdash5")
                nativeLoaded = true
            } catch (t: Throwable) {
                nativeLoadError = t.toString()
            }
        }

        const val PREFS_NAME = "dd5_android_prefs"
        private const val COLLECTION_PREFS = "collection"
        const val KEY_ASPECT_FILL = "aspect_fill"
        private const val KEY_HIDE_CURSOR = "hide_cursor"
        private const val KEY_DRAG_LIFT = "drag_lift"
        private const val KEY_MUTED = "muted"
        private const val KEY_CHEATS_ENABLED = "cheats_enabled"
        private const val KEY_FREEZE_PATIENCE = "cheat_freeze_patience"
        private const val KEY_TURBO_FLO = "cheat_turbo_flo"
        private const val KEY_INSTANT_COOK = "cheat_instant_cook"
        private const val KEY_INSTANT_REFILLS = "cheat_instant_refills"
        private const val KEY_DOUBLE_SCORE = "cheat_double_score"
        private const val KEY_UNLOCK_ALL = "cheat_unlock_all"

        private const val GAME_W = 800
        private const val GAME_H = 600
        private const val DRAG_LIFT_STAGE_PX = 28
        private const val BTN_LEFT = 0

        private const val VK_BACK = 0x08
        private const val VK_RETURN = 0x0D

        private const val UI_TEXT_INPUT = 1 shl 2
        private const val UI_DRAGGING_PARTY = 1 shl 3
        private const val UI_QUIT_REQUESTED = 1 shl 5

        private const val CHEAT_FREEZE_PATIENCE = 1 shl 0
        private const val CHEAT_TURBO_FLO = 1 shl 1
        private const val CHEAT_INSTANT_COOK = 1 shl 2
        private const val CHEAT_INSTANT_REFILLS = 1 shl 3
        private const val CHEAT_DOUBLE_SCORE = 1 shl 4
        private const val CHEAT_UNLOCK_ALL = 1 shl 5
        private const val CHEAT_DEV_MODE = 1 shl 6

        private const val ACTION_WIN_LEVEL = 1
        private const val ACTION_UNLOCK_OUTFITS = 2
        private const val ACTION_ADD_CASH = 3
    }

    private external fun nativeStartGame(
        assetManager: AssetManager,
        saveDir: String,
        surface: Surface,
        surfW: Int,
        surfH: Int,
        aspectFill: Boolean,
        hideCursor: Boolean
    ): Long
    private external fun nativeSurfaceCreated(sessionId: Long, surface: Surface, width: Int, height: Int)
    private external fun nativeSurfaceChanged(sessionId: Long, width: Int, height: Int)
    private external fun nativeSurfaceDestroyed(sessionId: Long)
    private external fun nativeSetPaused(sessionId: Long, paused: Boolean)
    private external fun nativeSetAspectFill(sessionId: Long, fill: Boolean)
    private external fun nativeSetHideCursor(sessionId: Long, hide: Boolean)
    private external fun nativeSetMuted(sessionId: Long, muted: Boolean)
    private external fun nativeSetCheatFlags(sessionId: Long, flags: Int)
    private external fun nativeTriggerCheatAction(sessionId: Long, action: Int)
    private external fun nativeMapTouch(sx: Float, sy: Float): Int
    private external fun nativeSendMouseMove(sessionId: Long, gx: Int, gy: Int)
    private external fun nativeSendMouseButton(sessionId: Long, btn: Int, down: Boolean, gx: Int, gy: Int)
    private external fun nativeSendKey(sessionId: Long, vk: Int, down: Boolean, ch: Int)
    private external fun nativeRequestQuit(sessionId: Long)
    private external fun nativeGetUiStateMask(sessionId: Long): Int
    private external fun nativeIsPointInTextField(sessionId: Long, gx: Int, gy: Int): Boolean
    private external fun nativeGetLastError(sessionId: Long): String?
    private external fun nativeFrameCount(): Long

    private lateinit var rootFrame: FrameLayout
    private lateinit var surfaceView: GameSurfaceView
    private lateinit var floatingMenu: FloatingMenuOverlay
    private lateinit var saveDir: File
    private val uiHandler = Handler(Looper.getMainLooper())

    private var gameStarted = false
    private var sessionId = 0L
    private var sessionStartMs = 0L
    private var textInputActive = false
    private var imeVisibleFallback = false
    private var draggingParty = false
    private var activePointerId = MotionEvent.INVALID_POINTER_ID
    private var backInvokedCallback: OnBackInvokedCallback? = null
    private var exitDialog: AlertDialog? = null

    private var aspectFill = true
    private var hideCursor = true
    private var dragLift = true
    private var muted = false
    private var keepScreenAwake = true
    private var confirmExit = true
    private var cheatsEnabled = false
    private var freezePatience = false
    private var turboFlo = false
    private var instantCook = false
    private var instantRefills = false
    private var doubleScore = false
    private var unlockAll = false

    private val pollRunnable = object : Runnable {
        override fun run() {
            if (nativeLoaded && gameStarted && sessionId != 0L) {
                val mask = nativeGetUiStateMask(sessionId)
                if ((mask and UI_QUIT_REQUESTED) != 0) {
                    val err = nativeGetLastError(sessionId)
                    if (!err.isNullOrBlank()) {
                        gameStarted = false
                        AlertDialog.Builder(this@DD5Activity)
                            .setTitle("Diner Dash 5 Error")
                            .setMessage(err)
                            .setPositiveButton("Close") { _, _ -> finish() }
                            .setCancelable(false)
                            .show()
                    } else {
                        finish()
                    }
                    return
                }
                val wantIme = (mask and UI_TEXT_INPUT) != 0
                if (wantIme != textInputActive) {
                    textInputActive = wantIme
                    if (wantIme) showSoftKeyboard() else hideSoftKeyboard()
                }
                draggingParty = (mask and UI_DRAGGING_PARTY) != 0
                floatingMenu.updateState(
                    FloatingMenuOverlay.State(
                        aspectFill = aspectFill,
                        muted = muted,
                        hideCursor = hideCursor,
                        cheatsEnabled = cheatsEnabled,
                        freezePatience = freezePatience,
                        turboFlo = turboFlo,
                        instantCook = instantCook,
                        instantRefills = instantRefills,
                        doubleScore = doubleScore,
                        unlockAll = unlockAll
                    )
                )
            }
            uiHandler.postDelayed(this, 100L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        saveDir = File(filesDir, "dd5_save").apply {
            mkdirs()
            File(this, "playfirst/diner-dash-5-boom-collectors").mkdirs()
        }
        loadPrefs()
        applyKeepScreenAwake()

        rootFrame = FrameLayout(this)
        surfaceView = GameSurfaceView(
            this,
            onCommitText = { text ->
                for (ch in text) {
                    if (ch == '\n' || ch == '\r') {
                        sendTapKey(VK_RETURN, 13)
                    } else if (ch.code in 32..126) {
                        sendTapKey(0, ch.code)
                    }
                }
            },
            onBackspace = { sendTapKey(VK_BACK, 8) },
            onEnter = {
                sendTapKey(VK_RETURN, 13)
                hideSoftKeyboard()
            }
        )
        surfaceView.holder.addCallback(this)
        surfaceView.setOnTouchListener { _, event -> handleTouch(event) }

        floatingMenu = FloatingMenuOverlay(
            this,
            object : FloatingMenuOverlay.Callbacks {
                override fun onToggleAspectFill(fill: Boolean) {
                    aspectFill = fill
                    savePrefs()
                    if (nativeLoaded && gameStarted && sessionId != 0L) nativeSetAspectFill(sessionId, fill)
                }
                override fun onToggleMuted(isMuted: Boolean) {
                    muted = isMuted
                    savePrefs()
                    if (nativeLoaded && gameStarted && sessionId != 0L) nativeSetMuted(sessionId, isMuted)
                }
                override fun onToggleHideCursor(hide: Boolean) {
                    hideCursor = hide
                    savePrefs()
                    if (nativeLoaded && gameStarted && sessionId != 0L) nativeSetHideCursor(sessionId, hide)
                }
                override fun onToggleFreezePatience(enabled: Boolean) {
                    freezePatience = enabled
                    savePrefs()
                    pushCheatFlags()
                }
                override fun onToggleTurboFlo(enabled: Boolean) {
                    turboFlo = enabled
                    savePrefs()
                    pushCheatFlags()
                }
                override fun onToggleInstantCook(enabled: Boolean) {
                    instantCook = enabled
                    savePrefs()
                    pushCheatFlags()
                }
                override fun onToggleInstantRefills(enabled: Boolean) {
                    instantRefills = enabled
                    savePrefs()
                    pushCheatFlags()
                }
                override fun onToggleDoubleScore(enabled: Boolean) {
                    doubleScore = enabled
                    savePrefs()
                    pushCheatFlags()
                }
                override fun onToggleUnlockAll(enabled: Boolean) {
                    unlockAll = enabled
                    savePrefs()
                    pushCheatFlags()
                }
                override fun onWinLevel() {
                    if (nativeLoaded && gameStarted && sessionId != 0L && cheatsEnabled) {
                        nativeTriggerCheatAction(sessionId, ACTION_WIN_LEVEL)
                    }
                }
                override fun onUnlockOutfits() {
                    if (nativeLoaded && gameStarted && sessionId != 0L && cheatsEnabled) {
                        nativeTriggerCheatAction(sessionId, ACTION_UNLOCK_OUTFITS)
                    }
                }
                override fun onAddCash() {
                    if (nativeLoaded && gameStarted && sessionId != 0L && cheatsEnabled) {
                        nativeTriggerCheatAction(sessionId, ACTION_ADD_CASH)
                        android.widget.Toast.makeText(
                            this@DD5Activity,
                            "+$10,000 shop cash added (open Shop to spend)",
                            android.widget.Toast.LENGTH_SHORT
                        ).show()
                    }
                }
                override fun onExitToLauncher() {
                    requestExit()
                }
                override fun onMenuDismissed() {
                    applyImmersiveFullscreen()
                }
            },
            FloatingMenuOverlay.Capabilities.DD5
        )

        val match = FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT
        )
        rootFrame.addView(surfaceView, match)
        rootFrame.addView(floatingMenu, match)
        setContentView(rootFrame)
        applyImmersiveFullscreen()

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            val cb = OnBackInvokedCallback { handleBackPressed() }
            backInvokedCallback = cb
            onBackInvokedDispatcher.registerOnBackInvokedCallback(
                OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                cb
            )
        }

        if (!nativeLoaded) {
            AlertDialog.Builder(this)
                .setTitle("Diner Dash 5 Launch Error")
                .setMessage("Failed to load native library: $nativeLoadError")
                .setPositiveButton("Close") { _, _ -> finish() }
                .setCancelable(false)
                .show()
        }
    }

    private fun buildCheatMask(): Int {
        if (!cheatsEnabled) return 0
        var mask = CHEAT_DEV_MODE
        if (freezePatience) mask = mask or CHEAT_FREEZE_PATIENCE
        if (turboFlo) mask = mask or CHEAT_TURBO_FLO
        if (instantCook) mask = mask or CHEAT_INSTANT_COOK
        if (instantRefills) mask = mask or CHEAT_INSTANT_REFILLS
        if (doubleScore) mask = mask or CHEAT_DOUBLE_SCORE
        if (unlockAll) mask = mask or CHEAT_UNLOCK_ALL
        return mask
    }

    private fun pushCheatFlags() {
        if (nativeLoaded && gameStarted && sessionId != 0L) {
            nativeSetCheatFlags(sessionId, buildCheatMask())
        }
    }

    private fun applyKeepScreenAwake() {
        if (keepScreenAwake) {
            window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        } else {
            window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
    }

    override fun onResume() {
        super.onResume()
        loadPrefs()
        applyKeepScreenAwake()
        sessionStartMs = SystemClock.elapsedRealtime()
        applyImmersiveFullscreen()
        if (nativeLoaded && gameStarted && sessionId != 0L) {
            nativeSetAspectFill(sessionId, aspectFill)
            nativeSetHideCursor(sessionId, hideCursor)
            nativeSetMuted(sessionId, muted)
            pushCheatFlags()
            nativeSetPaused(sessionId, false)
        }
        uiHandler.removeCallbacks(pollRunnable)
        uiHandler.post(pollRunnable)
    }

    override fun onPause() {
        uiHandler.removeCallbacks(pollRunnable)
        if (isImeCurrentlyVisible()) {
            hideSoftKeyboard()
        }
        if (sessionStartMs > 0L) {
            val elapsed = (SystemClock.elapsedRealtime() - sessionStartMs).coerceAtLeast(0L)
            sessionStartMs = 0L
            val stats = getSharedPreferences(COLLECTION_PREFS, Context.MODE_PRIVATE)
            stats.edit().putLong("dd5.played", stats.getLong("dd5.played", 0L) + elapsed).apply()
        }
        if (nativeLoaded && gameStarted && sessionId != 0L) {
            if (isFinishing) {
                nativeRequestQuit(sessionId)
                gameStarted = false
            } else {
                nativeSetPaused(sessionId, true)
            }
        }
        super.onPause()
    }

    override fun onDestroy() {
        uiHandler.removeCallbacks(pollRunnable)
        exitDialog?.dismiss()
        exitDialog = null
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            backInvokedCallback?.let { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it) }
            backInvokedCallback = null
        }
        if (nativeLoaded && gameStarted && sessionId != 0L) {
            nativeRequestQuit(sessionId)
            gameStarted = false
        }
        super.onDestroy()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applyImmersiveFullscreen()
    }

    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        handleBackPressed()
    }

    private fun handleBackPressed() {
        if (floatingMenu.isExpanded) {
            floatingMenu.close()
            return
        }
        if (isImeCurrentlyVisible()) {
            hideSoftKeyboard()
            return
        }
        requestExit()
    }

    private fun requestExit() {
        if (!confirmExit) {
            finish()
            return
        }
        if (exitDialog?.isShowing == true) {
            exitDialog?.dismiss()
            return
        }
        exitDialog = AlertDialog.Builder(this)
            .setTitle("Exit Diner Dash 5?")
            .setPositiveButton("Exit") { _, _ -> finish() }
            .setNegativeButton("Resume", null)
            .setOnDismissListener {
                exitDialog = null
                applyImmersiveFullscreen()
            }
            .show()
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (nativeLoaded && gameStarted && event != null) {
            when (keyCode) {
                KeyEvent.KEYCODE_DEL -> {
                    sendTapKey(VK_BACK, 8)
                    return true
                }
                KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> {
                    sendTapKey(VK_RETURN, 13)
                    return true
                }
                else -> {
                    val ch = event.unicodeChar
                    if (ch in 32..126) {
                        sendTapKey(0, ch)
                        return true
                    }
                }
            }
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        if (!nativeLoaded) return
        val rect = holder.surfaceFrame
        val w = rect.width().coerceAtLeast(1)
        val h = rect.height().coerceAtLeast(1)
        if (!gameStarted) {
            gameStarted = true
            sessionId = nativeStartGame(assets, saveDir.absolutePath, holder.surface, w, h, aspectFill, hideCursor)
            if (sessionId != 0L) {
                nativeSetMuted(sessionId, muted)
                pushCheatFlags()
            }
        } else if (sessionId != 0L) {
            nativeSurfaceCreated(sessionId, holder.surface, w, h)
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (!nativeLoaded || sessionId == 0L) return
        nativeSurfaceChanged(sessionId, width.coerceAtLeast(1), height.coerceAtLeast(1))
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        if (!nativeLoaded || sessionId == 0L) return
        nativeSurfaceDestroyed(sessionId)
    }

    private fun mapToGame(x: Float, y: Float, applyLift: Boolean): Pair<Int, Int>? {
        val packed = nativeMapTouch(x, y)
        if (packed < 0) return null
        val gx = ((packed ushr 16) and 0xFFFF).coerceIn(0, GAME_W - 1)
        var gy = (packed and 0xFFFF).coerceIn(0, GAME_H - 1)
        if (applyLift && dragLift && draggingParty) {
            gy = (gy - DRAG_LIFT_STAGE_PX).coerceIn(0, GAME_H - 1)
        }
        return gx to gy
    }

    private fun handleTouch(event: MotionEvent): Boolean {
        if (!nativeLoaded || !gameStarted) return false
        if (floatingMenu.isExpanded) return true
        floatingMenu.notifyUserActivity()

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                activePointerId = event.getPointerId(0)
                val pos = mapToGame(event.x, event.y, applyLift = false) ?: return true
                val (gx, gy) = pos
                if (textInputActive && nativeIsPointInTextField(sessionId, gx, gy)) {
                    showSoftKeyboard()
                }
                nativeSendMouseMove(sessionId, gx, gy)
                nativeSendMouseButton(sessionId, BTN_LEFT, true, gx, gy)
            }
            MotionEvent.ACTION_MOVE -> {
                val idx = event.findPointerIndex(activePointerId)
                if (idx >= 0) {
                    val pos = mapToGame(event.getX(idx), event.getY(idx), applyLift = true)
                    if (pos != null) {
                        nativeSendMouseMove(sessionId, pos.first, pos.second)
                    }
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                val idx = event.findPointerIndex(activePointerId).let { if (it >= 0) it else 0 }
                val pos = mapToGame(event.getX(idx), event.getY(idx), applyLift = true)
                if (pos != null) {
                    nativeSendMouseMove(sessionId, pos.first, pos.second)
                    nativeSendMouseButton(sessionId, BTN_LEFT, false, pos.first, pos.second)
                }
                activePointerId = MotionEvent.INVALID_POINTER_ID
            }
        }
        return true
    }

    private fun sendTapKey(vk: Int, ch: Int) {
        if (!nativeLoaded || !gameStarted || sessionId == 0L) return
        nativeSendKey(sessionId, vk, true, ch)
        nativeSendKey(sessionId, vk, false, ch)
    }

    private fun isImeCurrentlyVisible(): Boolean {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            val insets = window.decorView.rootWindowInsets
            if (insets != null) return insets.isVisible(WindowInsets.Type.ime())
        }
        return imeVisibleFallback
    }

    private fun showSoftKeyboard() {
        imeVisibleFallback = true
        surfaceView.post {
            surfaceView.requestFocus()
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                window.insetsController?.show(WindowInsets.Type.ime())
            }
            val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
            imm?.showSoftInput(surfaceView, InputMethodManager.SHOW_IMPLICIT)
        }
    }

    private fun hideSoftKeyboard() {
        imeVisibleFallback = false
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.insetsController?.hide(WindowInsets.Type.ime())
        }
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
        imm?.hideSoftInputFromWindow(surfaceView.windowToken, 0)
        applyImmersiveFullscreen()
    }

    private fun loadPrefs() {
        val c = getSharedPreferences(COLLECTION_PREFS, Context.MODE_PRIVATE)
        val prefs = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        aspectFill = prefs.getBoolean(KEY_ASPECT_FILL, c.getBoolean("default.aspect_fill", true))
        hideCursor = prefs.getBoolean(KEY_HIDE_CURSOR, c.getBoolean("default.hide_cursor", true))
        dragLift = prefs.getBoolean(KEY_DRAG_LIFT, c.getBoolean("default.drag_lift", true))
        muted = prefs.getBoolean(KEY_MUTED, c.getBoolean("default.muted", false))
        keepScreenAwake = c.getBoolean("keep_screen_awake", true)
        confirmExit = c.getBoolean("confirm_exit", true)
        cheatsEnabled = prefs.getBoolean(KEY_CHEATS_ENABLED, c.getBoolean("default.cheats_enabled", false))
        freezePatience = prefs.getBoolean(KEY_FREEZE_PATIENCE, false)
        turboFlo = prefs.getBoolean(KEY_TURBO_FLO, false)
        instantCook = prefs.getBoolean(KEY_INSTANT_COOK, false)
        instantRefills = prefs.getBoolean(KEY_INSTANT_REFILLS, false)
        doubleScore = prefs.getBoolean(KEY_DOUBLE_SCORE, false)
        unlockAll = prefs.getBoolean(KEY_UNLOCK_ALL, false)
    }

    private fun savePrefs() {
        getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
            .putBoolean(KEY_ASPECT_FILL, aspectFill)
            .putBoolean(KEY_HIDE_CURSOR, hideCursor)
            .putBoolean(KEY_DRAG_LIFT, dragLift)
            .putBoolean(KEY_MUTED, muted)
            .putBoolean(KEY_FREEZE_PATIENCE, freezePatience)
            .putBoolean(KEY_TURBO_FLO, turboFlo)
            .putBoolean(KEY_INSTANT_COOK, instantCook)
            .putBoolean(KEY_INSTANT_REFILLS, instantRefills)
            .putBoolean(KEY_DOUBLE_SCORE, doubleScore)
            .putBoolean(KEY_UNLOCK_ALL, unlockAll)
            .apply()
    }

    private fun applyImmersiveFullscreen() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
            window.insetsController?.let { c ->
                c.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
                c.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = (
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                    View.SYSTEM_UI_FLAG_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                    View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                )
        }
    }
}
