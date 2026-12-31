// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
package uk.kilobyte.vitamink

import android.view.Surface

/** The emulator itself: android/src/main/cpp/app.cpp. */
object Native {
    init { System.loadLibrary("app") }
    const val RUNNING = 0; const val ENDED = 1; const val FAILED = 2

    /** Returns what's wrong, or nothing if it started. */
    external fun start(path: String, data: String): String
    external fun stop()
    external fun pause(on: Boolean)
    external fun buttons(bits: Int, lx: Int, ly: Int, rx: Int, ry: Int)
    /** Panel 0 is the front, 1 the rear. Fingers as id, x, y, on a panel of 1920 by 1088. */
    external fun touch(panel: Int, fingers: IntArray)
    /** Which way is down, in g, and how fast it's turning, in radians a second: to the right, up, and out of the screen. */
    external fun tilt(x: Float, y: Float, z: Float, rx: Float, ry: Float, rz: Float)
    /** What the Vita's set to, as SceSystemParam counts them, or -1 to go by where each game's from. From the next start on. */
    external fun language(which: Int)
    external fun surface(surface: Surface?)
    external fun state(): Int
    external fun title(): String
    external fun ending(): String
    external fun printed(): String
    external fun missing(): String
    /** Things that couldn't be drawn or done properly, a line each. */
    external fun problems(): String
    /** A web page the program wants opened, once. */
    external fun page(): String
    /** What the program's asking, or null: number, kind, title, text, progress, longest, kind of input, password, several lines, then the buttons. */
    external fun dialog(): ByteArray?
    /** Button 0 is none of them; otherwise they count from 1. */
    external fun answer(id: Long, button: Int, text: ByteArray)
    external fun fps(): Float
    /** How much of a frame's time the work takes, at worst: 1 is all of it. */
    external fun load(): Float

    /** The user's own files from their Vita: what's here, and bringing in a folder of them. Both answer in plain words. */
    external fun imported(data: String): String
    external fun importFrom(folder: String, data: String): String

    /** Adds a game from a folder or an archive. Answers its number (nothing: that didn't work; ?: call again with one, and nothing in from), 1 if it's ready, where it is, and what to say, with zeros between. */
    external fun addGame(from: String, data: String, id: String): String
    external fun addProgress(): Float
    external fun addStop()
    external fun addDone(): Long
    external fun addAll(): Long
    /** A folder on the user's Vita, by FTP. A line each: d or f, size, name, with tabs between; or ! and what's wrong. */
    external fun vitaList(address: String, path: String): String
    /** Copies one into the "fetched" folder, for addGame to take. Answers what's wrong, or nothing. */
    external fun vitaFetch(address: String, path: String, data: String): String
}

/** The Vita's buttons. */
object Pad {
    const val SELECT = 0x1; const val START = 0x8
    const val UP = 0x10; const val RIGHT = 0x20; const val DOWN = 0x40; const val LEFT = 0x80
    const val L = 0x100; const val R = 0x200
    const val TRIANGLE = 0x1000; const val CIRCLE = 0x2000; const val CROSS = 0x4000; const val SQUARE = 0x8000
}
