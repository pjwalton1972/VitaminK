// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
package uk.kilobyte.vitamink

import android.annotation.SuppressLint
import android.app.Presentation
import android.content.Context
import android.os.Bundle
import android.view.Display
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout

/**
 * Holds a whole window, and sees its keys first. After a touch, Android would otherwise keep the next
 * press of a direction pad for itself, to go from "touch mode" to moving a highlight about.
 */
@SuppressLint("ViewConstructor")
class KeyFrame(context: Context, private val keys: (KeyEvent) -> Boolean) : FrameLayout(context) {
    init {
        isFocusable = true; isFocusableInTouchMode = true; defaultFocusHighlightEnabled = false
        descendantFocusability = FOCUS_BLOCK_DESCENDANTS
    }
    override fun onAttachedToWindow() { super.onAttachedToWindow(); requestFocus() }
    override fun dispatchKeyEventPreIme(e: KeyEvent) = when (e.keyCode) {
        KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN, KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER -> keys(e)
        else -> false
    } || super.dispatchKeyEventPreIme(e)
}

/** Shows the game on a dual-screen handheld's other display; button presses there go back to the activity. */
class SecondScreen(
    outer: Context,
    display: Display,
    private val content: View,
    private val keys: (KeyEvent) -> Boolean,
    private val motion: (MotionEvent) -> Boolean,
) : Presentation(outer, display, android.R.style.Theme_Material_NoActionBar_Fullscreen) {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(KeyFrame(context, keys).also { it.addView(content) })
        window?.let { hideSystemUi(it) }
    }
    override fun dispatchKeyEvent(event: KeyEvent) = keys(event) || super.dispatchKeyEvent(event)
    override fun dispatchGenericMotionEvent(ev: MotionEvent) = motion(ev) || super.dispatchGenericMotionEvent(ev)
}
