package com.dinerdash.collection

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.res.AssetManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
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
import com.dinerdash.android.FloatingMenuOverlay
import com.dinerdash.android.GameSurfaceView
import java.io.File
import kotlin.math.hypot

class DD2Activity : Activity(), SurfaceHolder.Callback {

    companion object {
        private var nativeLoaded = false
        private var nativeLoadError: String? = null

        init {
            try {
                System.loadLibrary("dinerdash2")
                nativeLoaded = true
            } catch (t: Throwable) {
                nativeLoadError = t.toString()
            }
        }

        const val PREFS_NAME = "dd2_android_prefs"
        const val KEY_ASPECT_FILL = "aspect_fill"
        private const val KEY_HIDE_CURSOR = "hide_cursor"
        private const val KEY_DRAG_LIFT = "drag_lift"

        private const val GAME_W = 800
        private const val GAME_H = 600
        private const val DRAG_LIFT_STAGE_PX = 28
        private const val DRAG_SLOP_PX = 18f
        private const val BTN_LEFT = 0

        // Win32 virtual key codes expected by PFLib
        private const val VK_BACK = 0x08
        private const val VK_RETURN = 0x0D
        private const val VK_ESCAPE = 0x1B
    }

    private external fun nativeStartGame(
        assetManager: AssetManager,
        saveDir: String,
        surfW: Int,
        surfH: Int,
        aspectFill: Boolean,
        hideCursor: Boolean
    )
    private external fun nativeSurfaceCreated(surface: Surface, width: Int, height: Int)
    private external fun nativeSurfaceChanged(width: Int, height: Int)
    private external fun nativeSurfaceDestroyed()
    private external fun nativeSetPaused(paused: Boolean)
    private external fun nativeSetAspectFill(fill: Boolean)
    private external fun nativeSetHideCursor(hide: Boolean)
    private external fun nativeMapTouch(sx: Float, sy: Float): Int
    private external fun nativeSendMouseMove(gx: Int, gy: Int)
    private external fun nativeSendMouseButton(btn: Int, down: Boolean, gx: Int, gy: Int)
    private external fun nativeSendKey(vk: Int, down: Boolean, ch: Int)
    private external fun nativeRequestQuit()
    private external fun nativePollQuitRequested(): Boolean
    private external fun nativeFrameCount(): Long

    private lateinit var rootFrame: FrameLayout
    private lateinit var surfaceView: GameSurfaceView
    private lateinit var floatingMenu: FloatingMenuOverlay
    private lateinit var saveDir: File
    private val uiHandler = Handler(Looper.getMainLooper())

    private var gameStarted = false
    private var sessionStartMs = 0L
    private var imeVisible = false
    private var activePointerId = MotionEvent.INVALID_POINTER_ID
    private var downStageX = 0f
    private var downStageY = 0f
    private var isDragging = false

    private var aspectFill = true
    private var hideCursor = true
    private var dragLift = true

    private val pollRunnable = object : Runnable {
        override fun run() {
            if (nativeLoaded && gameStarted) {
                if (nativePollQuitRequested()) {
                    finish()
                    return
                }
                floatingMenu.updateState(
                    FloatingMenuOverlay.State(
                        aspectFill = aspectFill,
                        hideCursor = hideCursor,
                        dragLift = dragLift
                    )
                )
            }
            uiHandler.postDelayed(this, 150L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        saveDir = File(filesDir, "dd2_save").apply { mkdirs() }
        loadPrefs()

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
                    if (nativeLoaded && gameStarted) nativeSetAspectFill(fill)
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
                override fun onToggleKeyboard() {
                    if (imeVisible) hideSoftKeyboard() else showSoftKeyboard()
                }
                override fun onMenuDismissed() {
                    applyImmersiveFullscreen()
                }
            },
            FloatingMenuOverlay.Capabilities.DD2
        )

        val match = FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT
        )
        rootFrame.addView(surfaceView, match)
        rootFrame.addView(floatingMenu, match)
        setContentView(rootFrame)
        applyImmersiveFullscreen()

        if (!nativeLoaded) {
            AlertDialog.Builder(this)
                .setTitle("Diner Dash 2 Launch Error")
                .setMessage("Failed to load native library: $nativeLoadError")
                .setPositiveButton("Close") { _, _ -> finish() }
                .setCancelable(false)
                .show()
        }
    }

    override fun onResume() {
        super.onResume()
        sessionStartMs = System.currentTimeMillis()
        applyImmersiveFullscreen()
        if (nativeLoaded && gameStarted) {
            nativeSetPaused(false)
        }
        uiHandler.removeCallbacks(pollRunnable)
        uiHandler.post(pollRunnable)
    }

    override fun onPause() {
        super.onPause()
        uiHandler.removeCallbacks(pollRunnable)
        if (sessionStartMs > 0L) {
            val elapsed = (System.currentTimeMillis() - sessionStartMs).coerceAtLeast(0L)
            sessionStartMs = 0L
            val stats = getSharedPreferences("collection", Context.MODE_PRIVATE)
            stats.edit().putLong("dd2.played", stats.getLong("dd2.played", 0L) + elapsed).apply()
        }
        if (nativeLoaded && gameStarted) {
            nativeSetPaused(true)
        }
    }

    override fun onDestroy() {
        uiHandler.removeCallbacks(pollRunnable)
        if (nativeLoaded && gameStarted) {
            nativeRequestQuit()
            gameStarted = false
        }
        super.onDestroy()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applyImmersiveFullscreen()
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            if (floatingMenu.isExpanded) {
                floatingMenu.close()
                return true
            }
            if (imeVisible) {
                hideSoftKeyboard()
                return true
            }
            if (nativeLoaded && gameStarted) {
                sendTapKey(VK_ESCAPE, 27)
                return true
            }
        }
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
        nativeSurfaceCreated(holder.surface, w, h)
        if (!gameStarted) {
            gameStarted = true
            nativeStartGame(assets, saveDir.absolutePath, w, h, aspectFill, hideCursor)
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (!nativeLoaded) return
        nativeSurfaceChanged(width.coerceAtLeast(1), height.coerceAtLeast(1))
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        if (!nativeLoaded) return
        nativeSurfaceDestroyed()
    }

    private fun handleTouch(event: MotionEvent): Boolean {
        if (!nativeLoaded || !gameStarted) return false
        floatingMenu.notifyUserActivity()

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                activePointerId = event.getPointerId(0)
                val packed = nativeMapTouch(event.x, event.y)
                if (packed < 0) {
                    activePointerId = MotionEvent.INVALID_POINTER_ID
                    return true
                }
                val gx = (packed ushr 16) and 0xFFFF
                val gy = packed and 0xFFFF
                downStageX = gx.toFloat()
                downStageY = gy.toFloat()
                isDragging = false
                nativeSendMouseMove(gx, gy)
                nativeSendMouseButton(BTN_LEFT, true, gx, gy)
            }
            MotionEvent.ACTION_MOVE -> {
                val idx = event.findPointerIndex(activePointerId)
                if (idx < 0) return true
                val packed = nativeMapTouch(event.getX(idx), event.getY(idx))
                if (packed < 0) return true
                val rawX = (packed ushr 16) and 0xFFFF
                val rawY = packed and 0xFFFF
                if (!isDragging && hypot(rawX - downStageX, rawY - downStageY) >= DRAG_SLOP_PX) {
                    isDragging = true
                }
                val gy = if (isDragging && dragLift) (rawY - DRAG_LIFT_STAGE_PX).coerceAtLeast(0) else rawY
                nativeSendMouseMove(rawX, gy)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                val idx = event.findPointerIndex(activePointerId)
                if (idx >= 0) {
                    val packed = nativeMapTouch(event.getX(idx), event.getY(idx))
                    if (packed >= 0) {
                        val rawX = (packed ushr 16) and 0xFFFF
                        val rawY = packed and 0xFFFF
                        val gy = if (isDragging && dragLift) (rawY - DRAG_LIFT_STAGE_PX).coerceAtLeast(0) else rawY
                        nativeSendMouseMove(rawX, gy)
                        nativeSendMouseButton(BTN_LEFT, false, rawX, gy)
                    } else {
                        nativeSendMouseButton(BTN_LEFT, false, downStageX.toInt(), downStageY.toInt())
                    }
                }
                activePointerId = MotionEvent.INVALID_POINTER_ID
                isDragging = false
            }
        }
        return true
    }

    private fun sendTapKey(vk: Int, ch: Int) {
        if (!nativeLoaded || !gameStarted) return
        nativeSendKey(vk, true, ch)
        nativeSendKey(vk, false, ch)
    }

    private fun showSoftKeyboard() {
        imeVisible = true
        surfaceView.requestFocus()
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
        imm?.showSoftInput(surfaceView, InputMethodManager.SHOW_IMPLICIT)
    }

    private fun hideSoftKeyboard() {
        imeVisible = false
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
        imm?.hideSoftInputFromWindow(surfaceView.windowToken, 0)
        applyImmersiveFullscreen()
    }

    private fun loadPrefs() {
        val prefs = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        aspectFill = prefs.getBoolean(KEY_ASPECT_FILL, true)
        hideCursor = prefs.getBoolean(KEY_HIDE_CURSOR, true)
        dragLift = prefs.getBoolean(KEY_DRAG_LIFT, true)
    }

    private fun savePrefs() {
        getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
            .putBoolean(KEY_ASPECT_FILL, aspectFill)
            .putBoolean(KEY_HIDE_CURSOR, hideCursor)
            .putBoolean(KEY_DRAG_LIFT, dragLift)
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
