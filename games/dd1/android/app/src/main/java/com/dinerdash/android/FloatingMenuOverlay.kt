package com.dinerdash.android

import android.animation.ObjectAnimator
import android.content.Context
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
 * Auto-hiding floating right-edge quick menu for Diner Dash Collection.
 * - 48x48dp touch hit target on the peeking right-edge pill handle (fades to 0.28f after 3s idle)
 * - Concentric radii (20dp drawer, 12dp inset padding, 10dp rows)
 * - 0.96f press scale over 150ms ease-out (disabled rows never scale)
 * - 260ms enter / 150ms exit transitions with reduced-motion opacity fallback
 * - Fine-grained per-game cheat capabilities shown ONLY when cheats are enabled in Launcher Settings
 */
class FloatingMenuOverlay(
    context: Context,
    private val callbacks: Callbacks,
    private val capabilities: Capabilities = Capabilities.DD1
) : FrameLayout(context) {

    data class Capabilities(
        val displayMode: Boolean = true,
        val muteAudio: Boolean = true,
        val hideCursor: Boolean = true,
        val freezePatience: Boolean = false,
        val turboFlo: Boolean = false,
        val instantCook: Boolean = false,
        val instantRefills: Boolean = false,
        val doubleScore: Boolean = false,
        val cheatMode: Boolean = false,
        val winLevelAction: Boolean = false,
        val winLevelRequiresInPlay: Boolean = false,
        val unlockAllAction: Boolean = false,
        val unlockAllToggle: Boolean = false,
        val unlockOutfitsAction: Boolean = false,
        val addCashAction: Boolean = false
    ) {
        val hasAnyCheat: Boolean
            get() = freezePatience || turboFlo || instantCook || instantRefills ||
                doubleScore || cheatMode || winLevelAction || unlockAllAction ||
                unlockAllToggle || unlockOutfitsAction || addCashAction

        companion object {
            val DD1 = Capabilities(
                freezePatience = true,
                turboFlo = true,
                instantCook = true,
                doubleScore = true,
                cheatMode = true,
                winLevelAction = true,
                winLevelRequiresInPlay = true,
                unlockAllAction = true
            )
            val DD2 = Capabilities(
                freezePatience = true,
                turboFlo = true,
                instantCook = true,
                instantRefills = true,
                doubleScore = true,
                unlockAllToggle = true
            )
            val DD3 = Capabilities(
                freezePatience = true,
                turboFlo = true,
                instantCook = true,
                instantRefills = true,
                doubleScore = true,
                unlockAllToggle = true
            )
            val DD4 = Capabilities(
                freezePatience = true,
                turboFlo = true,
                instantCook = true,
                instantRefills = true,
                doubleScore = true,
                winLevelAction = true,
                unlockOutfitsAction = true
            )
            val DD5 = Capabilities(
                freezePatience = true,
                turboFlo = true,
                instantCook = true,
                doubleScore = true,
                unlockAllToggle = true,
                winLevelAction = true,
                addCashAction = true
            )
            val DD6 = Capabilities(
                freezePatience = true,
                turboFlo = true,
                instantCook = true,
                instantRefills = true,
                doubleScore = true,
                winLevelAction = true,
                unlockOutfitsAction = true
            )
        }
    }

    interface Callbacks {
        fun onToggleAspectFill(aspectFill: Boolean)
        fun onToggleMuted(muted: Boolean) {}
        fun onToggleHideCursor(hide: Boolean)
        fun onToggleFreezePatience(enabled: Boolean) {}
        fun onToggleTurboFlo(enabled: Boolean) {}
        fun onToggleInstantCook(enabled: Boolean) {}
        fun onToggleInstantRefills(enabled: Boolean) {}
        fun onToggleDoubleScore(enabled: Boolean) {}
        fun onToggleCheatMode(enabled: Boolean) {}
        fun onToggleUnlockAll(enabled: Boolean) {}
        fun onWinLevel() {}
        fun onUnlockAllLevels() {}
        fun onUnlockOutfits() {}
        fun onAddCash() {}
        fun onExitToLauncher() {}
        fun onMenuDismissed()
    }

    data class State(
        val inPlay: Boolean = false,
        val aspectFill: Boolean = true,
        val muted: Boolean = false,
        val hideCursor: Boolean = true,
        val cheatsEnabled: Boolean = false,
        val freezePatience: Boolean = false,
        val turboFlo: Boolean = false,
        val instantCook: Boolean = false,
        val instantRefills: Boolean = false,
        val doubleScore: Boolean = false,
        val cheatMode: Boolean = false,
        val unlockAll: Boolean = false
    )

    private object Tokens {
        const val SURFACE_OVERLAY = 0xF0181C20.toInt()
        const val SURFACE_ROW = 0xFF242A32.toInt()
        const val SURFACE_ROW_DISABLED = 0x80242A32.toInt()
        const val SURFACE_DANGER_ROW = 0xFF341E22.toInt()
        const val SURFACE_HANDLE = 0xE6222830.toInt()
        const val BORDER_SUBTLE = 0x2EFFFFFF
        const val BORDER_DANGER = 0x55E5484D
        const val TEXT_PRIMARY = 0xFFF7F4EC.toInt()
        const val TEXT_SECONDARY = 0xFFB5BDC6.toInt()
        const val TEXT_DISABLED = 0x66B5BDC6
        const val TEXT_DANGER = 0xFFFFB4B4.toInt()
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
    private val drawerWidthPx = dp(256)

    private var rowDisplayMode: ToggleRow? = null
    private var rowMuteAudio: ToggleRow? = null
    private var rowHideCursor: ToggleRow? = null

    private var cheatsSection: LinearLayout? = null
    private var rowFreezePatience: ToggleRow? = null
    private var rowTurboFlo: ToggleRow? = null
    private var rowInstantCook: ToggleRow? = null
    private var rowInstantRefills: ToggleRow? = null
    private var rowDoubleScore: ToggleRow? = null
    private var rowUnlockAllToggle: ToggleRow? = null
    private var rowCheatMode: ToggleRow? = null
    private var rowWinLevel: ActionRow? = null
    private var rowUnlockAllAction: ActionRow? = null
    private var rowUnlockOutfits: ActionRow? = null
    private var rowAddCash: ActionRow? = null

    private val idleFadeRunnable = Runnable {
        if (!expanded) {
            animateHandleAlpha(0.28f, 300L)
        }
    }

    val isExpanded: Boolean get() = expanded

    init {
        clipChildren = false
        clipToPadding = false

        scrimView = View(context).apply {
            setBackgroundColor(Tokens.SCRIM)
            visibility = View.GONE
            alpha = 0f
            contentDescription = "Close quick menu"
            setOnClickListener { close() }
        }
        addView(scrimView, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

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

        // Header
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

        // Section 1: Display & audio
        if (capabilities.displayMode || capabilities.muteAudio || capabilities.hideCursor) {
            list.addView(makeSectionLabel("Display & audio", topPadDp = 2))
            if (capabilities.displayMode) {
                rowDisplayMode = ToggleRow("Display mode", onLabel = "FILL", offLabel = "4:3") {
                    val next = !state.aspectFill
                    state = state.copy(aspectFill = next)
                    callbacks.onToggleAspectFill(next)
                    renderState()
                }.also { list.addView(it.view, rowLp()) }
            }
            if (capabilities.muteAudio) {
                rowMuteAudio = ToggleRow("Mute audio") {
                    val next = !state.muted
                    state = state.copy(muted = next)
                    callbacks.onToggleMuted(next)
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
        }

        // Section 2: Per-game cheats (only visible when state.cheatsEnabled == true)
        if (capabilities.hasAnyCheat) {
            val section = LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                visibility = View.GONE
            }
            section.addView(makeSectionLabel("Cheats", topPadDp = 12))
            if (capabilities.freezePatience) {
                rowFreezePatience = ToggleRow("Freeze patience") {
                    val next = !state.freezePatience
                    state = state.copy(freezePatience = next)
                    callbacks.onToggleFreezePatience(next)
                    renderState()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.turboFlo) {
                rowTurboFlo = ToggleRow("Turbo Flo (2x speed)") {
                    val next = !state.turboFlo
                    state = state.copy(turboFlo = next)
                    callbacks.onToggleTurboFlo(next)
                    renderState()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.instantCook) {
                rowInstantCook = ToggleRow("Instant cook") {
                    val next = !state.instantCook
                    state = state.copy(instantCook = next)
                    callbacks.onToggleInstantCook(next)
                    renderState()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.instantRefills) {
                rowInstantRefills = ToggleRow("Instant refills") {
                    val next = !state.instantRefills
                    state = state.copy(instantRefills = next)
                    callbacks.onToggleInstantRefills(next)
                    renderState()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.doubleScore) {
                rowDoubleScore = ToggleRow("2x score & tips") {
                    val next = !state.doubleScore
                    state = state.copy(doubleScore = next)
                    callbacks.onToggleDoubleScore(next)
                    renderState()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.unlockAllToggle) {
                rowUnlockAllToggle = ToggleRow("Unlock all levels") {
                    val next = !state.unlockAll
                    state = state.copy(unlockAll = next)
                    callbacks.onToggleUnlockAll(next)
                    renderState()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.cheatMode) {
                rowCheatMode = ToggleRow("Built-in skip button") {
                    val next = !state.cheatMode
                    state = state.copy(cheatMode = next)
                    callbacks.onToggleCheatMode(next)
                    renderState()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.winLevelAction) {
                rowWinLevel = ActionRow("Win level (in-game)") {
                    callbacks.onWinLevel()
                    close()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.unlockAllAction) {
                rowUnlockAllAction = ActionRow("Unlock all 50 levels") {
                    callbacks.onUnlockAllLevels()
                    close()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.unlockOutfitsAction) {
                rowUnlockOutfits = ActionRow("Unlock outfits (in Closet)") {
                    callbacks.onUnlockOutfits()
                    close()
                }.also { section.addView(it.view, rowLp()) }
            }
            if (capabilities.addCashAction) {
                rowAddCash = ActionRow("Add +$10,000 shop cash") {
                    callbacks.onAddCash()
                    close()
                }.also { section.addView(it.view, rowLp()) }
            }
            cheatsSection = section
            list.addView(section)
        }

        // Footer: Exit to launcher
        val exitRow = ActionRow("Exit to launcher", danger = true) {
            close()
            callbacks.onExitToLauncher()
        }
        val exitLp = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            topMargin = dp(10)
        }
        list.addView(exitRow.view, exitLp)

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
        rowMuteAudio?.setChecked(state.muted)
        rowHideCursor?.setChecked(state.hideCursor)

        cheatsSection?.visibility = if (state.cheatsEnabled) View.VISIBLE else View.GONE
        rowFreezePatience?.setChecked(state.freezePatience)
        rowTurboFlo?.setChecked(state.turboFlo)
        rowInstantCook?.setChecked(state.instantCook)
        rowInstantRefills?.setChecked(state.instantRefills)
        rowDoubleScore?.setChecked(state.doubleScore)
        rowUnlockAllToggle?.setChecked(state.unlockAll)
        rowCheatMode?.setChecked(state.cheatMode)
        rowWinLevel?.setEnabledState(!capabilities.winLevelRequiresInPlay || state.inPlay)
        rowUnlockAllAction?.setEnabledState(true)
        rowUnlockOutfits?.setEnabledState(true)
        rowAddCash?.setEnabledState(true)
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

    private inner class ActionRow(
        label: String,
        private val danger: Boolean = false,
        onClick: () -> Unit
    ) {
        private val bg = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = dp(10).toFloat()
            setColor(if (danger) Tokens.SURFACE_DANGER_ROW else Tokens.SURFACE_ROW)
            setStroke(dp(1), if (danger) Tokens.BORDER_DANGER else Tokens.BORDER_SUBTLE)
        }
        private val textView = TextView(context).apply {
            text = label
            setTextColor(if (danger) Tokens.TEXT_DANGER else Tokens.TEXT_PRIMARY)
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

        fun setEnabledState(enabled: Boolean) {
            textView.isEnabled = enabled
            textView.setTextColor(
                when {
                    !enabled -> Tokens.TEXT_DISABLED
                    danger -> Tokens.TEXT_DANGER
                    else -> Tokens.TEXT_PRIMARY
                }
            )
            bg.setColor(
                when {
                    !enabled -> Tokens.SURFACE_ROW_DISABLED
                    danger -> Tokens.SURFACE_DANGER_ROW
                    else -> Tokens.SURFACE_ROW
                }
            )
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
