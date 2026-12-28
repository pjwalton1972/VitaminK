// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
package uk.kilobyte.vitamink

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapShader
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Shader
import android.text.TextPaint
import android.text.TextUtils
import android.view.MotionEvent
import android.view.VelocityTracker
import android.view.View
import android.widget.OverScroller
import kotlin.math.abs

/** What's there to run: a grid, worked by touch or by the handheld's buttons. */
@SuppressLint("ViewConstructor")
class HomeView(context: Context) : View(context) {
    class Tile(val title: String, val note: String, val icon: Bitmap?, val symbol: String = "", val action: () -> Unit)

    private val dp = resources.displayMetrics.density
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
    private val words = TextPaint(Paint.ANTI_ALIAS_FLAG)
    private var tiles = listOf<Tile>()
    private var status = ""
    private var chosen = 0
    private var buttons = false // the choice is only marked once they've been used
    private var across = 1
    private var cell = 0f
    private var left = 0f
    private val top get() = 104 * dp
    private val scroller = OverScroller(context)
    private var downX = 0f; private var downY = 0f; private var lastY = 0f
    private var dragging = false
    private var speed: VelocityTracker? = null

    init { isClickable = true; isFocusable = true; contentDescription = "Programs" }

    fun show(list: List<Tile>, note: String) { tiles = list; status = note; chosen = chosen.coerceIn(0, maxOf(0, list.size - 1)); layoutTiles(); invalidate() }

    private fun layoutTiles() {
        val w = width - 2 * 16 * dp
        across = (w / (128 * dp)).toInt().coerceIn(2, 8)
        cell = minOf(w / across, 176 * dp)
        left = (width - cell * across) / 2
        scrollY = scrollY.coerceIn(0, limit())
    }
    private val tall get() = cell * 0.78f + 52 * dp
    private fun limit() = maxOf(0f, top + (tiles.size + across - 1) / across * tall + 16 * dp - height).toInt()
    private fun box(i: Int): RectF { val x = left + i % across * cell; val y = top + i / across * tall; return RectF(x, y, x + cell, y + tall) }
    override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) = layoutTiles()

    override fun onDraw(c: Canvas) {
        paint.shader = LinearGradient(0f, scrollY.toFloat(), 0f, scrollY + height.toFloat(), 0xFF1A2242.toInt(), 0xFF0B0F1E.toInt(), Shader.TileMode.CLAMP)
        c.drawRect(0f, scrollY.toFloat(), width.toFloat(), scrollY + height.toFloat(), paint); paint.shader = null
        // the capsule, and the name
        val y = 34 * dp; val x = left + 10 * dp
        capsule(c, x, y, 54 * dp, 26 * dp)
        words.textAlign = Paint.Align.LEFT; words.isFakeBoldText = true; words.textSize = 26 * dp; words.color = Color.WHITE
        c.drawText("VitaminK", x + 66 * dp, y + 22 * dp, words)
        words.isFakeBoldText = false; words.textSize = 13 * dp; words.color = 0xFFAEB9D0.toInt()
        c.drawText(TextUtils.ellipsize(status, words, width - 2 * x, TextUtils.TruncateAt.MIDDLE).toString(), x, y + 52 * dp, words)
        for ((i, t) in tiles.withIndex()) {
            val b = box(i)
            if (b.bottom < scrollY || b.top > scrollY + height) continue
            val s = cell * 0.62f; val p = RectF(b.centerX() - s / 2, b.top + cell * 0.08f, b.centerX() + s / 2, b.top + cell * 0.08f + s)
            if (buttons && i == chosen) { paint.color = 0xFF2F4A86.toInt(); c.drawRoundRect(b.left + 4 * dp, b.top, b.right - 4 * dp, b.bottom - 6 * dp, 16 * dp, 16 * dp, paint) }
            val r = s * 0.24f
            if (t.icon != null) {
                paint.shader = BitmapShader(t.icon, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP).apply { setLocalMatrix(Matrix().apply { setScale(s / t.icon.width, s / t.icon.height); postTranslate(p.left, p.top) }) }
                c.drawRoundRect(p, r, r, paint); paint.shader = null
            } else {
                paint.color = 0xFF33406B.toInt(); c.drawRoundRect(p, r, r, paint)
                if (t.symbol.isEmpty()) capsule(c, p.centerX() - s * 0.3f, p.centerY() - s * 0.15f, s * 0.6f, s * 0.3f)
                else { words.textAlign = Paint.Align.CENTER; words.textSize = s * 0.42f; words.color = 0xFFFFB43A.toInt(); c.drawText(t.symbol, p.centerX(), p.centerY() + s * 0.15f, words) }
            }
            words.textAlign = Paint.Align.CENTER; words.textSize = 14 * dp; words.color = Color.WHITE
            c.drawText(TextUtils.ellipsize(t.title, words, cell - 12 * dp, TextUtils.TruncateAt.END).toString(), b.centerX(), p.bottom + 20 * dp, words)
            words.textSize = 11 * dp; words.color = 0xFFAEB9D0.toInt()
            c.drawText(TextUtils.ellipsize(t.note, words, cell - 12 * dp, TextUtils.TruncateAt.END).toString(), b.centerX(), p.bottom + 35 * dp, words)
        }
    }
    private fun capsule(c: Canvas, x: Float, y: Float, w: Float, h: Float) {
        val r = h / 2
        c.save(); c.clipRect(x, y, x + w / 2, y + h); paint.color = 0xFFFF9C3C.toInt(); c.drawRoundRect(x, y, x + w, y + h, r, r, paint); c.restore()
        c.save(); c.clipRect(x + w / 2, y, x + w, y + h); paint.color = 0xFFF4F6FB.toInt(); c.drawRoundRect(x, y, x + w, y + h, r, r, paint); c.restore()
        paint.color = 0x50FFFFFF; c.drawRoundRect(x + r * 0.7f, y + h * 0.16f, x + w - r * 0.7f, y + h * 0.3f, h * 0.07f, h * 0.07f, paint)
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val v = speed ?: VelocityTracker.obtain().also { speed = it }
        v.addMovement(e)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> { scroller.forceFinished(true); buttons = false; downX = e.x; downY = e.y; lastY = e.y; dragging = false; invalidate() }
            MotionEvent.ACTION_MOVE -> {
                if (!dragging && abs(e.y - downY) > 10 * dp) dragging = true
                if (dragging) { scrollY = (scrollY - (e.y - lastY).toInt()).coerceIn(0, limit()); invalidate() }
                lastY = e.y
            }
            MotionEvent.ACTION_UP -> {
                if (dragging) { v.computeCurrentVelocity(1000); scroller.fling(0, scrollY, 0, -v.yVelocity.toInt(), 0, 0, 0, limit()); invalidate() }
                else if (abs(e.x - downX) < 12 * dp) tiles.indices.firstOrNull { box(it).contains(e.x, e.y + scrollY) }?.let { chosen = it; tiles[it].action() }
                speed?.recycle(); speed = null
            }
            MotionEvent.ACTION_CANCEL -> { speed?.recycle(); speed = null }
        }
        return true
    }
    override fun computeScroll() { if (scroller.computeScrollOffset()) { scrollY = scroller.currY.coerceIn(0, limit()); postInvalidateOnAnimation() } }

    fun move(dx: Int, dy: Int) {
        if (!buttons) buttons = true
        else { val to = chosen + dx + dy * across; if (to in tiles.indices) chosen = to else if (dy > 0 && chosen / across < (tiles.size - 1) / across) chosen = tiles.size - 1 }
        val b = box(chosen)
        if (b.top < scrollY + 8 * dp) scrollY = (b.top - if (chosen < across) top else 8 * dp).toInt().coerceAtLeast(0)
        if (b.bottom > scrollY + height) scrollY = (b.bottom - height).toInt().coerceIn(0, limit())
        invalidate()
    }
    fun choose() { if (buttons) tiles.getOrNull(chosen)?.action?.invoke() else move(0, 0) }
}
