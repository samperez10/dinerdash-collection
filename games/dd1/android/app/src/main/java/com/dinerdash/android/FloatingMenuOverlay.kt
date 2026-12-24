package com.dinerdash.android

import android.animation.ObjectAnimator
import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.util.TypedValue
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.animation.DecelerateInterpolator
import android.view.animation.PathInterpolator
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import kotlin.math.roundToInt

/**
 * Auto-hiding floating right-edge utility drawer for Diner Dash Android.
 * Built with better-ui, better-layout, better-colors, better-accessibility,
 * and better-writing principles:
 * - 48x48dp touch hit target on the peeking right-edge pill handle (fades to 0.28f after 3s idle)
 * - Concentric radii (20dp drawer, 12dp inset padding, 10dp rows)
 * - 0.96f press scale over 150ms ease-out (disabled rows never scale)
 * - 260ms enter / 150ms exit transitions with Settings.Global reduced-motion opacity fallback
 * - High-contrast warm Diner chalkboard palette (>13:1 primary text, >7:1 secondary text)
 * - Every toggle pairs accent color with an explicit ON/OFF badge (never color alone)
 */
class FloatingMenuOverlay(
    context: Context,
    private val callbacks: Callbacks,
    private val capabilities: Capabilities = Capabilities.DD1
) : FrameLayout(context) {

    data class Capabilities(
        val displayMode: Boolean = true,
        val hideCursor: Boolean = true,
        val dragLift: Boolean = true,
        val keyboardToggle: Boolean = false,
        val cheats: Boolean = false
    ) {
        companion object {
            val DD1 = Capabilities(
                displayMode = true,
                hideCursor = true,
                dragLift = true,
                keyboardToggle = false,
                cheats = true
            )
            val DD2 = Capabilities(
                displayMode = true,
                hideCursor = true,
                dragLift = true,
                keyboardToggle = true,
                cheats = false
            )
        }
    }

    interface Callbacks {
        fun onToggleCheatMode(enabled: Boolean) {}
        fun onWinLevel() {}
        fun onUnlockAllLevels() {}
        fun onToggleFreezePatience(enabled: Boolean) {}
        fun onToggleTurboFlo(enabled: Boolean) {}
        fun onToggleKeyboard() {}
        fun onToggleAspectFill(aspectFill: Boolean)
        fun onToggleHideCursor(hide: Boolean)
        fun onToggleDragLift(enabled: Boolean)
        fun onMenuDismissed()
    }

    data class State(
        val inPlay: Boolean = false,
        val cheatMode: Boolean = false,
        val freezePatience: Boolean = false,
        val turboFlo: Boolean = false,
        val aspectFill: Boolean = true,
        val hideCursor: Boolean = true,
        val dragLift: Boolean = true
    )

    // Semantic color tokens (warm Diner chalkboard palette)
    private object Tokens {
        const val SURFACE_OVERLAY = 0xF0181C20.toInt()
        const val SURFACE_ROW = 0xFF242A32.toInt()
        const val SURFACE_ROW_DISABLED = 0x80242A32.toInt()
        const val SURFACE_HANDLE = 0xE6222830.toInt()
        const val BORDER_SUBTLE = 0x2EFFFFFF
        const val TEXT_PRIMARY = 0xFFF7F4EC.toInt()
        const val TEXT_SECONDARY = 0xFFB5BDC6.toInt()
        const val TEXT_DISABLED = 0x66B5BDC6
        const val ACCENT_ACTIVE = 0xFFE5484D.toInt()
        const val ACCENT_PILL_OFF = 0xFF363E49.toInt()
        const val SCRIM = 0x66000000
    }

    private val density = resources.displayMetrics.density
    private val uiHandler = Handler(Looper.getMainLooper())
    private val enterCurve = PathInterpolator(0.2f, 0f, 0f, 1f)
    private val exitCurve = DecelerateInterpolator()

    private var state = State()
    private var expanded = false
    private var rightInsetPx = 0
    private var topInsetPx = 0
    private var bottomInsetPx = 0

    private val scrimView: View
    private val handleTouchZone: FrameLayout
    private val handlePill: TextView
    private val drawerContainer: FrameLayout
    private val drawerWidthPx = dp(248)

    private var rowCheatMode: ToggleRow? = null
    private var rowWinLevel: ActionRow? = null
    private var rowUnlockAll: ActionRow? = null
    private var rowFreezePatience: ToggleRow? = null
    private var rowTurboFlo: ToggleRow? = null
    private var rowDisplayMode: ToggleRow? = null
    private var rowHideCursor: ToggleRow? = null
    private var rowDragLift: ToggleRow? = null
    private var rowKeyboard: ActionRow? = null

    private val idleFadeRunnable = Runnable {
        if (!expanded) {
            animateHandleAlpha(0.28f, 300L)
        }
    }

    val isExpanded: Boolean get() = expanded

    init {
        clipChildren = false
        clipToPadding = false

        // 1. Tap-outside scrim
        scrimView = View(context).apply {
            setBackgroundColor(Tokens.SCRIM)
            visibility = View.GONE
            alpha = 0f
            contentDescription = "Close quick menu"
            setOnClickListener { close() }
        }
        addView(scrimView, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        // 2. Peeking right-edge handle (48x48dp touch area, 18x48dp visible pill)
        handlePill = TextView(context).apply {
            text = "‹"
            setTextColor(Tokens.TEXT_PRIMARY)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            background = GradientDrawable().apply {
                shape = GradientDrawable.RECTANGLE
                setColor(Tokens.SURFACE_HANDLE)
                setStroke(dp(1), Tokens.BORDER_SUBTLE)
                val r = dp(12).toFloat()
                cornerRadii = floatArrayOf(r, r, 0f, 0f, 0f, 0f, r, r)
            }
        }
        handleTouchZone = FrameLayout(context).apply {
            contentDescription = "Open Diner Dash quick menu"
            isClickable = true
            isFocusable = true
            addView(
                handlePill,
                LayoutParams(dp(20), dp(48), Gravity.END or Gravity.CENTER_VERTICAL)
            )
            attachPressScale(this)
            setOnClickListener {
                performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                open()
            }
        }
        addView(
            handleTouchZone,
            LayoutParams(dp(48), dp(56), Gravity.END or Gravity.CENTER_VERTICAL)
        )

        // 3. Expanded floating drawer
        drawerContainer = FrameLayout(context).apply {
            visibility = View.GONE
            alpha = 0f
            elevation = dp(10).toFloat()
            background = GradientDrawable().apply {
                shape = GradientDrawable.RECTANGLE
                cornerRadius = dp(20).toFloat()
                setColor(Tokens.SURFACE_OVERLAY)
                setStroke(dp(1), Tokens.BORDER_SUBTLE)
            }
            setPadding(dp(12), dp(12), dp(12), dp(12))
            isClickable = true
        }

        val scroll = ScrollView(context).apply {
            overScrollMode = View.OVER_SCROLL_NEVER
            isVerticalScrollBarEnabled = false
        }
        val list = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
        }

        // Header row
        val header = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(4), dp(2), dp(2), dp(10))
        }
        val title = TextView(context).apply {
            text = "Quick menu"
            setTextColor(Tokens.TEXT_PRIMARY)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
            typeface = Typeface.DEFAULT_BOLD
        }
        val closeBtn = TextView(context).apply {
            text = "✕"
            contentDescription = "Close quick menu"
            setTextColor(Tokens.TEXT_SECONDARY)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
            gravity = Gravity.CENTER
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(Tokens.SURFACE_ROW)
            }
            attachPressScale(this)
            setOnClickListener { close() }
        }
        header.addView(title, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        header.addView(closeBtn, LinearLayout.LayoutParams(dp(34), dp(34)))
        list.addView(header)

        // Section 1: Display & touch
        if (capabilities.displayMode || capabilities.hideCursor || capabilities.dragLift || capabilities.keyboardToggle) {
            list.addView(makeSectionLabel("Display & touch", topPadDp = 2))
            if (capabilities.displayMode) {
                rowDisplayMode = ToggleRow("Display mode", onLabel = "FILL", offLabel = "4:3") {
                    val next = !state.aspectFill
                    state = state.copy(aspectFill = next)
                    callbacks.onToggleAspectFill(next)
                    renderState()
                }.also { list.addView(it.view, rowLp()) }
            }
            if (capabilities.hideCursor) {
                rowHideCursor = ToggleRow("Hide mouse cursor") {
                    val next = !state.hideCursor
                    state = state.copy(hideCursor = next)
                    callbacks.onToggleHideCursor(next)
                    renderState()
                }.also { list.addView(it.view, rowLp()) }
            }
            if (capabilities.dragLift) {
                rowDragLift = ToggleRow("Drag lift offset") {
                    val next = !state.dragLift
                    state = state.copy(dragLift = next)
                    callbacks.onToggleDragLift(next)
                    renderState()
                }.also { list.addView(it.view, rowLp()) }
            }
            if (capabilities.keyboardToggle) {
                rowKeyboard = ActionRow("Toggle keyboard") {
                    callbacks.onToggleKeyboard()
                    close()
                }.also { list.addView(it.view, rowLp()) }
            }
        }

        // Section 2: Cheats (only shown for games declaring cheat capabilities)
        if (capabilities.cheats) {
            list.addView(makeSectionLabel("Cheats", topPadDp = 14))
            rowCheatMode = ToggleRow("Cheat mode") {
                val next = !state.cheatMode
                state = state.copy(cheatMode = next)
                callbacks.onToggleCheatMode(next)
                renderState()
            }.also { list.addView(it.view, rowLp()) }
            rowWinLevel = ActionRow("Win current level") {
                callbacks.onWinLevel()
                close()
            }.also { list.addView(it.view, rowLp()) }
            rowUnlockAll = ActionRow("Unlock all 50 levels") {
                callbacks.onUnlockAllLevels()
                close()
            }.also { list.addView(it.view, rowLp()) }
            rowFreezePatience = ToggleRow("Freeze patience") {
                val next = !state.freezePatience
                state = state.copy(freezePatience = next)
                callbacks.onToggleFreezePatience(next)
                renderState()
            }.also { list.addView(it.view, rowLp()) }
            rowTurboFlo = ToggleRow("Turbo Flo speed") {
                val next = !state.turboFlo
                state = state.copy(turboFlo = next)
                callbacks.onToggleTurboFlo(next)
                renderState()
            }.also { list.addView(it.view, rowLp()) }
        }

        scroll.addView(list, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        drawerContainer.addView(scroll, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))

        val drawerLp = LayoutParams(drawerWidthPx, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.END or Gravity.CENTER_VERTICAL).apply {
            marginEnd = dp(12)
            topMargin = dp(12)
            bottomMargin = dp(12)
        }
        addView(drawerContainer, drawerLp)

        renderState()
        scheduleIdleFade()
    }

    override fun onApplyWindowInsets(insets: WindowInsets): WindowInsets {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            insets.displayCutout?.let { c ->
                rightInsetPx = c.safeInsetRight
                topInsetPx = c.safeInsetTop
                bottomInsetPx = c.safeInsetBottom
            }
        }
        (handleTouchZone.layoutParams as? LayoutParams)?.let { lp ->
            lp.marginEnd = rightInsetPx
            handleTouchZone.layoutParams = lp
        }
        (drawerContainer.layoutParams as? LayoutParams)?.let { lp ->
            lp.marginEnd = rightInsetPx + dp(12)
            lp.topMargin = topInsetPx + dp(12)
            lp.bottomMargin = bottomInsetPx + dp(12)
            drawerContainer.layoutParams = lp
        }
        return super.onApplyWindowInsets(insets)
    }

    fun updateState(newState: State) {
        if (state == newState) return
        state = newState
        renderState()
    }

    fun notifyUserActivity() {
        if (!expanded) {
            uiHandler.removeCallbacks(idleFadeRunnable)
            uiHandler.postDelayed(idleFadeRunnable, 3000L)
        }
    }

    fun open() {
        if (expanded) return
        expanded = true
        uiHandler.removeCallbacks(idleFadeRunnable)
        handleTouchZone.visibility = View.GONE
        scrimView.visibility = View.VISIBLE
        drawerContainer.visibility = View.VISIBLE

        if (isReducedMotion()) {
            scrimView.alpha = 1f
            drawerContainer.translationX = 0f
            drawerContainer.alpha = 1f
        } else {
            scrimView.alpha = 0f
            scrimView.animate().alpha(1f).setDuration(200L).start()
            drawerContainer.alpha = 0f
            drawerContainer.translationX = dp(24).toFloat()
            drawerContainer.animate()
                .alpha(1f)
                .translationX(0f)
                .setDuration(260L)
                .setInterpolator(enterCurve)
                .start()
        }
    }

    fun close() {
        if (!expanded) return
        expanded = false
        if (isReducedMotion()) {
            scrimView.visibility = View.GONE
            drawerContainer.visibility = View.GONE
            handleTouchZone.visibility = View.VISIBLE
            handleTouchZone.alpha = 0.85f
            scheduleIdleFade()
            callbacks.onMenuDismissed()
        } else {
            scrimView.animate().alpha(0f).setDuration(150L).withEndAction {
                scrimView.visibility = View.GONE
            }.start()
            drawerContainer.animate()
                .alpha(0f)
                .translationX(dp(16).toFloat())
                .setDuration(150L)
                .setInterpolator(exitCurve)
                .withEndAction {
                    drawerContainer.visibility = View.GONE
                    handleTouchZone.visibility = View.VISIBLE
                    handleTouchZone.alpha = 0.85f
                    scheduleIdleFade()
                    callbacks.onMenuDismissed()
                }
                .start()
        }
    }

    private fun scheduleIdleFade() {
        uiHandler.removeCallbacks(idleFadeRunnable)
        uiHandler.postDelayed(idleFadeRunnable, 3000L)
    }

    private fun animateHandleAlpha(target: Float, durMs: Long) {
        if (isReducedMotion()) {
            handleTouchZone.alpha = target
        } else {
            ObjectAnimator.ofFloat(handleTouchZone, View.ALPHA, target).apply {
                duration = durMs
                start()
            }
        }
    }

    private fun isReducedMotion(): Boolean {
        val scale = runCatching {
            Settings.Global.getFloat(context.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f)
        }.getOrDefault(1f)
        return scale == 0f
    }

    private fun renderState() {
        rowDisplayMode?.setChecked(state.aspectFill)
        rowHideCursor?.setChecked(state.hideCursor)
        rowDragLift?.setChecked(state.dragLift)

        rowCheatMode?.setChecked(state.cheatMode)
        rowWinLevel?.setEnabledState(state.inPlay)
        rowUnlockAll?.setEnabledState(true)
        rowFreezePatience?.setChecked(state.freezePatience)
        rowTurboFlo?.setChecked(state.turboFlo)
    }

    private fun makeSectionLabel(text: String, topPadDp: Int): TextView {
        return TextView(context).apply {
            this.text = text.uppercase()
            setTextColor(Tokens.TEXT_SECONDARY)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f)
            typeface = Typeface.DEFAULT_BOLD
            letterSpacing = 0.06f
            setPadding(dp(4), dp(topPadDp), dp(4), dp(6))
        }
    }

    private fun rowLp(): LinearLayout.LayoutParams {
        return LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            bottomMargin = dp(6)
        }
    }

    private fun attachPressScale(v: View) {
        v.setOnTouchListener { view, ev ->
            if (!view.isEnabled) return@setOnTouchListener false
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    if (!isReducedMotion()) {
                        view.animate().scaleX(0.96f).scaleY(0.96f).setDuration(150L).setInterpolator(exitCurve).start()
                    }
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    if (!isReducedMotion()) {
                        view.animate().scaleX(1f).scaleY(1f).setDuration(150L).setInterpolator(exitCurve).start()
                    }
                }
            }
            false
        }
    }

    private inner class ActionRow(label: String, onClick: () -> Unit) {
        private val bg = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = dp(10).toFloat()
            setColor(Tokens.SURFACE_ROW)
            setStroke(dp(1), Tokens.BORDER_SUBTLE)
        }
        private val textView = TextView(context).apply {
            text = label
            setTextColor(Tokens.TEXT_PRIMARY)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER_VERTICAL
            minHeight = dp(40)
            setPadding(dp(12), dp(8), dp(12), dp(8))
            background = bg
            isClickable = true
            isFocusable = true
            attachPressScale(this)
            setOnClickListener {
                if (isEnabled) {
                    performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                    onClick()
                }
            }
        }
        val view: View = textView

        fun setLabel(label: String) {
            textView.text = label
        }

        fun setEnabledState(enabled: Boolean) {
            textView.isEnabled = enabled
            textView.setTextColor(if (enabled) Tokens.TEXT_PRIMARY else Tokens.TEXT_DISABLED)
            bg.setColor(if (enabled) Tokens.SURFACE_ROW else Tokens.SURFACE_ROW_DISABLED)
        }
    }

    private inner class ToggleRow(
        label: String,
        private val onLabel: String = "ON",
        private val offLabel: String = "OFF",
        onClick: () -> Unit
    ) {
        private val pillBg = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = dp(8).toFloat()
            setColor(Tokens.ACCENT_PILL_OFF)
        }
        private val pillText = TextView(context).apply {
            text = offLabel
            setTextColor(Tokens.TEXT_PRIMARY)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            minWidth = dp(42)
            setPadding(dp(8), dp(4), dp(8), dp(4))
            background = pillBg
        }
        private val labelText = TextView(context).apply {
            text = label
            setTextColor(Tokens.TEXT_PRIMARY)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            typeface = Typeface.DEFAULT_BOLD
        }
        val view: LinearLayout = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = dp(40)
            setPadding(dp(12), dp(7), dp(10), dp(7))
            background = GradientDrawable().apply {
                shape = GradientDrawable.RECTANGLE
                cornerRadius = dp(10).toFloat()
                setColor(Tokens.SURFACE_ROW)
                setStroke(dp(1), Tokens.BORDER_SUBTLE)
            }
            addView(labelText, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            addView(pillText, LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT))
            isClickable = true
            isFocusable = true
            attachPressScale(this)
            setOnClickListener {
                performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                onClick()
            }
        }

        fun setChecked(checked: Boolean) {
            pillText.text = if (checked) onLabel else offLabel
            pillBg.setColor(if (checked) Tokens.ACCENT_ACTIVE else Tokens.ACCENT_PILL_OFF)
            view.contentDescription = "${labelText.text}: ${pillText.text}"
        }
    }

    private fun dp(v: Int): Int = (v * density).roundToInt()
}
