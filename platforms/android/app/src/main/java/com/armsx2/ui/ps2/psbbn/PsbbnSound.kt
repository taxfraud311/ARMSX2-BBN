package com.armsx2.ui.ps2.psbbn

import android.content.Context
import android.media.AudioAttributes
import android.media.SoundPool
import android.util.Log
import com.armsx2.MenuSfx
import com.armsx2.ui.ps2.Ps2Music
import com.armsx2.ui.ps2.Ps2Sound
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.ConcurrentHashMap

/**
 * PSBBN's own sound, from the user's `bn` (the Definitive Project's 5.1.1 build). Its menu sounds are
 * not files: bn carries them in its data segment and sends them to the sound processor at start-up
 * (the function soundinit calls: two banks and eight sequences, at the addresses below):
 *  - an instrument bank (SShd programs + 415 KB of SPU ADPCM) and the eight sequences (SSsq) that
 *    play on it: three long ambient loops and five short jingles;
 *  - an effect bank (SShd with an effect chunk + 177 KB of ADPCM): sndSePlay(n) plays effect n
 *    (5 a step, 7 Enter, 8 Back in the Game Collection).
 * Both formats are the ones PS2 Mode already plays from the BIOS ([Ps2Sound]).
 *
 * The Collection's music is sequence 1, the loop the top menu starts (sndBgmPlay(1)) as it opens;
 * the sound driver's command numbering is not in the files, so that index is read from the order
 * soundinit registers the sequences in.
 */
object PsbbnSound {
    private const val TAG = "Psbbn"

    /** Where soundinit's data lies in bn (virtual addresses), and how long each piece is. */
    private class Piece(val va: Long, val size: Int)

    private val MUSIC_HD = Piece(0x100a0e40, 0x572)
    private val MUSIC_BD = Piece(0x10038a00, 0x67930)
    private val SE_HD = Piece(0x100a0340, 0xae0)
    private val SE_BD = Piece(0x1000d600, 0x2b3f0)

    /** The sequences in the order soundinit registers them (the IOP heap's 0x1000 .. 0x9000). */
    private val SEQUENCES = listOf(
        Piece(0x100a13c0, 0x5d7), Piece(0x100a19c0, 0x4fc), Piece(0x100a1ec0, 0x192), Piece(0x100a2080, 0x133),
        Piece(0x1000d1c0, 0x140), Piece(0x1000d300, 0x140), Piece(0x100a21c0, 0x44c), Piece(0x1000d440, 0x1c0),
    )
    private const val COLLECTION_MUSIC = 1

    /**
     * The music played under the Collection: PSBBN's three long loops (sequences 1, 0 and 6; 1 is the
     * one the top menu starts), or PS2 Mode's own BIOS music. Turned off with PS2 Mode's music switch.
     */
    enum class Music(val sequence: Int?) { MENU(COLLECTION_MUSIC), SECOND(0), THIRD(6), BIOS(null) }
    private const val MUSIC_KEY = "psbbn.music"
    val music = androidx.compose.runtime.mutableStateOf(
        runCatching { Music.valueOf(com.armsx2.runtime.MainActivityRuntime.prefs.getString(MUSIC_KEY, null) ?: "") }.getOrDefault(Music.MENU))

    fun setMusic(m: Music) {
        music.value = m
        com.armsx2.runtime.MainActivityRuntime.prefs.edit().putString(MUSIC_KEY, m.name).apply()
        applyMusic()
    }

    private fun applyMusic() {
        val d = data ?: return
        val key = loadedFrom ?: return
        val seq = music.value.sequence
        Ps2Music.setOverride(if (seq == null) null else Ps2Music.Source("psbbn:$key:$seq") {
            Triple(d.musicHd, d.musicBd, d.sequences[seq])
        })
    }

    private class Data(val musicHd: ByteArray, val musicBd: ByteArray, val seHd: ByteArray, val seBd: ByteArray,
                       val sequences: List<ByteArray>)

    @Volatile private var data: Data? = null
    @Volatile private var loadedFrom: String? = null

    @Volatile private var pool: SoundPool? = null
    private val ids = ConcurrentHashMap<Int, Int>()

    /** Reads the sound out of [bn] once and renders the effects, in the background; music follows. */
    fun load(context: Context, bn: File) {
        val key = bn.absolutePath + ":" + bn.length()
        if (loadedFrom == key) return
        loadedFrom = key
        val app = context.applicationContext
        Thread({
            val d = runCatching { read(bn) }.onFailure { Log.w(TAG, "sound: $bn", it) }.getOrNull()
            if (d == null) {
                Log.w(TAG, "sound: no PSBBN sound in $bn")
                return@Thread
            }
            data = d
            applyMusic()
            runCatching { renderEffects(app, d) }.onFailure { Log.w(TAG, "sound effects", it) }
        }, "psbbn-sound").start()
    }

    /** PS2 Mode's own music again (PSBBN's files gone). */
    fun unload() {
        Ps2Music.setOverride(null)
        data = null
        loadedFrom = null
        pool?.release()
        pool = null
        ids.clear()
    }

    /** Effect [n] of PSBBN's effect bank, as sndSePlay plays it; the app's sound switch and volume apply. */
    fun playSe(n: Int) {
        if (!MenuSfx.enabled.value) return
        val p = pool ?: return
        val id = ids[n] ?: return
        val v = MenuSfx.volumePercent.value.coerceIn(0, 100) / 100f
        p.play(id, v, v, 1, 0, 1f)
    }

    private fun renderEffects(context: Context, d: Data) {
        val last = Ps2Bios32.u32(d.seHd, Ps2Bios32.u32(d.seHd, 0x2C) + 4)
        val mixes = (0..last).mapNotNull { n -> Ps2Sound.mixEffects(d.seHd, d.seBd, intArrayOf(n))?.let { n to it } }
            .filter { Ps2Sound.peak(it.second) > 1e-4f }
        if (mixes.isEmpty()) return
        // One gain for all, so the effects keep their loudness against each other, as on the console.
        val gain = 0.9f / mixes.maxOf { Ps2Sound.peak(it.second) }
        val dir = File(context.cacheDir, "psbbn-sounds").apply { mkdirs() }
        val p = SoundPool.Builder().setMaxStreams(6).setAudioAttributes(
            AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME)
                .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build(),
        ).build()
        val fresh = HashMap<Int, Int>()
        for ((n, mix) in mixes) {
            val f = File(dir, "se$n.wav")
            Ps2Sound.writeWav(f, Ps2Sound.toPcm(mix, gain))
            fresh[n] = p.load(f.absolutePath, 1)
        }
        val old = pool
        pool = p
        ids.clear()
        ids.putAll(fresh)
        old?.release()
        Log.i(TAG, "sound: ${fresh.size} effects, ${d.sequences.size} sequences")
    }

    /** The pieces out of bn's loadable segments, each checked for its bank or sequence mark. */
    private fun read(bn: File): Data? {
        val elf = bn.readBytes()
        val b = ByteBuffer.wrap(elf).order(ByteOrder.LITTLE_ENDIAN)
        if (elf.size < 52 || b.getInt(0) != 0x464c457f) return null
        val phoff = b.getInt(28)
        val phnum = b.getShort(44).toInt() and 0xFFFF
        class Seg(val va: Long, val off: Long, val size: Long)
        val segs = (0 until phnum).mapNotNull { i ->
            val o = phoff + 32 * i
            if (b.getInt(o) != 1) null
            else Seg(b.getInt(o + 8).toLong() and 0xFFFFFFFFL, b.getInt(o + 4).toLong() and 0xFFFFFFFFL,
                b.getInt(o + 16).toLong() and 0xFFFFFFFFL)
        }
        fun piece(p: Piece, mark: String?): ByteArray? {
            val s = segs.firstOrNull { p.va >= it.va && p.va + p.size <= it.va + it.size } ?: return null
            val off = (s.off + p.va - s.va).toInt()
            if (off + p.size > elf.size) return null
            val bytes = elf.copyOfRange(off, off + p.size)
            if (mark != null && String(bytes, 12, 4, Charsets.US_ASCII) != mark) return null
            return bytes
        }
        val musicHd = piece(MUSIC_HD, "SShd") ?: return null
        val seHd = piece(SE_HD, "SShd") ?: return null
        // The banks' headers give their bodies' lengths: a check that these are the bodies meant.
        if (Ps2Bios32.u32(musicHd, 4) != MUSIC_BD.size || Ps2Bios32.u32(seHd, 4) != SE_BD.size) return null
        val musicBd = piece(MUSIC_BD, null) ?: return null
        val seBd = piece(SE_BD, null) ?: return null
        val sequences = SEQUENCES.map { piece(it, "SSsq") ?: return null }
        return Data(musicHd, musicBd, seHd, seBd, sequences)
    }

    private object Ps2Bios32 {
        fun u32(b: ByteArray, o: Int): Int =
            (b[o].toInt() and 0xFF) or ((b[o + 1].toInt() and 0xFF) shl 8) or
                ((b[o + 2].toInt() and 0xFF) shl 16) or ((b[o + 3].toInt() and 0xFF) shl 24)
    }
}
