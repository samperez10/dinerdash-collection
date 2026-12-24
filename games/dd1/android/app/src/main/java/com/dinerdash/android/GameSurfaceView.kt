package com.dinerdash.android

import android.content.Context
import android.text.InputType
import android.view.KeyEvent
import android.view.SurfaceView
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection

/**
 * Fullscreen SurfaceView that acts directly as an Android IME text target when
 * Diner Dash's profile login editor is active. Uses VISIBLE_PASSWORD +
 * NO_SUGGESTIONS + NO_EXTRACT_UI so Samsung Keyboard and Gboard stream every
 * character immediately via commitText / sendKeyEvent (with composing fallback).
 */
class GameSurfaceView(
    context: Context,
    private val onCommitText: (String) -> Unit,
    private val onBackspace: () -> Unit,
    private val onEnter: () -> Unit
) : SurfaceView(context) {

    init {
        isFocusable = true
        isFocusableInTouchMode = true
    }

    override fun onCheckIsTextEditor(): Boolean = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        outAttrs.inputType =
            InputType.TYPE_CLASS_TEXT or
                InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD or
                InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        outAttrs.imeOptions =
            EditorInfo.IME_ACTION_DONE or
                EditorInfo.IME_FLAG_NO_EXTRACT_UI or
                EditorInfo.IME_FLAG_NO_FULLSCREEN

        return object : BaseInputConnection(this, false) {
            private var lastComposing = ""

            private fun emitDelta(newText: String) {
                var common = 0
                val maxCommon = minOf(lastComposing.length, newText.length)
                while (common < maxCommon && lastComposing[common] == newText[common]) {
                    common++
                }
                val toDelete = lastComposing.length - common
                repeat(toDelete) { onBackspace() }
                if (common < newText.length) {
                    onCommitText(newText.substring(common))
                }
            }

            override fun setComposingText(text: CharSequence?, newCursorPosition: Int): Boolean {
                val cur = text?.toString().orEmpty()
                emitDelta(cur)
                lastComposing = cur
                return true
            }

            override fun finishComposingText(): Boolean {
                lastComposing = ""
                return true
            }

            override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean {
                val committed = text?.toString().orEmpty()
                if (lastComposing.isNotEmpty()) {
                    emitDelta(committed)
                    lastComposing = ""
                } else if (committed.isNotEmpty()) {
                    onCommitText(committed)
                }
                return true
            }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                if (lastComposing.isNotEmpty()) {
                    val keep = (lastComposing.length - beforeLength).coerceAtLeast(0)
                    lastComposing = lastComposing.substring(0, keep)
                }
                val count = beforeLength.coerceIn(1, 16)
                repeat(count) { onBackspace() }
                return true
            }

            override fun performEditorAction(editorAction: Int): Boolean {
                lastComposing = ""
                onEnter()
                return true
            }

            override fun sendKeyEvent(event: KeyEvent?): Boolean {
                if (event != null && event.action == KeyEvent.ACTION_DOWN) {
                    when (event.keyCode) {
                        KeyEvent.KEYCODE_DEL -> {
                            if (lastComposing.isNotEmpty()) {
                                lastComposing = lastComposing.dropLast(1)
                            }
                            onBackspace()
                            return true
                        }
                        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> {
                            lastComposing = ""
                            onEnter()
                            return true
                        }
                        else -> {
                            val ch = event.unicodeChar
                            if (ch in 32..126) {
                                onCommitText(ch.toChar().toString())
                                return true
                            }
                        }
                    }
                }
                return super.sendKeyEvent(event)
            }
        }
    }
}
