package com.armsx2.ui.ps2.psbbn

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.drawable.BitmapDrawable
import android.opengl.GLSurfaceView
import android.os.Handler
import android.os.Looper
import android.util.Log
import androidx.compose.runtime.Composable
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
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10

/**
 * The PSBBN engine (libpsbbn): the Game Collection of the PlayStation BB Navigator, run from the
 * user's own PSBBN files, as PS2 Mode's main menu.
 */
internal object PsbbnNative {
    val loaded: Boolean = runCatching { System.loadLibrary("psbbn") }
        .onFailure { Log.w(PsbbnFrontend.TAG, "libpsbbn", it) }.isSuccess

    @JvmStatic external fun start(root: String): Boolean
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

    /** The engine is running the user's PSBBN files. */
    val ready = mutableStateOf(false)

    /** The PS2 Mode session ([Ps2Mode.bootCount]) whose boot has finished: the Collection shows after it. */
    val bootedSession = mutableIntStateOf(-1)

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
        PsbbnNative.press(bits)
    }

    /** The Browser as the main menu opens it, on its memory cards (and the discs beside them). */
    internal fun openBrowser() {
        val node = Ps2Ui.controller.roots.getOrNull(0) ?: return
        Ps2Ui.browserTab = 1
        Ps2Ui.controller.open(node, false)
    }

    internal fun openSystemConfig() {
        val node = Ps2Ui.controller.roots.getOrNull(1) ?: return
        Ps2Ui.controller.open(node, false)
    }

    internal fun launch(game: GameInfo) {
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
        LaunchedEffect(root) { ready.value = withContext(Dispatchers.Default) { PsbbnNative.start(root.absolutePath) } }
        if (!ready.value) return
        launcher = { game -> home.launch(game) }
        val all = home.state.value.allGames
        LaunchedEffect(all) { syncGames(context, all) }
        val c = Ps2Ui.controller
        val showing = bootedSession.intValue == Ps2Mode.bootCount.intValue && c.levels.isEmpty() && c.dialog == null &&
            c.options == null && c.editing == null && c.progress == null && !Ps2Ui.panelOpen() && !Ps2InGame.open.value
        if (covering != showing) Log.i(TAG, "Collection ${if (showing) "shown" else "hidden"}")
        covering = showing
        // Back from the Browser or System Configuration: the engine is told, and its clock starts again from now.
        LaunchedEffect(showing) {
            if (showing) {
                PsbbnNative.returned()
                // The Collection has music of its own (PSBBN's, through PS2 Mode's player), back from a game too.
                com.armsx2.ui.ps2.Ps2Music.play(com.armsx2.ui.ps2.Ps2Music.Theme.MENU)
            }
        }
        DisposableEffect(Unit) { onDispose { covering = false } }
        if (!showing) return
        val lifecycle = LocalLifecycleOwner.current.lifecycle
        AndroidView(
            factory = { ctx -> PsbbnView(ctx) },
            modifier = Modifier,
        ) { view ->
            view.observe(lifecycle)
        }
    }
}

/** The engine's frames: a GLES 3 surface the engine draws into, 60 times a second. */
internal class PsbbnView(context: Context) : GLSurfaceView(context) {
    private var observed: Lifecycle? = null
    private val observer = LifecycleEventObserver { _, e ->
        when (e) {
            Lifecycle.Event.ON_PAUSE -> { Log.d("Psbbn", "view pause"); onPause() }
            Lifecycle.Event.ON_RESUME -> { Log.d("Psbbn", "view resume"); onResume() }
            else -> {}
        }
    }

    init {
        // Above PS2 Mode's own TextureView (part of the window): a SurfaceView is behind the window otherwise.
        setZOrderMediaOverlay(true)
        setEGLContextClientVersion(3)
        setEGLConfigChooser(8, 8, 8, 8, 0, 0)
        preserveEGLContextOnPause = false
        setRenderer(object : Renderer {
            private var w = 0
            private var h = 0
            private var drawn = 0
            override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) { Log.d("Psbbn", "surface created"); PsbbnNative.surfaceCreated() }
            override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) { Log.d("Psbbn", "surface ${width}x$height"); w = width; h = height }
            override fun onDrawFrame(gl: GL10?) { if (drawn++ == 0) Log.d("Psbbn", "first frame"); PsbbnNative.frame(w, h) }
        })
        renderMode = RENDERMODE_CONTINUOUSLY
    }

    fun observe(lifecycle: Lifecycle) {
        if (observed === lifecycle) return
        observed?.removeObserver(observer)
        observed = lifecycle
        lifecycle.addObserver(observer)
    }

    override fun onDetachedFromWindow() {
        observed?.removeObserver(observer)
        observed = null
        super.onDetachedFromWindow()
    }
}
