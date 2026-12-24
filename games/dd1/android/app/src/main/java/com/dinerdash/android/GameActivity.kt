package com.dinerdash.android

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.graphics.Typeface
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.FrameLayout
import android.widget.TextView
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import java.io.File
import kotlin.math.roundToInt

class GameActivity : Activity(), SurfaceHolder.Callback {

    companion object {
        private var nativeLoaded = false
        private var nativeLoadError: String? = null

        init {
            try {
                System.loadLibrary("dinerdash")
                nativeLoaded = true
            } catch (t: Throwable) {
                nativeLoadError = t.toString()
            }
        }

        private const val PREFS_NAME = "dinerdash_android_prefs"
        private const val KEY_ASPECT_FILL = "aspect_fill"
        private const val KEY_HIDE_CURSOR = "hide_cursor"
        private const val KEY_DRAG_LIFT = "drag_lift"
        private const val KEY_CHEAT_MODE = "cheat_mode"
        private const val KEY_FREEZE_PATIENCE = "freeze_patience"
        private const val KEY_TURBO_FLO = "turbo_flo"

        private const val GAME_W = 800
        private const val GAME_H = 600
        private const val DRAG_LIFT_STAGE_PX = 28
        private const val BTN_LEFT = 0
        private const val KEY_BACKSPACE = 51
        private const val KEY_RETURN = 36

        private const val UI_IN_PLAY = 1 shl 0
        private const val UI_TEXT_INPUT = 1 shl 2
        private const val UI_DRAGGING_PARTY = 1 shl 3
        private const val UI_QUIT_REQUESTED = 1 shl 5
        private const val UI_IN_MENU = 1 shl 6
    }

    private external fun nativeStartGame(
        assetManager: android.content.res.AssetManager,
        saveDir: String,
        surfW: Int,
        surfH: Int,
        aspectFill: Boolean
    )
    private external fun nativeSurfaceCreated(surface: Surface, width: Int, height: Int)
    private external fun nativeSurfaceChanged(width: Int, height: Int)
    private external fun nativeSurfaceDestroyed()
    private external fun nativeSetPaused(paused: Boolean)
    private external fun nativeSetAspectFill(fill: Boolean)
    private external fun nativeMapTouch(sx: Float, sy: Float): Int
    private external fun nativeGetViewportRect(out4: IntArray)
    private external fun nativeSendMouseMove(gx: Int, gy: Int)
    private external fun nativeSendMouseButton(btn: Int, down: Boolean, gx: Int, gy: Int)
    private external fun nativeSendKey(keyCode: Int, down: Boolean, ch: Int)
    private external fun nativeSetHideCursor(hide: Boolean)
    private external fun nativeCancelFloQueue()
    private external fun nativeTriggerPause()
    private external fun nativeSetCheatMode(enabled: Boolean)
    private external fun nativeCheatWinLevel()
    private external fun nativeCheatUnlockAll()
    private external fun nativeSetFreezePatience(enabled: Boolean)
    private external fun nativeSetTurboFlo(enabled: Boolean)
    private external fun nativeFrameCount(): Long
    private external fun nativeGetUiStateMask(): Int

    private lateinit var rootFrame: FrameLayout
    private lateinit var surfaceView: GameSurfaceView
    private lateinit var menuCreditBadge: TextView
    private lateinit var floatingMenu: FloatingMenuOverlay
    private lateinit var saveDir: File
    private val uiHandler = Handler(Looper.getMainLooper())

    private var gameStarted = false
    private var textInputActive = false
    private var imeVisibleFallback = false
    private var draggingParty = false
    private var mainMenuVisible = false
    private var activePointerId = MotionEvent.INVALID_POINTER_ID
    private var backInvokedCallback: OnBackInvokedCallback? = null
    private var exitDialog: AlertDialog? = null
    private val vpBuf = IntArray(4)
    private var lastBadgeVp = IntArray(4)

    // Persisted preferences
    private var aspectFill = true
    private var hideCursor = true
    private var dragLift = true
    private var cheatMode = false
    private var freezePatience = false
    private var turboFlo = false

    private val pollRunnable = object : Runnable {
        override fun run() {
            if (nativeLoaded && gameStarted) {
                val mask = nativeGetUiStateMask()
                if ((mask and UI_QUIT_REQUESTED) != 0) {
                    finish()
                    return
                }
                val wantIme = (mask and UI_TEXT_INPUT) != 0
                if (wantIme != textInputActive) {
                    textInputActive = wantIme
                    if (wantIme) showSoftKeyboard() else hideSoftKeyboard()
                }
                draggingParty = (mask and UI_DRAGGING_PARTY) != 0
                val nowMenu = (mask and UI_IN_MENU) != 0
                if (nowMenu) {
                    updateMenuCreditLayout()
                }
                if (nowMenu != mainMenuVisible) {
                    mainMenuVisible = nowMenu
                    updateMenuCreditVisibility(nowMenu)
                }
                floatingMenu.updateState(
                    FloatingMenuOverlay.State(
                        inPlay = (mask and UI_IN_PLAY) != 0,
                        cheatMode = cheatMode,
                        freezePatience = freezePatience,
                        turboFlo = turboFlo,
                        aspectFill = aspectFill,
                        hideCursor = hideCursor,
                        dragLift = dragLift
                    )
                )
            }
            uiHandler.postDelayed(this, 100L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        saveDir = File(filesDir, "dinerdash_save").apply { mkdirs() }
        loadPrefs()

        rootFrame = FrameLayout(this)
        surfaceView = GameSurfaceView(
            this,
            onCommitText = { text ->
                for (ch in text) {
                    if (ch == '\n' || ch == '\r') {
                        sendTapKey(KEY_RETURN, 13)
                    } else if (ch.code in 32..126) {
                        sendTapKey(0, ch.code)
                    }
                }
            },
            onBackspace = { sendTapKey(KEY_BACKSPACE, 8) },
            onEnter = {
                sendTapKey(KEY_RETURN, 13)
                hideSoftKeyboard()
            }
        )
        surfaceView.holder.addCallback(this)
        surfaceView.setOnTouchListener { _, event -> handleTouch(event) }

        menuCreditBadge = createMenuCreditBadge()

        floatingMenu = FloatingMenuOverlay(
            this,
            object : FloatingMenuOverlay.Callbacks {
                override fun onToggleCheatMode(enabled: Boolean) {
                    cheatMode = enabled
                    savePrefs()
                    if (nativeLoaded && gameStarted) nativeSetCheatMode(enabled)
                }
                override fun onWinLevel() {
                    if (nativeLoaded && gameStarted) nativeCheatWinLevel()
                }
                override fun onUnlockAllLevels() {
                    if (nativeLoaded && gameStarted) nativeCheatUnlockAll()
                }
                override fun onToggleFreezePatience(enabled: Boolean) {
                    freezePatience = enabled
                    savePrefs()
                    if (nativeLoaded && gameStarted) nativeSetFreezePatience(enabled)
                }
                override fun onToggleTurboFlo(enabled: Boolean) {
                    turboFlo = enabled
                    savePrefs()
                    if (nativeLoaded && gameStarted) nativeSetTurboFlo(enabled)
                }
                override fun onToggleAspectFill(fill: Boolean) {
                    aspectFill = fill
                    savePrefs()
                    if (nativeLoaded && gameStarted) {
                        nativeSetAspectFill(fill)
                        updateMenuCreditLayout(force = true)
                    }
                }
                override fun onToggleHideCursor(hide: Boolean) {
                    hideCursor = hide
                    savePrefs()
                    if (nativeLoaded && gameStarted) nativeSetHideCursor(hide)
                }
                override fun onToggleDragLift(enabled: Boolean) {
                    dragLift = enabled
                    savePrefs()
                }
                override fun onMenuDismissed() {
                    applyImmersiveFullscreen()
                }
            }
        )

        val match = FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT
        )
        rootFrame.addView(surfaceView, match)

        val badgeLp = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.TOP or Gravity.END
        )
        rootFrame.addView(menuCreditBadge, badgeLp)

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
                .setTitle("Diner Dash Launch Error")
                .setMessage("Failed to load native library: $nativeLoadError")
                .setPositiveButton("Exit") { _, _ -> finish() }
                .show()
        }
    }

    private fun createMenuCreditBadge(): TextView {
        val density = resources.displayMetrics.density
        @Suppress("DEPRECATION")
        val rawVer = runCatching {
            packageManager.getPackageInfo(packageName, 0).versionName
        }.getOrNull().orEmpty().ifBlank { "1.0" }
        val verLabel = if (rawVer.startsWith("v", ignoreCase = true)) rawVer else "v$rawVer"

        // Borderless, smaller dark-ink text matching PlayFirst's native top-right copyright
        // line (blend=70 black text in the menu sky) so it feels embedded into the menu art.
        return TextView(this).apply {
            text = "$verLabel \u2022 xnote12"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.5f)
            typeface = Typeface.create(Typeface.SANS_SERIF, Typeface.NORMAL)
            letterSpacing = 0.02f
            setTextColor(0xB8182028.toInt())
            setShadowLayer(1.5f * density, 0f, 0.5f * density, 0x66FFFFFF)
            background = null
            setPadding(0, 0, 0, 0)
            includeFontPadding = false
            isClickable = false
            isFocusable = false
            isLongClickable = false
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            alpha = 0f
            visibility = View.GONE
        }
    }

    private fun updateMenuCreditLayout(force: Boolean = false) {
        if (!nativeLoaded || !gameStarted) return
        val surfW = surfaceView.width
        val surfH = surfaceView.height
        if (surfW <= 1 || surfH <= 1) return

        nativeGetViewportRect(vpBuf)
        val vx = vpBuf[0]
        val vy = vpBuf[1]
        val vw = vpBuf[2].coerceAtLeast(1)
        val vh = vpBuf[3].coerceAtLeast(1)
        if (!force &&
            vx == lastBadgeVp[0] && vy == lastBadgeVp[1] &&
            vw == lastBadgeVp[2] && vh == lastBadgeVp[3]
        ) {
            return
        }
        lastBadgeVp[0] = vx
        lastBadgeVp[1] = vy
        lastBadgeVp[2] = vw
        lastBadgeVp[3] = vh

        // Anchor strictly inside the rendered 800x600 menu image frame:
        // right-aligned with legaltext_short_version (x=796) and directly below it (y=20)
        // over open pale blue sky in both 4:3 and FILL aspect modes.
        val rightEdgePx = vx + (vw * (795f / GAME_W)).roundToInt()
        val topPx = vy + (vh * (20f / GAME_H)).roundToInt()
        val marginEndPx = (surfW - rightEdgePx).coerceAtLeast(0)

        val density = resources.displayMetrics.density
        val textPx = (vh * (10.5f / GAME_H)).coerceIn(7.5f * density, 13.5f * density)
        menuCreditBadge.setTextSize(TypedValue.COMPLEX_UNIT_PX, textPx)

        (menuCreditBadge.layoutParams as? FrameLayout.LayoutParams)?.let { lp ->
            lp.topMargin = topPx
            lp.marginEnd = marginEndPx
            menuCreditBadge.layoutParams = lp
        }
    }

    private fun updateMenuCreditVisibility(show: Boolean) {
        menuCreditBadge.animate().cancel()
        if (show) {
            updateMenuCreditLayout(force = true)
            menuCreditBadge.visibility = View.VISIBLE
            menuCreditBadge.animate().alpha(1f).setDuration(180L).start()
        } else {
            menuCreditBadge.animate()
                .alpha(0f)
                .setDuration(140L)
                .withEndAction {
                    if (!mainMenuVisible) menuCreditBadge.visibility = View.GONE
                }
                .start()
        }
    }

    private fun loadPrefs() {
        val p = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        aspectFill = p.getBoolean(KEY_ASPECT_FILL, true)
        hideCursor = p.getBoolean(KEY_HIDE_CURSOR, true)
        dragLift = p.getBoolean(KEY_DRAG_LIFT, true)
        cheatMode = p.getBoolean(KEY_CHEAT_MODE, false)
        freezePatience = p.getBoolean(KEY_FREEZE_PATIENCE, false)
        turboFlo = p.getBoolean(KEY_TURBO_FLO, false)
    }

    private fun savePrefs() {
        getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
            .putBoolean(KEY_ASPECT_FILL, aspectFill)
            .putBoolean(KEY_HIDE_CURSOR, hideCursor)
            .putBoolean(KEY_DRAG_LIFT, dragLift)
            .putBoolean(KEY_CHEAT_MODE, cheatMode)
            .putBoolean(KEY_FREEZE_PATIENCE, freezePatience)
            .putBoolean(KEY_TURBO_FLO, turboFlo)
            .apply()
    }

    private fun pushSettingsToNative() {
        if (!nativeLoaded || !gameStarted) return
        nativeSetAspectFill(aspectFill)
        nativeSetHideCursor(hideCursor)
        nativeSetCheatMode(cheatMode)
        nativeSetFreezePatience(freezePatience)
        nativeSetTurboFlo(turboFlo)
    }

    private var sessionStart = 0L

    override fun onResume() {
        loadPrefs()
        sessionStart = android.os.SystemClock.elapsedRealtime()
        super.onResume()
        applyImmersiveFullscreen()
        if (nativeLoaded && gameStarted) {
            pushSettingsToNative()
            nativeSetPaused(false)
        }
        uiHandler.post(pollRunnable)
    }

    override fun onPause() {
        uiHandler.removeCallbacks(pollRunnable)
        if (isImeCurrentlyVisible()) {
            hideSoftKeyboard()
        }
        if (nativeLoaded && gameStarted) nativeSetPaused(true)
        val elapsed = android.os.SystemClock.elapsedRealtime() - sessionStart
        val stats = getSharedPreferences("collection", Context.MODE_PRIVATE)
        stats.edit().putLong("dd1.played", stats.getLong("dd1.played", 0L) + elapsed).apply()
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
        super.onDestroy()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applyImmersiveFullscreen()
    }

    @Suppress("DEPRECATION")
    private fun applyImmersiveFullscreen() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
            window.insetsController?.let { ctrl ->
                ctrl.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
                ctrl.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            window.decorView.systemUiVisibility = (
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    or View.SYSTEM_UI_FLAG_FULLSCREEN
                    or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    or View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                )
        }
    }

    private fun mapToGame(x: Float, y: Float, applyLift: Boolean): Pair<Int, Int> {
        val packed = nativeMapTouch(x, y)
        val gx = ((packed ushr 16) and 0xFFFF).coerceIn(0, GAME_W - 1)
        var gy = (packed and 0xFFFF).coerceIn(0, GAME_H - 1)
        if (applyLift && dragLift && draggingParty) {
            gy = (gy - DRAG_LIFT_STAGE_PX).coerceIn(0, GAME_H - 1)
        }
        return gx to gy
    }

    private fun handleTouch(ev: MotionEvent): Boolean {
        if (!nativeLoaded || !gameStarted) return false
        if (floatingMenu.isExpanded) return true
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                activePointerId = ev.getPointerId(0)
                val (gx, gy) = mapToGame(ev.x, ev.y, applyLift = false)
                nativeSendMouseButton(BTN_LEFT, true, gx, gy)
            }
            MotionEvent.ACTION_MOVE -> {
                val idx = ev.findPointerIndex(activePointerId)
                if (idx >= 0) {
                    val (gx, gy) = mapToGame(ev.getX(idx), ev.getY(idx), applyLift = true)
                    nativeSendMouseMove(gx, gy)
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                val idx = ev.findPointerIndex(activePointerId).let { if (it >= 0) it else 0 }
                val (gx, gy) = mapToGame(ev.getX(idx), ev.getY(idx), applyLift = true)
                nativeSendMouseButton(BTN_LEFT, false, gx, gy)
                activePointerId = MotionEvent.INVALID_POINTER_ID
            }
        }
        return true
    }

    private fun sendTapKey(keyCode: Int, ch: Int) {
        if (!nativeLoaded || !gameStarted) return
        nativeSendKey(keyCode, true, ch)
        nativeSendKey(keyCode, false, ch)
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
            val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager
            imm.showSoftInput(surfaceView, InputMethodManager.SHOW_IMPLICIT)
        }
    }

    private fun hideSoftKeyboard() {
        imeVisibleFallback = false
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.insetsController?.hide(WindowInsets.Type.ime())
        }
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager
        imm.hideSoftInputFromWindow(surfaceView.windowToken, 0)
        applyImmersiveFullscreen()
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
        if (exitDialog?.isShowing == true) {
            exitDialog?.dismiss()
            return
        }
        exitDialog = AlertDialog.Builder(this)
            .setTitle("Exit Diner Dash?")
            .setPositiveButton("Exit") { _, _ -> finish() }
            .setNegativeButton("Resume", null)
            .setOnDismissListener {
                exitDialog = null
                applyImmersiveFullscreen()
            }
            .show()
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        if (nativeLoaded && gameStarted) {
            if (keyCode == KeyEvent.KEYCODE_DEL) {
                sendTapKey(KEY_BACKSPACE, 8)
                return true
            }
            if (keyCode == KeyEvent.KEYCODE_ENTER) {
                sendTapKey(KEY_RETURN, 13)
                return true
            }
            val u = event.unicodeChar
            if (u in 32..126) {
                sendTapKey(0, u)
                return true
            }
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        if (!nativeLoaded) return
        val w = surfaceView.width.coerceAtLeast(1)
        val h = surfaceView.height.coerceAtLeast(1)
        nativeSurfaceCreated(holder.surface, w, h)
        if (!gameStarted) {
            gameStarted = true
            nativeStartGame(assets, saveDir.absolutePath, w, h, aspectFill)
            nativeSetPaused(false)
            pushSettingsToNative()
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (!nativeLoaded) return
        nativeSurfaceChanged(width.coerceAtLeast(1), height.coerceAtLeast(1))
        updateMenuCreditLayout(force = true)
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        if (!nativeLoaded) return
        nativeSurfaceDestroyed()
    }
}
