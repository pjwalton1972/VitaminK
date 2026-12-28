// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
package uk.kilobyte.vitamink

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Rect
import android.graphics.RectF
import android.view.MotionEvent
import android.view.View
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.min

/**
 * Sits over the whole window. It draws the Vita's buttons and sticks; touches that aren't on
 * one of those, but are on the picture, are the Vita's own touchscreen.
 */
@SuppressLint("ViewConstructor")
class TouchControls(
    context: Context,
    private val onPad: (buttons: Int, lx: Int, ly: Int, rx: Int, ry: Int) -> Unit,
    private val onMenu: () -> Unit,
    private val onScreen: (IntArray) -> Unit,
) : View(context) {
    private class Key(val label: String, val bit: Int, val box: RectF, val round: Boolean)
    private class Stick(val x: Float, val y: Float, val r: Float) { var dx = 0f; var dy = 0f; var finger = -1 }
    private enum class On { PAD, KEYS, LEFT, RIGHT, MENU, SCREEN, NOTHING }

    private val dp = resources.displayMetrics.density
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = 1.5f * dp; color = 0x90FFFFFF.toInt() }
    private val mark = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = 2.5f * dp; color = 0xD0FFFFFF.toInt(); strokeJoin = Paint.Join.ROUND }
    private val letters = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER; color = 0xD0FFFFFF.toInt(); isFakeBoldText = true }
    private var keys = listOf<Key>()
    private var sticks = listOf<Stick>()
    private var padX = 0f; private var padY = 0f; private var padR = 0f
    private val cross = Path()
    private val menuBox = RectF()
    private var picture = Rect()
    private val fingers = HashMap<Int, On>()
    private var held = 0

    /** Hidden while a gamepad's in use; the touchscreen still works. */
    var shown = true
        set(v) { if (field != v) { field = v; letGo(); invalidate() } }

    companion object {
        /** How tall they are when they go below the picture, for a window this wide. */
        fun room(width: Int, dp: Float) = min(width / 7f, 62 * dp) * 5.6f + 30 * dp
    }

    /** The room there is, less any cut-outs, and where the picture is in it. */
    fun arrange(area: Rect, picture: Rect, below: Boolean) {
        this.picture = picture
        letGo()
        val m = 14 * dp
        val l = area.left + m; val r = area.right - m; val bottom = area.bottom - m
        val u = if (below) min(area.width() / 7f, 62 * dp) else min(area.height() / 6.2f, 62 * dp)
        padR = u * 1.2f
        val top = if (below) maxOf(picture.bottom + m, bottom - u * 5.6f - m * 2) else area.top + m
        padX = l + padR
        padY = if (below) top + u * 0.95f + padR else area.top + area.height() * 0.42f
        val bx = r - padR; val o = u * 0.8f; val e = u * 0.44f
        fun circle(x: Float, y: Float) = RectF(x - e, y - e, x + e, y + e)
        val sy = min(padY + padR + u * 1.35f, bottom - u * 0.85f); val sr = u * 0.85f
        val inner = if (below) u * 0.9f else u * 1.1f
        sticks = listOf(Stick(padX + inner * 0.55f, sy, sr), Stick(bx - inner * 0.55f, sy, sr))
        val pw = u * 1.1f; val ph = u * 0.46f; val mid = area.exactCenterX()
        val (sx, tx, py) = if (below) Triple(mid - pw - m / 2, mid + m / 2, top + u * 0.13f) else Triple(l, r - pw, bottom - ph)
        keys = listOf(
            Key("L", Pad.L, RectF(l, top, l + u * 1.6f, top + u * 0.72f), false),
            Key("R", Pad.R, RectF(r - u * 1.6f, top, r, top + u * 0.72f), false),
            Key("SELECT", Pad.SELECT, RectF(sx, py, sx + pw, py + ph), false),
            Key("START", Pad.START, RectF(tx, py, tx + pw, py + ph), false),
            Key("", Pad.TRIANGLE, circle(bx, padY - o), true), Key("", Pad.CROSS, circle(bx, padY + o), true),
            Key("", Pad.SQUARE, circle(bx - o, padY), true), Key("", Pad.CIRCLE, circle(bx + o, padY), true),
        )
        val s = 40 * dp
        if (below) menuBox.set(mid - s / 2, padY - s / 2, mid + s / 2, padY + s / 2) else menuBox.set(l + u * 1.6f + m, top, l + u * 1.6f + m + s, top + s)
        val a = padR; val w = padR * 0.36f; val c = w * 0.4f
        cross.reset(); cross.addRoundRect(padX - a, padY - w, padX + a, padY + w, c, c, Path.Direction.CW)
        cross.op(Path().apply { addRoundRect(padX - w, padY - a, padX + w, padY + a, c, c, Path.Direction.CW) }, Path.Op.UNION)
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        if (!shown) return
        fill.color = 0x48A8B4CC
        canvas.drawPath(cross, fill); canvas.drawPath(cross, line)
        if (held and 0xF0 != 0) {
            val x = padX + padR * 0.62f * ((if (held and Pad.RIGHT != 0) 1 else 0) - (if (held and Pad.LEFT != 0) 1 else 0))
            val y = padY + padR * 0.62f * ((if (held and Pad.DOWN != 0) 1 else 0) - (if (held and Pad.UP != 0) 1 else 0))
            fill.color = 0xA0FFB43A.toInt(); canvas.drawCircle(x, y, padR * 0.28f, fill)
        }
        for (k in keys) {
            fill.color = if (held and k.bit != 0) 0xB0FFB43A.toInt() else 0x48A8B4CC
            val c = if (k.round) k.box.width() / 2 else k.box.height() * 0.4f
            canvas.drawRoundRect(k.box, c, c, fill); canvas.drawRoundRect(k.box, c, c, line)
            val x = k.box.centerX(); val y = k.box.centerY(); val s = k.box.height() * 0.2f
            when (k.bit) {
                Pad.TRIANGLE -> canvas.drawPath(Path().apply { moveTo(x, y - s * 1.2f); lineTo(x + s * 1.15f, y + s * 0.8f); lineTo(x - s * 1.15f, y + s * 0.8f); close() }, mark)
                Pad.CROSS -> { canvas.drawLine(x - s, y - s, x + s, y + s, mark); canvas.drawLine(x - s, y + s, x + s, y - s, mark) }
                Pad.SQUARE -> canvas.drawRect(x - s, y - s, x + s, y + s, mark)
                Pad.CIRCLE -> canvas.drawCircle(x, y, s * 1.1f, mark)
                else -> {
                    letters.textSize = k.box.height() * 0.46f
                    letters.measureText(k.label).let { if (it > k.box.width() * 0.84f) letters.textSize *= k.box.width() * 0.84f / it }
                    canvas.drawText(k.label, x, y - (letters.ascent() + letters.descent()) / 2, letters)
                }
            }
        }
        for (s in sticks) {
            fill.color = 0x30A8B4CC; canvas.drawCircle(s.x, s.y, s.r, fill); canvas.drawCircle(s.x, s.y, s.r, line)
            fill.color = if (s.finger >= 0) 0xB0FFB43A.toInt() else 0x80A8B4CC.toInt()
            canvas.drawCircle(s.x + s.dx * s.r * 0.6f, s.y + s.dy * s.r * 0.6f, s.r * 0.52f, fill); canvas.drawCircle(s.x + s.dx * s.r * 0.6f, s.y + s.dy * s.r * 0.6f, s.r * 0.52f, line)
        }
        val w = menuBox.width() * 0.28f
        for (i in -1..1) canvas.drawLine(menuBox.centerX() - w, menuBox.centerY() + i * w * 0.62f, menuBox.centerX() + w, menuBox.centerY() + i * w * 0.62f, line)
    }

    private fun what(x: Float, y: Float): On {
        if (shown) {
            val near = 10 * dp
            if (menuBox.contains(x, y)) return On.MENU
            if (keys.any { it.box.left - near < x && x < it.box.right + near && it.box.top - near < y && y < it.box.bottom + near }) return On.KEYS
            if (abs(x - padX) < padR * 1.2f && abs(y - padY) < padR * 1.2f) return On.PAD
            sticks.forEachIndexed { i, s -> if (hypot(x - s.x, y - s.y) < s.r * 1.25f) return if (i == 0) On.LEFT else On.RIGHT }
        }
        return if (picture.contains(x.toInt(), y.toInt())) On.SCREEN else On.NOTHING
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val i = e.actionIndex
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val on = what(e.getX(i), e.getY(i)); fingers[e.getPointerId(i)] = on
                if (on == On.LEFT || on == On.RIGHT) sticks[if (on == On.LEFT) 0 else 1].finger = e.getPointerId(i)
            }
            MotionEvent.ACTION_CANCEL -> { letGo(); return true }
        }
        val lifted = if (e.actionMasked == MotionEvent.ACTION_UP || e.actionMasked == MotionEvent.ACTION_POINTER_UP) e.getPointerId(i) else -1
        var bits = 0; val touches = ArrayList<Int>()
        for (p in 0 until e.pointerCount) {
            val id = e.getPointerId(p); val x = e.getX(p); val y = e.getY(p)
            if (id == lifted) continue
            when (fingers[id]) {
                On.KEYS -> for (k in keys) { // rolling a thumb between two presses both
                    val g = if (k.round) k.box.width() * 0.22f else 10 * dp
                    if (k.box.left - g < x && x < k.box.right + g && k.box.top - g < y && y < k.box.bottom + g) bits = bits or k.bit
                }
                On.PAD -> {
                    val dx = x - padX; val dy = y - padY; val d = hypot(dx, dy)
                    if (d > padR * 0.2f) { if (dx > d * 0.38f) bits = bits or Pad.RIGHT; if (dx < -d * 0.38f) bits = bits or Pad.LEFT; if (dy > d * 0.38f) bits = bits or Pad.DOWN; if (dy < -d * 0.38f) bits = bits or Pad.UP }
                }
                On.LEFT, On.RIGHT -> sticks[if (fingers[id] == On.LEFT) 0 else 1].let { s ->
                    val d = hypot(x - s.x, y - s.y).coerceAtLeast(s.r); s.dx = (x - s.x) / d; s.dy = (y - s.y) / d
                }
                On.SCREEN -> {
                    touches += id
                    touches += ((x - picture.left) / picture.width() * 1920).toInt().coerceIn(0, 1919)
                    touches += ((y - picture.top) / picture.height() * 1088).toInt().coerceIn(0, 1087)
                }
                else -> {}
            }
        }
        if (lifted >= 0) {
            val on = fingers.remove(lifted)
            for (s in sticks) if (s.finger == lifted) { s.finger = -1; s.dx = 0f; s.dy = 0f }
            if (on == On.MENU && menuBox.contains(e.getX(i), e.getY(i))) onMenu()
        }
        onScreen(touches.toIntArray())
        tell(bits)
        return true
    }

    private fun tell(bits: Int) {
        if (bits and held.inv() != 0) performHapticFeedback(android.view.HapticFeedbackConstants.KEYBOARD_TAP)
        held = bits
        fun axis(v: Float) = (128 + v * 127).toInt().coerceIn(0, 255)
        val (l, r) = if (sticks.size == 2) sticks else return
        onPad(bits, axis(l.dx), axis(l.dy), axis(r.dx), axis(r.dy))
        invalidate()
    }
    private fun letGo() {
        fingers.clear(); for (s in sticks) { s.finger = -1; s.dx = 0f; s.dy = 0f }
        onScreen(IntArray(0)); tell(0)
    }
}

/** The pad on the back of a Vita, as a whole view: for a second screen. */
@SuppressLint("ViewConstructor")
class RearPad(context: Context, private val onTouch: (IntArray) -> Unit) : View(context) {
    private val dp = resources.displayMetrics.density
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val box = RectF()
    private var dots = listOf<Pair<Float, Float>>()

    override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) {
        // the shape of the real one, as large as fits
        val pw = min(w - 32 * dp, (h - 96 * dp) * 1920 / 782f); val ph = pw * 782 / 1920f
        box.set((w - pw) / 2, (h - ph) / 2, (w + pw) / 2, (h + ph) / 2)
    }
    override fun onDraw(c: Canvas) {
        c.drawColor(0xFF0B0F1E.toInt())
        paint.style = Paint.Style.FILL; paint.color = 0xFF1A2242.toInt(); c.drawRoundRect(box, 24 * dp, 24 * dp, paint)
        paint.style = Paint.Style.STROKE; paint.strokeWidth = 1.5f * dp; paint.color = 0xFF4A5C94.toInt(); c.drawRoundRect(box, 24 * dp, 24 * dp, paint)
        paint.style = Paint.Style.FILL; paint.textAlign = Paint.Align.CENTER; paint.textSize = 15 * dp; paint.color = 0xFFAEB9D0.toInt()
        c.drawText("Rear touchpad", box.centerX(), box.centerY() + 5 * dp, paint)
        paint.color = 0xB0FFB43A.toInt(); for ((x, y) in dots) c.drawCircle(x, y, 26 * dp, paint)
    }
    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val gone = e.actionMasked == MotionEvent.ACTION_UP || e.actionMasked == MotionEvent.ACTION_CANCEL
        val lifted = if (e.actionMasked == MotionEvent.ACTION_POINTER_UP) e.actionIndex else -1
        val on = if (gone) emptyList() else (0 until e.pointerCount).filter { it != lifted && box.contains(e.getX(it), e.getY(it)) }
        dots = on.map { e.getX(it) to e.getY(it) }
        // Left is still left, as it would be looking at the screen with fingers behind it.
        onTouch(on.flatMap { listOf(e.getPointerId(it), ((e.getX(it) - box.left) / box.width() * 1919).toInt(), 108 + ((e.getY(it) - box.top) / box.height() * 781).toInt()) }.toIntArray())
        invalidate(); return true
    }
}
