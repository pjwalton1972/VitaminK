// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
package uk.kilobyte.vitamink

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.ZipFile

/** A program for the Vita: a .vpk, with its name and picture out of the package. */
class Program(val file: File, val title: String, val id: String, val icon: Bitmap?) {
    companion object {
        /** Null if it isn't one. */
        fun of(file: File): Program? = try {
            ZipFile(file).use { zip ->
                if (zip.getEntry("eboot.bin") == null) return null
                val names = zip.getEntry("sce_sys/param.sfo")?.let { sfo(zip.getInputStream(it).readBytes()) } ?: emptyMap()
                val icon = zip.getEntry("sce_sys/icon0.png")?.takeIf { it.size < 4_000_000 }?.let { BitmapFactory.decodeStream(zip.getInputStream(it)) }
                Program(file, names["TITLE"]?.ifBlank { null } ?: file.nameWithoutExtension, names["TITLE_ID"] ?: "", icon)
            }
        } catch (_: Exception) { null }

        private fun sfo(b: ByteArray): Map<String, String> {
            val d = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN)
            fun text(at: Int, max: Int): String { var n = 0; while (n < max && b[at + n].toInt() != 0) n++; return String(b, at, n) }
            val keys = d.getInt(8); val data = d.getInt(12)
            return (0 until d.getInt(16)).mapNotNull { i ->
                val e = 20 + i * 16
                if (d.getShort(e + 2).toInt() == 0x0404) null else text(keys + d.getShort(e), 256) to text(data + d.getInt(e + 12), d.getInt(e + 4))
            }.toMap()
        }

        /** Those in a folder, and in folders in it. */
        fun under(dir: File, depth: Int = 3): List<Program> = (dir.listFiles() ?: emptyArray()).flatMap { f ->
            when {
                f.isDirectory && depth > 0 && f.name !in setOf("ux0", "ur0", "sa0", "vs0") -> under(f, depth - 1)
                f.extension.equals("vpk", true) -> listOfNotNull(of(f))
                else -> emptyList()
            }
        }
    }
}
