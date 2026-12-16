package com.armsx2.ui.ps2.psbbn

import android.content.Context
import android.util.Log
import androidx.compose.runtime.Composable
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.rememberCoroutineScope
import androidx.documentfile.provider.DocumentFile
import com.armsx2.runtime.MainActivityRuntime
import com.armsx2.ui.ps2.Ps2Node
import com.armsx2.ui.ps2.Ps2Ui
import com.armsx2.ui.ps2.rememberPs2Picker
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.BufferedInputStream
import java.io.File
import java.io.FilterInputStream
import java.io.IOException
import java.io.InputStream
import java.util.zip.GZIPInputStream

/**
 * Brings the user's own PSBBN files into ARMSX2's data folder (psbbn/), for the frontend to run:
 * from the folder holding the PSBBN Definitive Project's archives, the patch
 * (psbbn-definitive-patch-*.tar.gz) and then, over it, the English language pack
 * (language-pak-*.tar.gz), as the project's installer lays them on the console's drive. Only what
 * the frontend reads is kept: bn's scripts, data and fonts, bn itself (its fonts' key and its menu
 * sounds are in it), and the database partition.
 */
object PsbbnImport {
    private const val TAG = "Psbbn"

    /** Bumped after each import, for the frontend to look for its files again. */
    val generation = mutableIntStateOf(0)

    /** Archive paths (as `./__linux.N/...`) to the folders under psbbn/ they go to. */
    private val WANTED = listOf(
        "./__linux.4/bn/script/" to "opt0/bn/script/",
        "./__linux.4/bn/data/" to "opt0/bn/data/",
        "./__linux.4/bn/fonts/" to "opt0/bn/fonts/",
        "./__linux.4/bn/bn" to "opt0/bn/bn",
        "./__linux.7/" to "opt1/",
    )

    fun target(context: Context): File =
        File(MainActivityRuntime.dataRootOrNull() ?: context.getExternalFilesDir(null)!!.absolutePath, "psbbn")

    class Archives(val patch: DocumentFile?, val language: DocumentFile?)

    fun find(dir: DocumentFile): Archives {
        val files = dir.listFiles().filter { it.isFile && it.name?.endsWith(".tar.gz", true) == true }
        return Archives(
            files.filter { it.name!!.startsWith("psbbn-definitive-patch", true) }.maxByOrNull { it.name!! },
            files.filter { it.name!!.startsWith("language-pak-eng", true) }.maxByOrNull { it.name!! }
                ?: files.filter { it.name!!.startsWith("language-pak", true) }.maxByOrNull { it.name!! },
        )
    }

    /**
     * Extracts [archives] into a staging folder beside psbbn/ and puts it in psbbn/'s place once all
     * went in; [progress] gets the fraction of the archives read. Returns the number of files.
     */
    fun run(context: Context, archives: Archives, progress: (Float) -> Unit): Int {
        val patch = archives.patch ?: throw IOException("No psbbn-definitive-patch archive in that folder")
        val target = target(context)
        val staging = File(target.parentFile, "psbbn.import")
        staging.deleteRecursively()
        staging.mkdirs()
        val list = listOfNotNull(patch, archives.language)
        val total = list.sumOf { it.length().coerceAtLeast(1) }.toFloat()
        var before = 0L
        val written = HashSet<String>()
        for (doc in list) {
            val input = context.contentResolver.openInputStream(doc.uri) ?: throw IOException("Cannot read ${doc.name}")
            val counted = Counting(input) { n -> progress(((before + n) / total).coerceIn(0f, 1f)) }
            counted.use { extract(GZIPInputStream(BufferedInputStream(it, 1 shl 16), 1 shl 16), staging, written) }
            before += doc.length().coerceAtLeast(1)
        }
        if (!File(staging, "opt0/bn/script/game/game.xml").isFile || !File(staging, "opt0/bn/bn").isFile) {
            staging.deleteRecursively()
            throw IOException("These archives do not hold PSBBN's Game Collection")
        }
        target.deleteRecursively()
        if (!staging.renameTo(target)) throw IOException("Cannot move the files into ${target.path}")
        Log.i(TAG, "import: ${written.size} files from ${list.joinToString { it.name.orEmpty() }}")
        return written.size
    }

    /** The tar entries wanted, as files under [out]; later archives' files replace earlier ones'. */
    private fun extract(tar: InputStream, out: File, written: MutableSet<String>) {
        val header = ByteArray(512)
        var longName: String? = null
        var paxPath: String? = null
        while (true) {
            if (!readFully(tar, header)) return
            if (header.all { it.toInt() == 0 }) return
            val type = header[156].toInt().toChar()
            val size = octal(header, 124, 12)
            val padded = (size + 511) / 512 * 512
            var name = longName ?: paxPath ?: run {
                val n = cString(header, 0, 100)
                val prefix = if (String(header, 257, 5, Charsets.US_ASCII) == "ustar") cString(header, 345, 155) else ""
                if (prefix.isEmpty()) n else "$prefix/$n"
            }
            longName = null
            paxPath = null
            when (type) {
                'L' -> { longName = cString(readBytes(tar, size.toInt()), 0, size.toInt()); skip(tar, padded - size); continue }
                'x' -> {
                    val pax = String(readBytes(tar, size.toInt()), Charsets.UTF_8)
                    paxPath = Regex("""\d+ path=([^\n]*)\n""").find(pax)?.groupValues?.get(1)
                    skip(tar, padded - size)
                    continue
                }
            }
            if (!name.startsWith("./")) name = "./$name"
            val dest = if (type == '0' || type == '\u0000') destination(name) else null
            if (dest == null) { skip(tar, padded); continue }
            val f = File(out, dest)
            f.parentFile?.mkdirs()
            f.outputStream().buffered(1 shl 16).use { o ->
                var left = size
                val buf = ByteArray(1 shl 16)
                while (left > 0) {
                    val r = tar.read(buf, 0, minOf(buf.size.toLong(), left).toInt())
                    if (r < 0) throw IOException("Archive ends inside $name")
                    o.write(buf, 0, r)
                    left -= r
                }
            }
            skip(tar, padded - size)
            written += dest
        }
    }

    private fun destination(name: String): String? {
        for ((from, to) in WANTED) {
            if (from.endsWith("/")) { if (name.startsWith(from) && name.length > from.length) return to + name.substring(from.length) }
            else if (name == from) return to
        }
        return null
    }

    private fun octal(b: ByteArray, off: Int, len: Int): Long {
        if (b[off].toInt() and 0x80 != 0) {
            // GNU base-256 for large sizes.
            var v = 0L
            for (i in off + 1 until off + len) v = (v shl 8) or (b[i].toLong() and 0xFF)
            return v
        }
        var v = 0L
        for (i in off until off + len) {
            val c = b[i].toInt()
            if (c == 0 || c == ' '.code) { if (v > 0) break else continue }
            v = v * 8 + (c - '0'.code)
        }
        return v
    }

    private fun cString(b: ByteArray, off: Int, len: Int): String {
        var end = off
        while (end < off + len && b[end].toInt() != 0) end++
        return String(b, off, end - off, Charsets.UTF_8)
    }

    private fun readFully(i: InputStream, b: ByteArray): Boolean {
        var n = 0
        while (n < b.size) {
            val r = i.read(b, n, b.size - n)
            if (r < 0) return false
            n += r
        }
        return true
    }

    private fun readBytes(i: InputStream, n: Int): ByteArray = ByteArray(n).also { if (!readFully(i, it)) throw IOException("Archive ends early") }

    private fun skip(i: InputStream, n: Long) {
        var left = n
        val buf = ByteArray(8192)
        while (left > 0) {
            val r = i.read(buf, 0, minOf(buf.size.toLong(), left).toInt())
            if (r < 0) return
            left -= r
        }
    }

    private class Counting(input: InputStream, val onRead: (Long) -> Unit) : FilterInputStream(input) {
        private var n = 0L
        private var told = 0L
        override fun read(): Int = super.read().also { if (it >= 0) count(1) }
        override fun read(b: ByteArray, off: Int, len: Int): Int = super.read(b, off, len).also { if (it > 0) count(it.toLong()) }
        private fun count(k: Long) {
            n += k
            if (n - told >= 1 shl 20) { told = n; onRead(n) }
        }
    }
}

/**
 * "Import PSBBN files" for the Browser's Settings tab: the folder with the PSBBN Definitive
 * Project's archives, chosen in PS2 Mode's own file browser, read into ARMSX2's data folder.
 */
@Composable
fun psbbnImportNode(): Ps2Node {
    val controller = Ps2Ui.controller
    val context = androidx.compose.ui.platform.LocalContext.current.applicationContext
    val picker = rememberPs2Picker()
    val scope = rememberCoroutineScope()
    val title = "Import PSBBN files"
    return Ps2Node.Action(
        "psbbn.import", title,
        description = "Choose the folder with the PSBBN Definitive Project's archives " +
            "(psbbn-definitive-patch-*.tar.gz and language-pak-eng-*.tar.gz). PS2 Mode then opens on PSBBN's Game Collection.",
        subNow = { if (PsbbnFrontend.ready.value) "PSBBN Game Collection in use" else "Not imported" },
    ) {
        picker.folder(title) { dir ->
            val found = PsbbnImport.find(dir)
            if (found.patch == null) {
                controller.tell("No psbbn-definitive-patch-*.tar.gz in that folder.")
                return@folder
            }
            val p = controller.startProgress(title)
            val wasRunning = PsbbnFrontend.ready.value
            scope.launch {
                val result = withContext(Dispatchers.IO) {
                    runCatching { PsbbnImport.run(context, found) { f -> scope.launch { p.fraction = f } } }
                }
                controller.finish(p)
                result.onSuccess { n ->
                    PsbbnImport.generation.intValue++
                    val lang = if (found.language == null) "\nNo English language pack was found, so the menus are in Japanese." else ""
                    val restart = if (wasRunning) "\nRestart ARMSX2 to use the new files." else ""
                    controller.tell("PSBBN files imported ($n files).$lang$restart", error = false)
                }.onFailure {
                    Log.w("Psbbn", "import", it)
                    controller.tell("Import failed: ${it.message}")
                }
            }
        }
    }
}

/**
 * Browser > Settings > "PSBBN music": which music plays under the Collection. Only once PSBBN's files
 * are imported (the music is read out of them).
 */
@androidx.compose.runtime.Composable
fun psbbnMusicNode(): Ps2Node? {
    val context = androidx.compose.ui.platform.LocalContext.current.applicationContext
    // Looked for again after an import.
    val gen = PsbbnImport.generation.intValue
    val root = androidx.compose.runtime.remember(gen) { PsbbnFrontend.assetRoot(context) }
    if (root == null) return null
    val labels = listOf("PSBBN menu", "PSBBN track 2", "PSBBN track 3", "PS2 BIOS music")
    val all = PsbbnSound.Music.values()
    return Ps2Node.Setting(
        key = "psbbn.music", title = "PSBBN music",
        editor = com.armsx2.ui.ps2.Ps2Editor.Choice(labels, { PsbbnSound.music.value.ordinal }) { i -> PsbbnSound.setMusic(all[i]) },
        value = { labels[PsbbnSound.music.value.ordinal] },
        description = "The music under the Game Collection: PSBBN's own three tracks, or PS2 Mode's BIOS music. PS2 Mode's music switch and volume apply.",
    )
}
