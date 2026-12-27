package com.firemirror.personal.media

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Build
import android.util.Log
import com.firemirror.personal.airplay.AirPlayConfig
import java.nio.ByteBuffer
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import kotlin.math.pow

/**
 * Plays the RAOP audio stream through AudioTrack.
 *  - AAC-ELD (screen mirroring, ct 8) and AAC-LC (ct 4): decoded with MediaCodec.
 *  - ALAC (ct 2): already decoded to PCM by the native layer.
 */
class AudioPlayer {

    private sealed class Item {
        class Start(val ct: Int, val spf: Int) : Item()
        class Data(val bytes: ByteArray, val pcm: Boolean) : Item()
        object Flush : Item()
        object Stop : Item()
        object Quit : Item()
    }

    private val queue = LinkedBlockingQueue<Item>()
    private val thread = Thread(::run, "audio-player")

    private var codec: MediaCodec? = null
    private var track: AudioTrack? = null
    private var pcmBuffer = ByteArray(0)
    private val bufferInfo = MediaCodec.BufferInfo()
    @Volatile private var gain = 1.0f

    init {
        thread.start()
    }

    fun start(ct: Int, spf: Int) { queue.offer(Item.Start(ct, spf)) }

    fun submit(data: ByteArray, pcm: Boolean) {
        if (queue.size > MAX_QUEUED) {
            queue.poll() // fall behind: drop the oldest packet rather than add latency
        }
        queue.offer(Item.Data(data, pcm))
    }

    fun flush() {
        queue.removeIf { it is Item.Data }
        queue.offer(Item.Flush)
    }

    fun stop() {
        queue.removeIf { it is Item.Data }
        queue.offer(Item.Stop)
    }

    fun release() {
        queue.clear()
        queue.offer(Item.Quit)
        thread.join(2000)
    }

    /** AirPlay volume: -144 = mute, otherwise -30 (quiet) .. 0 (full) dB. */
    fun setVolumeDb(db: Float) {
        gain = volumeDbToGain(db)
        track?.setVolume(gain)
    }

    private fun run() {
        try {
            while (true) {
                when (val item = queue.poll(20, TimeUnit.MILLISECONDS)) {
                    null -> drainCodec()
                    is Item.Quit -> break
                    is Item.Start -> open(item.ct, item.spf)
                    is Item.Data -> play(item)
                    is Item.Flush -> {
                        try { codec?.flush() } catch (_: Exception) {}
                        track?.let { it.pause(); it.flush(); it.play() }
                    }
                    is Item.Stop -> close()
                }
            }
        } catch (e: InterruptedException) {
            // exit
        } finally {
            close()
        }
    }

    private fun open(ct: Int, spf: Int) {
        close()
        Log.i(TAG, "audio stream ct=$ct spf=$spf")
        val rate = AirPlayConfig.AUDIO_SAMPLE_RATE
        val minBuf = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT)
        track = AudioTrack.Builder()
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                    .build(),
            )
            .setAudioFormat(
                AudioFormat.Builder()
                    .setSampleRate(rate)
                    .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                    .build(),
            )
            .setBufferSizeInBytes(maxOf(minBuf * 2, 4 * 4096))
            .setTransferMode(AudioTrack.MODE_STREAM)
            .apply {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
                }
            }
            .build()
            .also {
                it.setVolume(gain)
                it.play()
            }

        val asc = when (ct) {
            AirPlayConfig.AUDIO_CT_AAC_ELD -> AAC_ELD_44100_STEREO_ASC
            AirPlayConfig.AUDIO_CT_AAC_LC -> AAC_LC_44100_STEREO_ASC
            else -> null
        } ?: return
        val profile = if (ct == AirPlayConfig.AUDIO_CT_AAC_ELD) {
            MediaCodecInfo.CodecProfileLevel.AACObjectELD
        } else {
            MediaCodecInfo.CodecProfileLevel.AACObjectLC
        }
        try {
            val format = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, rate, AirPlayConfig.AUDIO_CHANNELS).apply {
                setInteger(MediaFormat.KEY_AAC_PROFILE, profile)
                setInteger(MediaFormat.KEY_IS_ADTS, 0)
                setByteBuffer("csd-0", ByteBuffer.wrap(asc))
            }
            codec = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_AUDIO_AAC).also {
                it.configure(format, null, null, 0)
                it.start()
                Log.i(TAG, "AAC decoder ${it.name} started (profile $profile)")
            }
        } catch (e: Exception) {
            Log.e(TAG, "cannot start AAC decoder", e)
            codec = null
        }
    }

    private fun play(item: Item.Data) {
        val t = track ?: return
        if (item.pcm) {
            t.write(item.bytes, 0, item.bytes.size)
            return
        }
        val c = codec ?: return
        try {
            val index = c.dequeueInputBuffer(10_000)
            if (index >= 0) {
                val buf = c.getInputBuffer(index)
                if (buf != null && item.bytes.size <= buf.capacity()) {
                    buf.clear()
                    buf.put(item.bytes)
                    c.queueInputBuffer(index, 0, item.bytes.size, 0, 0)
                } else {
                    c.queueInputBuffer(index, 0, 0, 0, 0)
                }
            }
            drainCodec()
        } catch (e: Exception) {
            Log.w(TAG, "AAC decode error", e)
            try { c.flush() } catch (_: Exception) {}
        }
    }

    private fun drainCodec() {
        val c = codec ?: return
        val t = track ?: return
        while (true) {
            val index = try {
                c.dequeueOutputBuffer(bufferInfo, 0)
            } catch (e: IllegalStateException) {
                return
            }
            if (index < 0) return
            val out = c.getOutputBuffer(index)
            if (out != null && bufferInfo.size > 0) {
                if (pcmBuffer.size < bufferInfo.size) pcmBuffer = ByteArray(bufferInfo.size)
                out.position(bufferInfo.offset)
                out.get(pcmBuffer, 0, bufferInfo.size)
                t.write(pcmBuffer, 0, bufferInfo.size)
            }
            c.releaseOutputBuffer(index, false)
        }
    }

    private fun close() {
        codec?.let {
            try { it.stop() } catch (_: Exception) {}
            try { it.release() } catch (_: Exception) {}
        }
        codec = null
        track?.let {
            try { it.stop() } catch (_: Exception) {}
            it.release()
        }
        track = null
    }

    companion object {
        private const val TAG = "FireMirrorAudio"
        private const val MAX_QUEUED = 50

        /** AudioSpecificConfig: AAC-ELD (39), 44.1 kHz, stereo, 480 samples/frame (as UxPlay: f8e85000). */
        val AAC_ELD_44100_STEREO_ASC = byteArrayOf(0xF8.toByte(), 0xE8.toByte(), 0x50, 0x00)

        /** AudioSpecificConfig: AAC-LC (2), 44.1 kHz, stereo. */
        val AAC_LC_44100_STEREO_ASC = byteArrayOf(0x12, 0x10)

        fun volumeDbToGain(db: Float): Float = when {
            db < -30f -> 0f // -144 = mute
            db >= 0f -> 1f
            else -> 10.0.pow(db / 20.0).toFloat()
        }
    }
}
