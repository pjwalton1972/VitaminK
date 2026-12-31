// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
package uk.kilobyte.vitamink

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.content.SharedPreferences
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Rect
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.hardware.display.DisplayManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.text.InputFilter
import android.text.InputType
import android.view.Display
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.view.WindowManager
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.TextView
import java.io.File
import java.util.concurrent.Executors
import kotlin.math.abs

@Suppress("DEPRECATION")
fun hideSystemUi(w: Window) {
    w.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or View.SYSTEM_UI_FLAG_FULLSCREEN or
        View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
        View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
}

/** What a Vita can be set to, by its own numbers. Games choose their words by it, when they have a choice. */
private val LANGUAGES = linkedMapOf(-1 to "Where the game's from", 18 to "English (UK)", 1 to "English (US)", 0 to "日本語", 2 to "Français", 3 to "Español", 4 to "Deutsch", 5 to "Italiano", 6 to "Nederlands", 7 to "Português (PT)", 17 to "Português (BR)", 8 to "Русский", 9 to "한국어", 10 to "繁體中文", 11 to "简体中文", 16 to "Polski", 13 to "Svenska", 14 to "Dansk", 15 to "Norsk", 12 to "Suomi", 19 to "Türkçe")

class MainActivity : Activity() {
    private val dp get() = resources.displayMetrics.density
    private val handler = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private lateinit var prefs: SharedPreferences
    private lateinit var root: FrameLayout
    private lateinit var home: HomeView
    private lateinit var panel: ListPanel
    private lateinit var play: FrameLayout     // the picture and what's over it; on either screen
    private lateinit var screen: SurfaceView
    private lateinit var controls: TouchControls
    private lateinit var speed: TextView
    private lateinit var rear: RearPad
    private lateinit var shortcuts: Shortcuts
    private var second: SecondScreen? = null

    private var playing: Program? = null
    private var starting = false
    private var told = false                   // that it ended
    private var resumed = false
    private var gamepad = false                // the last thing used
    private var cutouts = Rect()
    private var refresh = 0
    private var looking = 0                          // which look at the Vita the answer is for
    private var asked = ""                     // what the program's asking, as last shown
    private var asking = 0L                    // its number, while our panel shows it
    private var typing: AlertDialog? = null

    private var keyBits = 0; private var hatBits = 0; private var triggerBits = 0; private var select = 0
    private val sticks = intArrayOf(128, 128, 128, 128)
    private var touchBits = 0
    private val touchSticks = intArrayOf(128, 128, 128, 128)

    // ---- Where things are kept
    private fun allowed() = if (Build.VERSION.SDK_INT >= 30) Environment.isExternalStorageManager()
        else checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED
    @Suppress("DEPRECATION")
    private val storage get() = Environment.getExternalStorageDirectory()
    private val folder get() = if (allowed()) File(storage, "VitaminK") else getExternalFilesDir(null) ?: filesDir

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        prefs = getSharedPreferences("settings", MODE_PRIVATE)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (Build.VERSION.SDK_INT >= 28) window.attributes = window.attributes.apply { layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES }
        val all = FrameLayout.LayoutParams.MATCH_PARENT
        root = KeyFrame(this) { dispatchKeyEvent(it) }.apply { setBackgroundColor(Color.BLACK) }
        home = HomeView(this)
        panel = ListPanel(this) { back() }.apply { visibility = View.GONE }
        shortcuts = Shortcuts(handler, { select = if (it) Pad.SELECT else 0; tell() }) { act -> if (act == Shortcuts.Act.MENU) menu() else swap() }
        screen = SurfaceView(this).apply {
            holder.addCallback(object : SurfaceHolder.Callback {
                override fun surfaceCreated(h: SurfaceHolder) {}
                override fun surfaceChanged(h: SurfaceHolder, format: Int, w: Int, hh: Int) = Native.surface(h.surface)
                override fun surfaceDestroyed(h: SurfaceHolder) = Native.surface(null)
            })
        }
        controls = TouchControls(this, { b, lx, ly, rx, ry ->
            touchBits = b; touchSticks[0] = lx; touchSticks[1] = ly; touchSticks[2] = rx; touchSticks[3] = ry
            tell()
        }, { menu() }, { Native.touch(if (rearByTouch()) 1 else 0, it) })
        speed = TextView(this).apply { textSize = 12f; setTextColor(0xE0FFFFFF.toInt()); setShadowLayer(3f, 0f, 0f, Color.BLACK); setPadding((8 * dp).toInt(), (4 * dp).toInt(), 0, 0) }
        play = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            addView(screen); addView(speed, FrameLayout.LayoutParams(all, FrameLayout.LayoutParams.WRAP_CONTENT)); addView(controls, all, all)
            addOnLayoutChangeListener { _, l, t, r, b, ol, ot, or, ob -> if (r - l != or - ol || b - t != ob - ot) post { arrange() } }
        }
        rear = RearPad(this) { Native.touch(1, it) }
        root.addView(home, all, all); root.addView(play, all, all); root.addView(panel, all, all)
        play.visibility = View.GONE
        root.setOnApplyWindowInsetsListener { _, i ->
            if (Build.VERSION.SDK_INT >= 28) i.displayCutout.let { c -> cutouts = if (c == null) Rect() else Rect(c.safeInsetLeft, c.safeInsetTop, c.safeInsetRight, c.safeInsetBottom) }
            arrange(); i
        }
        for (v in listOf(root, home, play, screen, controls, rear, panel)) v.defaultFocusHighlightEnabled = false // we show our own
        setContentView(root)
        hideSystemUi(window)
        if (savedInstanceState == null) take(intent)
    }

    override fun onNewIntent(intent: Intent) { super.onNewIntent(intent); take(intent) }
    /** Launchers start a program by asking us to open its file. */
    private fun take(i: Intent?) {
        val uri = i?.takeIf { it.action == Intent.ACTION_VIEW }?.data ?: return
        worker.execute {
            val file = if (uri.scheme == "file") uri.path?.let { File(it) } else try {
                File(cacheDir, "opened.vpk").also { f -> contentResolver.openInputStream(uri)?.use { s -> f.outputStream().use { s.copyTo(it) } } }
            } catch (_: Exception) { null }
            val p = file?.let { Program.of(it) }
            handler.post { if (p != null) start(p) else say("Can't open that", "It isn't a Vita program that this can read.") }
        }
    }

    private val listener = object : DisplayManager.DisplayListener {
        override fun onDisplayAdded(id: Int) = placeScreens()
        override fun onDisplayRemoved(id: Int) = placeScreens()
        override fun onDisplayChanged(id: Int) {}
    }
    private fun displays() = getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
    override fun onStart() { super.onStart(); displays().registerDisplayListener(listener, handler) }
    override fun onStop() { displays().unregisterDisplayListener(listener); second?.dismiss(); second = null; super.onStop() }
    override fun onResume() {
        super.onResume(); resumed = true
        hideSystemUi(window)
        placeScreens(); running(); loadHome()
        handler.removeCallbacks(tick); handler.post(tick); handler.removeCallbacks(listen); handler.post(listen)
    }
    override fun onPause() { resumed = false; running(); handler.removeCallbacks(tick); handler.removeCallbacks(listen); shortcuts.clear(); super.onPause() }
    override fun onDestroy() { if (isFinishing) Native.stop(); worker.shutdown(); super.onDestroy() }
    override fun onWindowFocusChanged(on: Boolean) { super.onWindowFocusChanged(on); if (on) hideSystemUi(window) }
    override fun onRequestPermissionsResult(code: Int, p: Array<String>, r: IntArray) { super.onRequestPermissionsResult(code, p, r); loadHome() }

    private val broadcasts by lazy { (applicationContext.getSystemService(Context.WIFI_SERVICE) as? android.net.wifi.WifiManager)?.createMulticastLock("VitaminK")?.apply { setReferenceCounted(false) } }
    private fun running() {
        val on = resumed && playing != null
        try { broadcasts?.let { if (on && !it.isHeld) it.acquire() else if (!on && it.isHeld) it.release() } } catch (_: Exception) {}
        sensing(on && prefs.getBoolean("tilt", true))
        Native.pause(!(resumed && playing != null && (panel.visibility != View.VISIBLE || asking != 0L)))
    }

    // ---- Tilting: the device's own sensors, turned to match whichever way up its screen is
    private val down = floatArrayOf(0f, 0f, 9.81f); private val turning = FloatArray(3); private var sensing = false
    private val feel = object : SensorEventListener {
        override fun onAccuracyChanged(s: Sensor?, a: Int) {}
        @Suppress("DEPRECATION")
        override fun onSensorChanged(e: SensorEvent) {
            val to = if (e.sensor.type == Sensor.TYPE_GYROSCOPE) turning else down; val x = e.values[0]; val y = e.values[1]
            when (windowManager.defaultDisplay.rotation) {
                Surface.ROTATION_90 -> { to[0] = -y; to[1] = x }
                Surface.ROTATION_180 -> { to[0] = -x; to[1] = -y }
                Surface.ROTATION_270 -> { to[0] = y; to[1] = -x }
                else -> { to[0] = x; to[1] = y }
            }
            to[2] = e.values[2]
            if (to === down) Native.tilt(-down[0] / 9.81f, -down[1] / 9.81f, -down[2] / 9.81f, turning[0], turning[1], turning[2]) // (Android says which way is up)
        }
    }
    private fun sensing(on: Boolean) {
        if (on == sensing) return
        val m = getSystemService(Context.SENSOR_SERVICE) as? SensorManager ?: return; sensing = on
        if (on) for (t in listOf(Sensor.TYPE_GYROSCOPE, Sensor.TYPE_ACCELEROMETER)) m.getDefaultSensor(t)?.let { m.registerListener(feel, it, SensorManager.SENSOR_DELAY_GAME, handler) }
        else { m.unregisterListener(feel); Native.tilt(0f, 0f, -1f, 0f, 0f, 0f) } // lying flat
    }

    // ---- The two screens. The program goes on the bigger one unless they've been swapped.
    private fun other(): Display? = displays().getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION).firstOrNull { it.displayId != windowManager.defaultDisplay.displayId }
    @Suppress("DEPRECATION")
    private fun size(d: Display) = android.util.DisplayMetrics().also { d.getRealMetrics(it) }.let { it.widthPixels.toLong() * it.heightPixels }
    private fun placeScreens() {
        val there = other()
        val want = if (there != null && playing != null && resumed) there else null
        val onSecond = want != null && (size(want) > size(windowManager.defaultDisplay)) != prefs.getBoolean("swapped", false)
        val content = if (onSecond) play else rear
        if (second?.display?.displayId != want?.displayId || (want != null && content.parent == null) || (want != null && content.rootView === window.decorView)) {
            second?.dismiss(); second = null
            for (v in listOf(play, rear)) (v.parent as? ViewGroup)?.removeView(v)
            root.addView(if (onSecond) rear else play, 1, FrameLayout.LayoutParams(-1, -1))
            if (want != null) second = SecondScreen(this, want, content, { dispatchKeyEvent(it) }, { dispatchGenericMotionEvent(it) }).also {
                try { it.show() } catch (_: WindowManager.InvalidDisplayException) { second = null }
            }
            if (want == null && rear.parent != null) root.removeView(rear)
        }
        play.visibility = if (playing != null) View.VISIBLE else View.GONE
        rear.visibility = play.visibility
        home.visibility = if (playing != null) View.GONE else View.VISIBLE
        play.post { arrange() }
    }
    private fun swap() {
        if (other() == null) return
        prefs.edit().putBoolean("swapped", !prefs.getBoolean("swapped", false)).apply()
        placeScreens()
    }
    private fun rearByTouch() = second == null && prefs.getBoolean("rear", false)

    /** The picture as big as it goes; the controls below it if there's room, or else over it. */
    private fun arrange() {
        val w = play.width; val h = play.height
        if (w == 0 || h == 0) return
        val mine = play.rootView === window.decorView
        val area = if (mine) Rect(cutouts.left, cutouts.top, w - cutouts.right, h - cutouts.bottom) else Rect(0, 0, w, h)
        val showControls = when (prefs.getInt("controls", 0)) { 0 -> !gamepad; 1 -> true; else -> false }
        var pw = area.width(); var ph = pw * 544 / 960
        if (ph > area.height()) { ph = area.height(); pw = ph * 960 / 544 }
        val below = area.height() - ph >= TouchControls.room(area.width(), dp)
        val top = if (showControls && below) area.top + minOf((area.height() - ph - TouchControls.room(area.width(), dp)) / 3, 40 * dp).toInt() else area.top + (area.height() - ph) / 2
        val left = area.left + (area.width() - pw) / 2
        val picture = Rect(left, top, left + pw, top + ph)
        val p = screen.layoutParams as FrameLayout.LayoutParams
        if (p.width != pw || p.height != ph || p.leftMargin != left || p.topMargin != top) {
            p.width = pw; p.height = ph; p.leftMargin = left; p.topMargin = top; p.gravity = Gravity.TOP or Gravity.LEFT; screen.layoutParams = p
        }
        controls.shown = showControls
        controls.arrange(area, picture, below)
        speed.translationX = area.left.toFloat(); speed.translationY = area.top.toFloat()
    }

    // ---- The programs
    private fun bundled(name: String): File {
        val f = File(filesDir, name); val mark = File(filesDir, "$name.build")
        val build = packageManager.getPackageInfo(packageName, 0).lastUpdateTime.toString()
        if (!f.exists() || !mark.exists() || mark.readText() != build) { assets.open(name).use { s -> f.outputStream().use { s.copyTo(it) } }; mark.writeText(build) }
        return f
    }
    private fun loadHome() {
        val turn = ++refresh; val dir = folder; val may = allowed()
        worker.execute {
            dir.mkdirs()
            val own = Program.under(dir).sortedBy { it.title.lowercase() }
            val ours = (assets.list("") ?: emptyArray()).filter { it.endsWith(".vpk") }.sorted().mapNotNull { Program.of(bundled(it)) }.filter { b -> own.none { it.id == b.id } }
            handler.post {
                if (turn != refresh) return@post
                val tiles = own.map { p -> HomeView.Tile(p.title, p.file.name, p.icon) { start(p) } } +
                    ours.map { p -> HomeView.Tile(p.title, "Comes with VitaminK", p.icon) { start(p) } } +
                    if (may) listOf(HomeView.Tile("Add a game", "From a folder, .zip or .7z", null, "+") { addFrom(prefs.getString("added", null)?.let { File(it) }?.takeIf { it.isDirectory } ?: File(storage, "Download").takeIf { it.isDirectory } ?: storage) },
                        HomeView.Tile("Open file", "Anywhere on the device", null, "…") { browse(prefs.getString("browsed", null)?.let { File(it) }?.takeIf { it.isDirectory } ?: storage) },
                        HomeView.Tile("Vita fonts", "From your own Vita", null, "Aa") { vitaFiles() })
                    else listOf(HomeView.Tile("Add programs", "Needs access to files", null, "+") { askForStorage() })
                home.show(tiles, if (may) "Programs in ${dir.path}" else "Homebrew for the PlayStation Vita")
            }
        }
    }
    private fun askForStorage() = panel(  "Add programs", "VitaminK looks for .vpk files in a folder called VitaminK, and keeps what programs save there too. For that, Android asks you to allow it access to files.", listOf(
        Row("Allow access", "Opens Android's settings") {
            back()
            if (Build.VERSION.SDK_INT >= 30) try { startActivity(Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:$packageName"))) }
                catch (_: Exception) { startActivity(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION)) }
            else requestPermissions(arrayOf(Manifest.permission.WRITE_EXTERNAL_STORAGE), 1)
        },
        Row("Not now") { back() }))
    private fun browse(dir: File) {
        val files = (dir.listFiles() ?: emptyArray()).filter { !it.name.startsWith(".") }
        val up = dir.parentFile?.takeIf { dir != storage && it.canRead() }
        prefs.edit().putString("browsed", dir.path).apply()
        panel("Open file", dir.path, listOfNotNull(up?.let { Row("..", "Up to ${it.name}") { browse(it) } }) +
            files.filter { it.isDirectory }.sortedBy { it.name.lowercase() }.map { d -> if (File(d, "eboot.bin").isFile) Row(d.name, "A program") { val p = Program.of(d); if (p != null) start(p) else say("Can't open that", "${d.name} is damaged.") } else Row(d.name + "/") { browse(d) } } +
            files.filter { it.extension.equals("vpk", true) }.sortedBy { it.name.lowercase() }.map { f ->
                Row(f.name, "%.1f MB".format(f.length() / 1048576f)) { val p = Program.of(f); if (p != null) start(p) else say("Can't open that", "${f.name} isn't a program for the Vita, or it's damaged.") } })
    }

    // ---- Adding a game that they've taken off their Vita
    private fun packed(f: File): Boolean { val n = f.name.lowercase().removeSuffix(".001"); return listOf(".zip", ".7z", "_zip", "_7z").any { n.endsWith(it) } && (f.name.lowercase().endsWith(".001") || !n.endsWith("_7z") && !n.endsWith("_zip")) }
    private fun addFrom(dir: File) {
        val all = (dir.listFiles() ?: emptyArray()).filter { !it.name.startsWith(".") }.sortedBy { it.name.lowercase() }
        val up = dir.parentFile?.takeIf { dir != storage && it.canRead() }
        prefs.edit().putString("added", dir.path).apply()
        panel("Add a game", "Choose the folder or archive that holds the game you took off your Vita, decrypted. If it's in parts, choose the first (.001). It's copied, so you can delete yours afterwards.\n\n${dir.path}", listOfNotNull(
            Row("Fetch it from the Vita", "Over Wi-Fi, with nothing to zip or copy") { vitaAddress() }) + waiting().map { (id, n) -> Row("$id is waiting for $n file${if (n == 1) "" else "s"}", "See which") { add(File(folder, "app/$id").path, id, "") } } + listOfNotNull(
            if (dir != storage) Row("Use this folder", "And everything in it") { add(dir.path, dir.name, "") } else null, up?.let { Row("..", "Up to ${it.name}") { addFrom(it) } }) +
            all.filter { it.isFile && packed(it) }.map { f -> Row(f.name, "%.1f MB%s".format(f.length() / 1048576f, if (f.extension == "001") ", the first part" else "")) { add(f.path, f.name, "") } } +
            all.filter { it.isDirectory }.map { d -> Row(d.name + "/") { addFrom(d) } })
    }
    /** Games that still want some of their files decrypted. */
    private fun waiting() = (File(folder, "cache").listFiles() ?: emptyArray()).filter { it.extension == "wanted" }.sortedBy { it.name }.mapNotNull { f -> f.nameWithoutExtension.let { id -> f.readLines().count { l -> l.isNotEmpty() && !File(folder, l.replaceFirst("/", "/$id/")).exists() }.takeIf { it > 0 }?.let { id to it } } }

    // ---- Fetching one from the Vita itself. Its file manager shares its files, once a game's folder has been opened there with "Open decrypted".
    private fun vitaAddress() {
        val was = prefs.getString("vita", "") ?: ""
        val box = EditText(this).apply { inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI; imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_ACTION_DONE; hint = "192.168.1.25:1337"; setText(was); setSelection(text.length) }
        fun go() { val a = box.text.toString().trim(); if (a.isNotEmpty()) { prefs.edit().putString("vita", a).apply(); vitaBrowse(a, "ux0:/app") } }
        fun ask() {
            (box.parent as? ViewGroup)?.removeView(box)
            val d = AlertDialog.Builder(this).setTitle("The Vita's address").setView(FrameLayout(this).apply { val m = (20 * dp).toInt(); setPadding(m, 0, m, 0); addView(box) })
                .setPositiveButton("Connect") { _, _ -> go() }.setNegativeButton("Cancel", null).show(); box.requestFocus()
            box.setOnEditorActionListener { _, _, _ -> d.dismiss(); go(); true }
        }
        panel("Fetch it from the Vita", "Have the Vita and this device on the same Wi-Fi. Then, on the Vita:\n\n1. In VitaShell, go to ux0: and then app, and find the game's folder.\n2. Press Triangle and choose Open decrypted.\n3. Press Select to start the FTP. It shows an address.\n\nLeave that screen open. Big games can take half an hour or more, and if it's interrupted it carries on from where it was.", listOfNotNull(
            if (was.isNotEmpty()) Row("Connect to $was", "The address from last time") { vitaBrowse(was, "ux0:/app") } else null, Row(if (was.isEmpty()) "Type the address" else "Another address") { ask() }, Row("Cancel") { back() }))
    }
    private fun vitaBrowse(address: String, path: String) {
        val turn = ++looking; panel("The Vita", "Looking in $path", listOf(Row("Cancel") { looking++; back() }))
        worker.execute {
            val said = Native.vitaList(address, path)
            handler.post {
                if (turn != looking || playing != null) return@post
                if (said.startsWith("!")) return@post panel("That didn't work", said.drop(1).replaceFirstChar { it.uppercase() } + ".", listOf(Row("Try again") { vitaBrowse(address, path) }, Row("Drives") { vitaBrowse(address, "/") }, Row("Back") { vitaAddress() }))
                val all = said.lines().map { it.split('\t', limit = 3) }.filter { it.size == 3 }; val top = path.trimEnd('/').substringAfterLast('/').endsWith(":") || path == "/"
                val inside = { n: String -> if (path == "/") "$n/" else path.trimEnd('/') + "/" + n }
                panel("The Vita", if (path == "/") "Its drives" else path, listOfNotNull(
                    if (!top) Row("Fetch this folder", "And everything in it: ${all.count { it[0] == "f" }} files here, ${all.count { it[0] == "d" }} folders") { fetch(address, path) } else null,
                    if (path != "/") Row("..", "Up") { vitaBrowse(address, if (top) "/" else path.trimEnd('/').substringBeforeLast('/').let { if (it.endsWith(":")) "$it/" else it }) } else null) +
                    all.filter { it[0] == "d" }.map { d -> Row(d[2] + "/") { vitaBrowse(address, inside(d[2])) } } + all.filter { it[0] == "f" }.map { f -> Row(f[2], "%.1f MB".format(f[1].toLong() / 1048576f)) { } } + Row("Cancel") { back() })
            }
        }
    }
    private fun fetch(address: String, path: String) {
        val dir = folder; val name = path.trimEnd('/').substringAfterLast('/'); var over = false; var since = 0L; var first = 0L
        val show = object : Runnable { override fun run() {
            if (over || playing != null) return
            val done = Native.addDone(); val all = Native.addAll(); val now = System.currentTimeMillis(); if (all > 0 && since == 0L) { since = now; first = done }
            val speed = if (since > 0 && now - since > 3000) (done - first) * 1000.0 / (now - since) else 0.0; val left = if (speed > 1000) ((all - done) / speed).toLong() else -1
            panel("Fetching $name", if (all <= 0) "Seeing what's there" else "%.0f of %.0f MB".format(done / 1e6, all / 1e6) + (if (speed > 0) ", at %.1f MB a second".format(speed / 1e6) else "") + (if (left > 90) "\nAbout ${(left + 59) / 60} minutes to go" else if (left >= 0) "\nNearly there" else ""), listOf(Row("Stop", "What's come so far is kept") { Native.addStop() })); handler.postDelayed(this, 1000) } }
        show.run()
        worker.execute {
            dir.mkdirs(); val wrong = Native.vitaFetch(address, path, dir.path)
            handler.post {
                over = true; if (playing != null) return@post
                if (wrong.isEmpty()) add(File(dir, "fetched").path, name, "")
                else panel("Not all of it came", wrong.replaceFirstChar { it.uppercase() } + ".", listOf(Row("Carry on", "From where it was") { fetch(address, path) }, Row("Choose another folder") { vitaBrowse(address, path) }, Row("Close") { back() }))
            }
        }
    }
    private fun add(from: String, name: String, id: String) {
        val dir = folder; var over = false
        val show = object : Runnable { override fun run() {
            if (over || playing != null) return
            val n = (Native.addProgress() * 100).toInt(); panel("Adding $name", if (n in 1..99) "$n% done" else if (n >= 100) "Checking it" else "Looking through it", listOf(Row("Stop", "Nothing will be added") { Native.addStop() })); handler.postDelayed(this, 500) } }
        show.run()
        worker.execute {
            dir.mkdirs(); val said = Native.addGame(from, dir.path, id).split('\u0000')
            handler.post {
                over = true; loadHome(); if (playing != null) return@post
                val (number, ready, path, text) = said
                if (number == "?") return@post which(name)
                panel(if (number.isEmpty()) "That didn't work" else if (ready.isNotEmpty()) "$number is ready to play" else "$number isn't ready yet", text, listOfNotNull(
                    if (ready.isNotEmpty()) Row("Play it") { Program.of(File(path))?.let { start(it) } } else null,
                    if (ready.isEmpty()) Row("Add something else", "What's here already is kept") { addFrom(prefs.getString("added", null)?.let { File(it) } ?: storage) } else null, Row("OK") { back() }))
            }
        }
    }
    private fun which(name: String) {
        val here = listOf("app", "patch").flatMap { File(folder, it).list()?.toList() ?: emptyList() }.filter { Regex("[A-Z]{4}\\d{5}").matches(it) }.distinct().sorted()
        panel("Which game is it?", if (here.isEmpty()) "Nothing in $name says which game it is. Put its files in a folder named after the game's number, such as PCSB00866, and add that. (The number is on the card and the box, and it's what the game's folder is called on the Vita.)" else "Nothing in $name says which game it's for.",
            here.map { Row(it, "Add it to this one") { add("", name, it) } } + Row("Cancel") { back() })
    }

    // ---- The user's own files, from their Vita. They're copied into our folder, and go nowhere else.
    private fun vitaFiles() {
        val dir = folder
        worker.execute {
            val now = Native.imported(dir.path)
            handler.post { if (playing == null) panel("Files from your Vita", now + "\n\nCopy the folder sa0:data/font from your Vita to this device, then choose it here. Any folder it's in will do.", listOf(
                Row("Choose the folder", "Nothing in it is changed") { pickFolder(prefs.getString("imported", null)?.let { File(it) }?.takeIf { it.isDirectory } ?: storage) },
                Row("Back") { back() })) }
        }
    }
    private fun pickFolder(dir: File) {
        val all = (dir.listFiles() ?: emptyArray()).filter { !it.name.startsWith(".") }
        val up = dir.parentFile?.takeIf { dir != storage && it.canRead() }; val files = all.count { it.isFile }
        prefs.edit().putString("imported", dir.path).apply()
        panel("Choose the folder", dir.path, listOfNotNull(Row("Use this folder", if (files == 1) "1 file here, and whatever's in the folders below" else "$files files here, and whatever's in the folders below") { bringIn(dir) }, up?.let { Row("..", "Up to ${it.name}") { pickFolder(it) } }) +
            all.filter { it.isDirectory }.sortedBy { it.name.lowercase() }.map { d -> Row(d.name + "/") { pickFolder(d) } })
    }
    private fun bringIn(from: File) {
        val dir = folder; panel("Looking through ${from.name}", "This won't take long.", emptyList())
        worker.execute {
            val said = Native.importFrom(from.path, dir.path)
            handler.post { if (playing == null) panel("Files from your Vita", said, listOf(Row("OK") { back() }, Row("Choose another folder") { pickFolder(from) })) }
        }
    }

    private fun start(p: Program) {
        if (starting) return
        starting = true; forget()
        playing = p; told = false
        panel.visibility = View.GONE; placeScreens()
        val dir = folder
        worker.execute {
            dir.mkdirs()
            Native.language(prefs.getInt("language", -1)); val wrong = Native.start(p.file.path, dir.path)
            handler.post {
                starting = false
                if (wrong.isEmpty()) { running(); tell() } else { stop(); say("${p.title} didn't start", wrong.replaceFirstChar { it.uppercase() } + ".") }
            }
        }
    }
    private fun stop() {
        forget(); playing = null; shortcuts.clear(); keyBits = 0; hatBits = 0; triggerBits = 0
        panel.visibility = View.GONE; placeScreens(); loadHome()
        worker.execute { Native.stop() }
    }

    // ---- What the program asks: the Vita would draw these itself
    private val listen = object : Runnable { override fun run() { handler.postDelayed(this, 100); if (playing != null && !starting) listenOnce() } }
    private fun forget() { typing?.dismiss(); typing = null; asked = ""; asking = 0 }
    private fun listenOnce() {
        val page = Native.page()
        if (page.startsWith("http://") || page.startsWith("https://")) try { startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(page))) } catch (_: Exception) {}
        val all = Native.dialog()?.toString(Charsets.UTF_8)
        if (all == null) { if (asked.isNotEmpty()) { val ours = asking != 0L; forget(); if (ours) { panel.visibility = View.GONE; hideSystemUi(window) }; running() }; return }
        if (all == asked || (panel.visibility == View.VISIBLE && asking == 0L)) return // (our own menu's open: it can wait)
        val p = all.split('\u0000'); val id = p[0].toLong(); asked = all
        if (p[1] == "keyboard") return type(id, p[2], p[3], p[5].toInt(), p[6].toInt(), p[7] == "1", p[8] == "1")
        val buttons = p.drop(9); val progress = p[4].toInt()
        asking = id
        panel(playing?.title ?: "", p[3] + if (progress >= 0) "\n\n$progress%" else "", buttons.mapIndexed { i, b -> Row(b.substringBefore('\t'), b.substringAfter('\t', "")) { reply(id, i + 1) } })
    }
    private fun reply(id: Long, button: Int, text: String = "") {
        Native.answer(id, button, text.toByteArray()); forget()
        if (panel.visibility == View.VISIBLE) panel.visibility = View.GONE
        hideSystemUi(window); running()
    }
    private fun type(id: Long, title: String, text: String, longest: Int, kind: Int, secret: Boolean, lines: Boolean) {
        val box = EditText(this).apply {
            inputType = when { kind == 2 -> InputType.TYPE_CLASS_NUMBER; kind == 3 -> InputType.TYPE_CLASS_PHONE; secret -> InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
                kind == 4 -> InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI; kind == 5 -> InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS
                else -> InputType.TYPE_CLASS_TEXT or if (lines) InputType.TYPE_TEXT_FLAG_MULTI_LINE else 0 }
            imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or if (lines) 0 else EditorInfo.IME_ACTION_DONE
            filters = arrayOf(InputFilter.LengthFilter(longest)); setText(text); setSelection(this.text.length)
        }
        var done = false
        fun finish(button: Int) { if (!done) { done = true; typing = null; reply(id, button, box.text.toString()) } }
        if (!lines) box.setOnEditorActionListener { _, _, _ -> val d = typing; finish(1); d?.dismiss(); true }
        typing = AlertDialog.Builder(this).setTitle(title).setView(FrameLayout(this).apply { val m = (20 * dp).toInt(); setPadding(m, 0, m, 0); addView(box) })
            .setPositiveButton("OK") { _, _ -> finish(1) }.setNegativeButton("Cancel") { _, _ -> finish(0) }.setOnCancelListener { finish(0) }.create().also {
                @Suppress("DEPRECATION") it.window?.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE or WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
                it.show(); box.requestFocus()
            }
    }

    // ---- Menus
    private fun panel(title: String, text: String, rows: List<Row>, select: Int = 0) { panel.show(title, text, rows, select); running() }
    private fun say(title: String, text: String) = panel(title, text, listOf(Row("OK") { back() }))
    private fun back() {
        if (asking != 0L) { // the last button is the one that says no, if any does
            val n = asked.split('\u0000').size - 9
            if (n > 0) reply(asking, n)
            return
        }
        if (playing != null && Native.state() != Native.RUNNING) return stop()
        panel.visibility = View.GONE; hideSystemUi(window); running()
    }
    private fun menu(select: Int = 0) {
        val p = playing ?: return
        if (starting) return
        if (Native.state() != Native.RUNNING) return ended()
        val rows = mutableListOf(
            Row("Resume") { back() },
            Row("Restart") { start(p) },
            Row("On-screen controls", listOf("When there's no gamepad", "Always", "Never")[prefs.getInt("controls", 0)]) { prefs.edit().putInt("controls", (prefs.getInt("controls", 0) + 1) % 3).apply(); arrange(); menu(2) })
        if (other() != null) rows += Row("Swap screens", "Or Select and Down") { back(); swap() }
        else rows.size.let { at -> rows += Row("Touching the picture", if (rearByTouch()) "Is the pad on the back" else "Is the screen") { prefs.edit().putBoolean("rear", !prefs.getBoolean("rear", false)).apply(); menu(at) } }
        rows.size.let { at -> rows += Row("Tilting", if (prefs.getBoolean("tilt", true)) "Tilts the Vita" else "Off: it's lying flat") { prefs.edit().putBoolean("tilt", !prefs.getBoolean("tilt", true)).apply(); running(); menu(at) } }
        rows.size.let { at -> val l = prefs.getInt("language", -1); rows += Row("Language", (LANGUAGES[l] ?: "") + ", from the next start") { val all = LANGUAGES.keys.toList(); prefs.edit().putInt("language", all[(all.indexOf(l) + 1) % all.size]).apply(); menu(at) } }
        rows.size.let { at -> rows += Row("Show the speed", if (prefs.getBoolean("speed", false)) "On" else "Off") { prefs.edit().putBoolean("speed", !prefs.getBoolean("speed", false)).apply(); menu(at) } }
        rows += Row("Details", "What it's printed, and what VitaminK lacks for it") { details() }
        rows += Row("Close it", "Back to the list of programs") { stop() }
        panel(p.title, "Select and Start opens this", rows, select)
    }
    private fun details() {
        val missing = Native.missing().trim().lines().filter { it.isNotEmpty() }
        val problems = Native.problems().trim().lines().filter { it.isNotEmpty() }
        val printed = Native.printed().trim().lines().filter { it.isNotEmpty() }.takeLast(60)
        val again = { if (Native.state() == Native.RUNNING) menu() else ended() }
        panel("Details", if (missing.isEmpty()) "It hasn't asked for anything that VitaminK doesn't have." else "${missing.size} functions it asked for aren't in VitaminK yet.",
            listOf(Row("Back") { again() }) + problems.map { Row(it) { again() } } + missing.map { Row(it.substringAfter(':'), it.substringBefore(':')) { again() } } + printed.map { Row(it, "Printed") { again() } })
    }
    private fun ended() {
        val p = playing ?: return
        forget()
        val failed = Native.state() == Native.FAILED
        panel(if (failed) "${p.title} stopped" else p.title, Native.ending(), listOf(Row("Back to the programs") { stop() }, Row("Run it again") { start(p) }, Row("Details") { details() }))
    }

    private val tick = object : Runnable {
        override fun run() {
            handler.postDelayed(this, 500)
            if (playing == null || starting) return
            if (Native.state() != Native.RUNNING) { if (!told) { told = true; ended() } }
            speed.text = if (prefs.getBoolean("speed", false)) "%.0f frames a second, %.0f%% busy".format(Native.fps(), Native.load() * 100) else ""
        }
    }

    // ---- Buttons
    private fun tell() {
        fun stick(i: Int) = if (touchSticks[i] != 128) touchSticks[i] else sticks[i]
        Native.buttons(keyBits or hatBits or triggerBits or select or touchBits, stick(0), stick(1), stick(2), stick(3))
    }
    /** By position: the bottom button is the Vita's bottom one, whatever's printed on it. */
    private fun bit(code: Int) = when (code) {
        KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_X -> Pad.CROSS
        KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_C -> Pad.CIRCLE
        KeyEvent.KEYCODE_BUTTON_X, KeyEvent.KEYCODE_Z -> Pad.SQUARE
        KeyEvent.KEYCODE_BUTTON_Y, KeyEvent.KEYCODE_S -> Pad.TRIANGLE
        KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_L2, KeyEvent.KEYCODE_Q -> Pad.L
        KeyEvent.KEYCODE_BUTTON_R1, KeyEvent.KEYCODE_BUTTON_R2, KeyEvent.KEYCODE_W -> Pad.R
        KeyEvent.KEYCODE_BUTTON_START, KeyEvent.KEYCODE_ENTER -> Pad.START
        KeyEvent.KEYCODE_DPAD_UP -> Pad.UP
        KeyEvent.KEYCODE_DPAD_DOWN -> Pad.DOWN
        KeyEvent.KEYCODE_DPAD_LEFT -> Pad.LEFT
        KeyEvent.KEYCODE_DPAD_RIGHT -> Pad.RIGHT
        else -> 0
    }
    private fun usedGamepad(on: Boolean) { if (gamepad != on) { gamepad = on; if (prefs.getInt("controls", 0) == 0) arrange() } }

    override fun dispatchKeyEvent(e: KeyEvent): Boolean {
        val down = e.action == KeyEvent.ACTION_DOWN; val first = down && e.repeatCount == 0
        if (panel.visibility == View.VISIBLE) {
            when (e.keyCode) {
                KeyEvent.KEYCODE_DPAD_UP -> if (down) panel.move(-1)
                KeyEvent.KEYCODE_DPAD_DOWN -> if (down) panel.move(1)
                KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_BUTTON_L1 -> if (down) panel.move(-8)
                KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_BUTTON_R1 -> if (down) panel.move(8)
                KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_BUTTON_START -> if (first) panel.choose()
                KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_BACK, KeyEvent.KEYCODE_ESCAPE -> if (first) panel.back()
                KeyEvent.KEYCODE_BUTTON_SELECT -> {}
                else -> return super.dispatchKeyEvent(e)
            }
            if (!down) release(e.keyCode)
            return true
        }
        if (playing == null) {
            when (e.keyCode) {
                KeyEvent.KEYCODE_DPAD_UP -> if (down) home.move(0, -1)
                KeyEvent.KEYCODE_DPAD_DOWN -> if (down) home.move(0, 1)
                KeyEvent.KEYCODE_DPAD_LEFT -> if (down) home.move(-1, 0)
                KeyEvent.KEYCODE_DPAD_RIGHT -> if (down) home.move(1, 0)
                KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_BUTTON_START -> if (first) home.choose()
                KeyEvent.KEYCODE_BUTTON_B -> {}
                else -> return super.dispatchKeyEvent(e)
            }
            return true
        }
        if (e.keyCode == KeyEvent.KEYCODE_BACK || e.keyCode == KeyEvent.KEYCODE_F1) { if (first) menu(); return true }
        if (e.keyCode == KeyEvent.KEYCODE_BUTTON_SELECT || e.keyCode == KeyEvent.KEYCODE_DEL) { if (e.repeatCount == 0) { usedGamepad(true); shortcuts.select(down) }; return true }
        val b = bit(e.keyCode)
        if (b == 0) return super.dispatchKeyEvent(e)
        if (e.repeatCount > 0) return true
        usedGamepad(true)
        val with = when (b) { Pad.START -> Shortcuts.With.START; Pad.DOWN -> Shortcuts.With.DOWN; else -> null }
        if (with != null && shortcuts.press(with, down)) return true
        if (down) { shortcuts.other(); keyBits = keyBits or b } else release(e.keyCode)
        tell()
        return true
    }
    private fun release(code: Int) { if (code == KeyEvent.KEYCODE_BUTTON_SELECT) shortcuts.select(false); keyBits = keyBits and bit(code).inv(); tell() }

    private var menuHat = 0
    override fun dispatchGenericMotionEvent(e: MotionEvent): Boolean {
        if (!e.isFromSource(InputDevice.SOURCE_JOYSTICK) || e.action != MotionEvent.ACTION_MOVE) return super.dispatchGenericMotionEvent(e)
        fun axis(a: Int): Float { val v = e.getAxisValue(a); return if (abs(v) <= (e.device?.getMotionRange(a, e.source)?.flat ?: 0.1f)) 0f else v }
        val hx = axis(MotionEvent.AXIS_HAT_X); val hy = axis(MotionEvent.AXIS_HAT_Y); val x = axis(MotionEvent.AXIS_X); val y = axis(MotionEvent.AXIS_Y)
        val hat = (if (hx > 0.5f) Pad.RIGHT else 0) or (if (hx < -0.5f) Pad.LEFT else 0) or (if (hy > 0.5f) Pad.DOWN else 0) or (if (hy < -0.5f) Pad.UP else 0)
        if (panel.visibility == View.VISIBLE || playing == null) {
            val dir = hat or (if (x > 0.6f) Pad.RIGHT else 0) or (if (x < -0.6f) Pad.LEFT else 0) or (if (y > 0.6f) Pad.DOWN else 0) or (if (y < -0.6f) Pad.UP else 0)
            val new = dir and menuHat.inv(); menuHat = dir
            for ((b, k) in listOf(Pad.UP to KeyEvent.KEYCODE_DPAD_UP, Pad.DOWN to KeyEvent.KEYCODE_DPAD_DOWN, Pad.LEFT to KeyEvent.KEYCODE_DPAD_LEFT, Pad.RIGHT to KeyEvent.KEYCODE_DPAD_RIGHT))
                if (new and b != 0) dispatchKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, k))
            hatBits = 0
            return true
        }
        usedGamepad(true)
        val fresh = hat and hatBits.inv(); val gone = hatBits and hat.inv()
        if (fresh and Pad.DOWN != 0 && shortcuts.press(Shortcuts.With.DOWN, true)) { hatBits = hat and Pad.DOWN.inv(); return true }
        if (gone and Pad.DOWN != 0) shortcuts.press(Shortcuts.With.DOWN, false)
        if (fresh != 0) shortcuts.other()
        hatBits = hat
        triggerBits = (if (maxOf(axis(MotionEvent.AXIS_LTRIGGER), axis(MotionEvent.AXIS_BRAKE)) > 0.4f) Pad.L else 0) or (if (maxOf(axis(MotionEvent.AXIS_RTRIGGER), axis(MotionEvent.AXIS_GAS)) > 0.4f) Pad.R else 0)
        fun to(v: Float) = (128 + v * 127).toInt().coerceIn(0, 255)
        sticks[0] = to(x); sticks[1] = to(y); sticks[2] = to(axis(MotionEvent.AXIS_Z)); sticks[3] = to(axis(MotionEvent.AXIS_RZ))
        tell()
        return true
    }
    override fun dispatchTouchEvent(e: MotionEvent): Boolean {
        if (e.actionMasked == MotionEvent.ACTION_DOWN && playing != null && panel.visibility != View.VISIBLE) usedGamepad(false)
        return super.dispatchTouchEvent(e)
    }
}
