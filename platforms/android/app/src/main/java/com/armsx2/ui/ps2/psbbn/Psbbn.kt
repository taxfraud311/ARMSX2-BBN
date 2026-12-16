package com.armsx2.ui.ps2.psbbn

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.drawable.BitmapDrawable
import android.graphics.SurfaceTexture
import android.opengl.EGL14
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLSurface
import android.opengl.GLES30
import android.view.Choreographer
import android.view.TextureView
import java.util.concurrent.locks.LockSupport
import android.os.Handler
import android.os.Looper
import android.util.Log
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import coil.imageLoader
import coil.request.ImageRequest
import coil.request.SuccessResult
import com.armsx2.CustomCovers
import com.armsx2.EnglishTitles
import com.armsx2.GameInfo
import com.armsx2.GamePlatform
import com.armsx2.runtime.MainActivityRuntime
import com.armsx2.ui.home.HomeViewModel
import com.armsx2.ui.ps2.Ps2Button
import com.armsx2.ui.ps2.Ps2InGame
import com.armsx2.ui.ps2.Ps2Mode
import com.armsx2.ui.ps2.Ps2Ui
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File
import java.security.MessageDigest

/**
 * The PSBBN engine (libpsbbn): the Game Collection of the PlayStation BB Navigator, run from the
 * user's own PSBBN files, as PS2 Mode's main menu.
 */
internal object PsbbnNative {
    val loaded: Boolean = runCatching { System.loadLibrary("psbbn") }
        .onFailure { Log.w(PsbbnFrontend.TAG, "libpsbbn", it) }.isSuccess

    @JvmStatic external fun start(root: String): Boolean
    @JvmStatic external fun replayIntro()
    @JvmStatic external fun setGames(ids: Array<String>, titles: Array<String>, covers: Array<String>, played: LongArray)
    @JvmStatic external fun surfaceCreated()
    @JvmStatic external fun frame(w: Int, h: Int)
    @JvmStatic external fun press(bits: Int)
    @JvmStatic external fun returned()
}

/** What the engine asks of ARMSX2. Called on the GL thread: everything that touches the UI is posted. */
internal object PsbbnBridge {
    private val main = Handler(Looper.getMainLooper())

    @JvmStatic fun openBrowser() { main.post { PsbbnFrontend.openBrowser() } }

    @JvmStatic fun openSystemConfig() { main.post { PsbbnFrontend.openSystemConfig() } }

    /** sndSePlay(n): PSBBN's effect n. */
    @JvmStatic fun playSe(n: Int) = PsbbnSound.playSe(n)

    /** A game chosen in the Collection, by its id ([GameInfo.uri]); false when it is not in the library. */
    @JvmStatic fun launch(id: String): Boolean {
        val game = PsbbnFrontend.games[id] ?: return false
        main.post { PsbbnFrontend.launch(game) }
        return true
    }

    /** A PNG or JPEG as {width, height, ARGB...}; null when it cannot be read. */
    @JvmStatic fun decodeImage(bytes: ByteArray): IntArray? = runCatching {
        val bmp = BitmapFactory.decodeByteArray(bytes, 0, bytes.size, BitmapFactory.Options().apply {
            inPreferredConfig = Bitmap.Config.ARGB_8888
            inPremultiplied = false
        }) ?: return null
        val out = IntArray(2 + bmp.width * bmp.height)
        out[0] = bmp.width; out[1] = bmp.height
        bmp.getPixels(out, 2, bmp.width, 0, 0, bmp.width, bmp.height)
        bmp.recycle()
        out
    }.getOrNull()
}

/**
 * PS2 Mode with the PSBBN Game Collection as its main menu, when the user's PSBBN files are in
 * ARMSX2's data folder (psbbn/opt0/bn/...): after the console's boot, the Collection (ARMSX2's PS2
 * games, their covers) in place of the BIOS menu. Its "Browser" row opens PS2 Mode's Browser on the
 * memory cards, and Triangle opens System Configuration; the Collection comes back when they close.
 * Without the files, PS2 Mode is as it was.
 */
object PsbbnFrontend {
    internal const val TAG = "Psbbn"
    private const val FADE_OUT_MS = 350
    private const val FADE_IN_MS = 500
    /** When top.xml opens in the start-up (Armsx2Frontend::kTopAt, 149 ticks at 60 Hz). */
    private const val INTRO_MUSIC_MS = 2480L

    /** The engine is running the user's PSBBN files. */
    val ready = mutableStateOf(false)

    /** The PS2 Mode session ([Ps2Mode.bootCount]) whose boot has finished: the Collection shows after it. */
    val bootedSession = mutableIntStateOf(-1)

    /**
     * PSBBN takes over from PS2 Mode's boot at the boot's own black, before the BIOS menu's orbs come
     * up (read by Ps2View's thread).
     */
    @Volatile var takesBoot = false
        private set

    /** The PS2 Mode session PSBBN's start-up last played for (the engine plays it when it starts). */
    private var introSession = -1

    /** The Collection is on the screen and takes the pad (read by Ps2View's thread, which then rests). */
    @Volatile var covering = false
        internal set

    /** The games the Collection lists, by id. */
    @Volatile internal var games: Map<String, GameInfo> = emptyMap()

    private var launcher: ((GameInfo) -> Unit)? = null

    /** The user's PSBBN files: <data folder>/psbbn, else the app's own files folder's psbbn. */
    fun assetRoot(context: Context): File? {
        val candidates = listOfNotNull(
            MainActivityRuntime.dataRootOrNull()?.let { File(it, "psbbn") },
            context.getExternalFilesDir(null)?.let { File(it, "psbbn") },
        )
        return candidates.firstOrNull { File(it, "opt0/bn/script/game/game.xml").isFile }
    }

    /** Ps2View's boot has reached the main menu (any thread). */
    fun osdBooted() {
        val session = Ps2Mode.bootCount.intValue
        Handler(Looper.getMainLooper()).post { bootedSession.intValue = session }
    }

    internal fun press(b: Ps2Button) {
        val bits = when (b) {
            Ps2Button.UP -> 0x0010
            Ps2Button.RIGHT -> 0x0020
            Ps2Button.DOWN -> 0x0040
            Ps2Button.LEFT -> 0x0080
            Ps2Button.TRIANGLE -> 0x1000
            Ps2Button.CIRCLE -> 0x2000
            Ps2Button.CROSS -> 0x4000
            Ps2Button.SQUARE -> 0x8000
            Ps2Button.START -> 0x0008
            Ps2Button.L1 -> 0x0400
            Ps2Button.R1 -> 0x0800
        }
        if (leaving.value == null) PsbbnNative.press(bits)
    }

    /**
     * What the Collection is fading to black for (the Browser, System Configuration, a game): run once
     * the screen is black. The Collection takes no presses meanwhile.
     */
    internal val leaving = mutableStateOf<(() -> Unit)?>(null)

    private fun leave(action: () -> Unit) {
        if (leaving.value == null) leaving.value = action
    }

    /** The Browser as the main menu opens it, on its memory cards (and the discs beside them). */
    internal fun openBrowser() = leave {
        val node = Ps2Ui.controller.roots.getOrNull(0) ?: return@leave
        Ps2Ui.browserTab = 1
        // Up from black, as the BIOS menu brings it in (the Collection has just gone to black).
        Ps2Ui.browserEntry = System.nanoTime()
        Ps2Ui.controller.open(node, false)
    }

    internal fun openSystemConfig() = leave {
        val node = Ps2Ui.controller.roots.getOrNull(1) ?: return@leave
        Ps2Ui.controller.open(node, false)
    }

    internal fun launch(game: GameInfo) = leave {
        launcher?.invoke(game) ?: Log.w(TAG, "no launcher for ${game.title}")
    }

    /** The library's PS2 games into the Collection, with every cover already on the device; then the rest fetched. */
    internal suspend fun syncGames(context: Context, all: List<GameInfo>) {
        val list = all.filter { it.platform == GamePlatform.PS2 }
        val forceEn = EnglishTitles.enabled.value
        games = list.associateBy { it.uri.toString() }
        val custom = withContext(Dispatchers.IO) { runCatching { CustomCovers.cached(context) }.getOrDefault(emptyMap()) }
        fun push(covers: List<String>) = PsbbnNative.setGames(
            list.map { it.uri.toString() }.toTypedArray(),
            list.map { it.displayTitle(forceEn) }.toTypedArray(),
            covers.toTypedArray(),
            LongArray(list.size),
        )
        val have = list.map { coverFile(context, it, custom, fetch = false)?.absolutePath ?: "" }
        Log.i(TAG, "games: ${list.size} PS2 of ${all.size}, ${have.count { it.isNotEmpty() }} covers on hand")
        push(have)
        if (have.all { it.isNotEmpty() }) return
        val fetched = withContext(Dispatchers.IO) { list.map { coverFile(context, it, custom, fetch = true)?.absolutePath ?: "" } }
        if (fetched != have) push(fetched)
    }

    /**
     * A game's cover as a file the engine can read: the player's own (the covers folder), else the
     * cover repository's flat cover, kept in the cache once fetched.
     */
    private suspend fun coverFile(context: Context, game: GameInfo, custom: Map<String, File>, fetch: Boolean): File? {
        CustomCovers.matchIn(custom, game, false)?.let { return it }
        val url = game.coverUrlAs(false) ?: return null
        val dir = File(context.cacheDir, "psbbn-covers").apply { mkdirs() }
        val file = File(dir, sha1(url) + ".png")
        if (file.isFile && file.length() > 0) return file
        if (!fetch) return null
        for (u in listOfNotNull(url, game.discCoverUrlAs(false)).distinct()) {
            val result = runCatching {
                context.imageLoader.execute(ImageRequest.Builder(context).data(u).allowHardware(false).size(512).build())
            }.getOrNull() as? SuccessResult ?: continue
            val bmp = (result.drawable as? BitmapDrawable)?.bitmap ?: continue
            runCatching { file.outputStream().use { bmp.compress(Bitmap.CompressFormat.PNG, 100, it) } }
            if (file.isFile) return file
        }
        return null
    }

    private fun sha1(s: String): String =
        MessageDigest.getInstance("SHA-1").digest(s.toByteArray()).joinToString("") { "%02x".format(it) }

    /**
     * The Collection over PS2 Mode's main menu: drawn once the boot has finished, while none of PS2
     * Mode's own screens is open. Composed in Ps2Screen above the BIOS scene.
     */
    @Composable
    fun Layer(home: HomeViewModel) {
        val context = LocalContext.current
        if (!PsbbnNative.loaded) return
        // Looked for again after an import ([PsbbnImport]).
        val root = remember(PsbbnImport.generation.intValue) { assetRoot(context) }
        LaunchedEffect(root) {
            // PSBBN's music takes the place of PS2 Mode's; without the files, PS2 Mode's own plays.
            if (root == null) PsbbnSound.unload() else PsbbnSound.load(context, File(root, "opt0/bn/bn"))
        }
        if (root == null) return
        LaunchedEffect(root) {
            ready.value = withContext(Dispatchers.Default) { PsbbnNative.start(root.absolutePath) }
            takesBoot = ready.value
        }
        if (!ready.value) return
        launcher = { game -> home.launch(game) }
        val all = home.state.value.allGames
        LaunchedEffect(all) { syncGames(context, all) }
        val c = Ps2Ui.controller
        val showing = bootedSession.intValue == Ps2Mode.bootCount.intValue && c.levels.isEmpty() && c.dialog == null &&
            c.options == null && c.editing == null && c.progress == null && !Ps2Ui.panelOpen() && !Ps2InGame.open.value
        // A new PS2 Mode session: what shows is PSBBN's start-up (read here, before the effects below
        // note the session as played).
        val startUp = showing && bootedSession.intValue != introSession
        if (covering != showing) Log.i(TAG, "Collection ${if (showing) "shown" else "hidden"}")
        covering = showing
        // Back from the Browser or System Configuration: the engine is told, and its clock starts again from now.
        LaunchedEffect(showing) {
            if (showing) {
                // Each time PS2 Mode is entered PSBBN starts as it does on the console, with its start-up.
                val session = bootedSession.intValue
                if (introSession != session) {
                    if (introSession != -1) PsbbnNative.replayIntro()
                    introSession = session
                }
                PsbbnNative.returned()
                // The Collection has music of its own (PSBBN's, through PS2 Mode's player), back from a game
                // too. In the start-up it begins with top.xml, as bn starts it, once the boot's sound is done.
                if (startUp) kotlinx.coroutines.delay(INTRO_MUSIC_MS)
                com.armsx2.ui.ps2.Ps2Music.play(com.armsx2.ui.ps2.Ps2Music.Theme.MENU)
            }
        }
        DisposableEffect(Unit) { onDispose { covering = false } }
        // A fade through black between the Collection and what it opens (and back): the black comes
        // in before the Browser, System Configuration or a game takes the screen, and lifts off the
        // Collection when it is back.
        val shade = remember { Animatable(1f) }
        LaunchedEffect(showing) {
            if (showing) {
                // A new session's start-up: PS2 Mode's boot has just gone to black and PSBBN comes up
                // from it. Back from anything else, the Collection fades in.
                if (startUp) { shade.snapTo(0f); return@LaunchedEffect }
                shade.snapTo(1f); shade.animateTo(0f, tween(FADE_IN_MS, easing = LinearEasing))
            }
        }
        val leave = leaving.value
        LaunchedEffect(leave) {
            if (leave != null) {
                shade.animateTo(1f, tween(FADE_OUT_MS, easing = LinearEasing))
                leaving.value = null
                leave()
            }
        }
        if (!showing) return
        val lifecycle = LocalLifecycleOwner.current.lifecycle
        Box(Modifier.fillMaxSize()) {
            AndroidView(
                factory = { ctx -> PsbbnView(ctx) },
                modifier = Modifier.fillMaxSize(),
            ) { view ->
                view.observe(lifecycle)
            }
            Box(Modifier.fillMaxSize().graphicsLayer { alpha = shade.value }.background(Color.Black))
        }
    }
}

/**
 * The engine's frames, drawn by a GL thread of its own into a TextureView on each display refresh.
 * A TextureView is part of the window, as PS2 Mode's own scene is: a SurfaceView (GLSurfaceView) was
 * never given its surface over PS2 Mode on the Retroid Pocket 6, and the Collection stayed black.
 */
internal class PsbbnView(context: Context) : TextureView(context), TextureView.SurfaceTextureListener {
    private var thread: RenderThread? = null
    private var observed: Lifecycle? = null
    private var resumed = true
    private val observer = LifecycleEventObserver { _, e ->
        when (e) {
            Lifecycle.Event.ON_PAUSE -> { Log.d("Psbbn", "view pause"); resumed = false; update() }
            Lifecycle.Event.ON_RESUME -> { Log.d("Psbbn", "view resume"); resumed = true; update() }
            else -> {}
        }
    }

    init {
        surfaceTextureListener = this
        isOpaque = true
    }

    fun observe(lifecycle: Lifecycle) {
        if (observed === lifecycle) return
        observed?.removeObserver(observer)
        observed = lifecycle
        lifecycle.addObserver(observer)
    }

    private fun running() = resumed && windowVisibility == VISIBLE

    private fun update() {
        thread?.paused = !running()
        vsyncOn(running() && thread != null)
    }

    override fun onSurfaceTextureAvailable(st: SurfaceTexture, w: Int, h: Int) {
        Log.d("Psbbn", "surface ${w}x$h")
        thread = RenderThread(st, w, h).also { it.paused = !running(); it.start() }
        update()
    }

    override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, w: Int, h: Int) { thread?.resize(w, h) }

    override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
        vsyncOn(false)
        thread?.finish(); thread = null
        return true
    }

    override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}

    override fun onWindowVisibilityChanged(visibility: Int) {
        super.onWindowVisibilityChanged(visibility)
        update()
    }

    override fun onDetachedFromWindow() {
        observed?.removeObserver(observer)
        observed = null
        vsyncOn(false)
        super.onDetachedFromWindow()
    }

    /** The display's refresh, passed to the GL thread, which draws a frame on each. */
    private val beat = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!beating) return
            thread?.vsync()
            Choreographer.getInstance().postFrameCallback(this)
        }
    }
    private var beating = false

    private fun vsyncOn(on: Boolean) {
        if (on == beating) return
        beating = on
        if (on) Choreographer.getInstance().postFrameCallback(beat) else Choreographer.getInstance().removeFrameCallback(beat)
    }

    private class RenderThread(private val st: SurfaceTexture, @Volatile private var w: Int, @Volatile private var h: Int) : Thread("psbbn-gl") {
        @Volatile private var running = true
        @Volatile var paused = false
            set(v) { field = v; LockSupport.unpark(this) }
        @Volatile private var beats = 0L
        private var drawn = 0L

        private var display: EGLDisplay = EGL14.EGL_NO_DISPLAY
        private var ctx: EGLContext = EGL14.EGL_NO_CONTEXT
        private var surface: EGLSurface = EGL14.EGL_NO_SURFACE

        fun resize(nw: Int, nh: Int) { w = nw; h = nh }
        fun vsync() { beats++; LockSupport.unpark(this) }
        fun finish() { running = false; LockSupport.unpark(this); runCatching { join(500) } }

        override fun run() {
            if (!initEgl()) { Log.w("Psbbn", "EGL init failed"); teardown(); return }
            PsbbnNative.surfaceCreated()
            var frames = 0
            while (running) {
                if (paused || beats == drawn) {
                    // No beat yet (or paused): wait, but never longer than a frame and a bit.
                    LockSupport.parkNanos(this, 20_000_000L)
                    if (paused || (beats == drawn && running)) continue
                }
                drawn = beats
                PsbbnNative.frame(w, h)
                if (frames++ == 0) Log.d("Psbbn", "first frame")
                if (!EGL14.eglSwapBuffers(display, surface)) { Log.w("Psbbn", "swap failed"); break }
            }
            teardown()
        }

        private fun initEgl(): Boolean {
            display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
            if (display == EGL14.EGL_NO_DISPLAY) return false
            val ver = IntArray(2)
            if (!EGL14.eglInitialize(display, ver, 0, ver, 1)) return false
            val attribs = intArrayOf(
                EGL14.EGL_RENDERABLE_TYPE, 0x40, // EGL_OPENGL_ES3_BIT
                EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_ALPHA_SIZE, 8,
                EGL14.EGL_NONE,
            )
            val cfg = arrayOfNulls<android.opengl.EGLConfig>(1); val num = IntArray(1)
            if (!EGL14.eglChooseConfig(display, attribs, 0, cfg, 0, 1, num, 0) || num[0] == 0) return false
            ctx = EGL14.eglCreateContext(display, cfg[0], EGL14.EGL_NO_CONTEXT, intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL14.EGL_NONE), 0)
            if (ctx == EGL14.EGL_NO_CONTEXT) return false
            surface = EGL14.eglCreateWindowSurface(display, cfg[0], st, intArrayOf(EGL14.EGL_NONE), 0)
            if (surface == EGL14.EGL_NO_SURFACE) return false
            return EGL14.eglMakeCurrent(display, surface, surface, ctx)
        }

        private fun teardown() {
            if (display != EGL14.EGL_NO_DISPLAY) {
                runCatching { GLES30.glFinish() }
                EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
                if (surface != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, surface)
                if (ctx != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(display, ctx)
                // The display stays: PS2 Mode's scene and the rest of the app share it.
                EGL14.eglReleaseThread()
            }
            display = EGL14.EGL_NO_DISPLAY; ctx = EGL14.EGL_NO_CONTEXT; surface = EGL14.EGL_NO_SURFACE
        }
    }
}
