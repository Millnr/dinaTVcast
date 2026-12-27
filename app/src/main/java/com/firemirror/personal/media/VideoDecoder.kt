package com.firemirror.personal.media

import android.media.MediaCodec
import android.media.MediaFormat
import android.os.Build
import android.util.Log
import android.view.Surface
import java.util.ArrayDeque
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

/**
 * Decodes the mirrored H.264 or H.265 stream with MediaCodec straight onto a Surface.
 *
 * Low latency: every decoded frame is rendered immediately (no PTS scheduling).
 * Frames since the last IDR are kept (bounded), so a Surface that appears late
 * (the activity is started after the session began) or is recreated still gets
 * a picture without waiting for the sender's next IDR, which iOS sends rarely.
 * A new codec config (rotation, resolution change) reconfigures the decoder.
 */
class VideoDecoder(private val onVideoSize: (width: Int, height: Int) -> Unit) {

    /** MediaCodec type and its codec-specific data buffers (csd-0, csd-1). */
    class CodecConfig(val mime: String, val csd: List<ByteArray>) {
        fun sameAs(other: CodecConfig) = mime == other.mime && csd.size == other.csd.size &&
            csd.indices.all { csd[it].contentEquals(other.csd[it]) }
    }

    private sealed class Item {
        class Config(val codec: CodecConfig, val width: Int, val height: Int) : Item()
        class Frame(val data: ByteArray, val ptsUs: Long, val idr: Boolean) : Item()
        class SetSurface(val surface: Surface?, val done: CountDownLatch) : Item()
        object Reset : Item()
        object Quit : Item()
    }

    private val queue = LinkedBlockingQueue<Item>()
    private val thread = Thread(::run, "video-decoder")

    // decoder thread state
    private var codec: MediaCodec? = null
    private var surface: Surface? = null
    private var config: Item.Config? = null
    private val gop = ArrayDeque<Item.Frame>()
    private var gopBytes = 0L
    private var needIdr = true
    private var lastWidth = 0
    private var lastHeight = 0
    private val bufferInfo = MediaCodec.BufferInfo()

    @Volatile var framesRendered = 0L
        private set

    init {
        thread.start()
    }

    fun submitConfig(annexB: ByteArray, width: Int, height: Int) {
        val codec = parseConfig(annexB)
        if (codec == null) {
            Log.w(TAG, "incomplete codec config ignored")
            return
        }
        queue.offer(Item.Config(codec, width, height))
    }

    fun submitFrame(annexB: ByteArray, ptsUs: Long, idr: Boolean) {
        if (queue.size > MAX_QUEUED_FRAMES && !idr) {
            // decoder is far behind: skipping a non-IDR frame corrupts the picture
            // until the next IDR, so ask for a clean restart from the cache instead
            Log.w(TAG, "decoder queue overflow (${queue.size}), dropping frame")
            return
        }
        queue.offer(Item.Frame(annexB, ptsUs, idr))
    }

    /** Blocks until the decoder no longer uses the previous surface. */
    fun setSurface(surface: Surface?) {
        val done = CountDownLatch(1)
        queue.offer(Item.SetSurface(surface, done))
        done.await(2, TimeUnit.SECONDS)
    }

    /** Session ended: drop state, keep the thread. */
    fun reset() {
        queue.offer(Item.Reset)
    }

    fun release() {
        queue.clear()
        queue.offer(Item.Quit)
        thread.join(2000)
    }

    private fun run() {
        try {
            while (true) {
                val item = queue.poll(10, TimeUnit.MILLISECONDS)
                when (item) {
                    null -> drainOutput()
                    is Item.Quit -> break
                    is Item.Reset -> {
                        releaseCodec()
                        config = null
                        clearGop()
                        lastWidth = 0
                        lastHeight = 0
                    }
                    is Item.SetSurface -> {
                        if (item.surface !== surface) {
                            releaseCodec()
                            surface = item.surface
                            item.done.countDown()
                            if (surface != null) startCodecAndReplay()
                        } else {
                            item.done.countDown()
                        }
                    }
                    is Item.Config -> handleConfig(item)
                    is Item.Frame -> handleFrame(item)
                }
            }
        } catch (e: InterruptedException) {
            // exit
        } finally {
            releaseCodec()
        }
    }

    private fun handleConfig(item: Item.Config) {
        val old = config
        val changed = old == null || !old.codec.sameAs(item.codec)
        config = item
        if (changed) {
            Log.i(TAG, "new stream format ${item.codec.mime} ${item.width}x${item.height}, reconfiguring decoder")
            clearGop()
            releaseCodec()
            if (surface != null) startCodec()
        }
    }

    private fun handleFrame(frame: Item.Frame) {
        if (frame.idr) clearGop()
        if (gopBytes + frame.data.size > MAX_GOP_BYTES || gop.size >= MAX_GOP_FRAMES) {
            // too long since the last IDR to replay; a late surface waits for the next IDR
            clearGop()
        } else if (!gop.isEmpty() || frame.idr) {
            gop.addLast(frame)
            gopBytes += frame.data.size
        }
        if (codec == null && surface != null && config != null) startCodec()
        if (codec != null) queueToCodec(frame)
        drainOutput()
    }

    private fun clearGop() {
        gop.clear()
        gopBytes = 0
    }

    private fun startCodecAndReplay() {
        if (config == null) return
        startCodec()
        if (codec == null) return
        for (f in gop) {
            queueToCodec(f)
            drainOutput()
        }
    }

    private fun startCodec() {
        val cfg = config ?: return
        val s = surface ?: return
        val width = if (cfg.width in 16..4096) cfg.width else 1920
        val height = if (cfg.height in 16..4096) cfg.height else 1080
        val c = try {
            MediaCodec.createDecoderByType(cfg.codec.mime)
        } catch (e: Exception) {
            Log.e(TAG, "no decoder for ${cfg.codec.mime}", e)
            return
        }
        val configured = configure(c, buildFormat(cfg, width, height, lowLatency = true), s) ||
            configure(c, buildFormat(cfg, width, height, lowLatency = false), s)
        if (!configured) {
            c.release()
            return
        }
        try {
            c.start()
        } catch (e: Exception) {
            Log.e(TAG, "decoder start failed", e)
            c.release()
            return
        }
        codec = c
        needIdr = true
        Log.i(TAG, "decoder ${c.name} started for ${width}x$height")
    }

    private fun configure(c: MediaCodec, format: MediaFormat, s: Surface): Boolean = try {
        c.configure(format, s, null, 0)
        true
    } catch (e: Exception) {
        Log.w(TAG, "configure failed with $format", e)
        try { c.reset() } catch (_: Exception) {}
        false
    }

    private fun buildFormat(cfg: Item.Config, width: Int, height: Int, lowLatency: Boolean): MediaFormat =
        MediaFormat.createVideoFormat(cfg.codec.mime, width, height).apply {
            cfg.codec.csd.forEachIndexed { i, data -> setByteBuffer("csd-$i", java.nio.ByteBuffer.wrap(data)) }
            setInteger(MediaFormat.KEY_MAX_WIDTH, maxOf(width, 1920))
            setInteger(MediaFormat.KEY_MAX_HEIGHT, maxOf(height, 1920))
            setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 2 * 1024 * 1024)
            if (lowLatency) {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                }
                setInteger(MediaFormat.KEY_PRIORITY, 0) // realtime
                setInteger("vendor.low-latency.enable", 1)
            }
        }

    private fun queueToCodec(frame: Item.Frame) {
        val c = codec ?: return
        if (needIdr && !frame.idr) return
        needIdr = false
        val deadline = System.nanoTime() + INPUT_WAIT_NS
        while (true) {
            val index = try {
                c.dequeueInputBuffer(5_000)
            } catch (e: IllegalStateException) {
                onCodecError(e)
                return
            }
            if (index >= 0) {
                val buf = c.getInputBuffer(index) ?: return
                buf.clear()
                if (frame.data.size > buf.capacity()) {
                    Log.w(TAG, "frame of ${frame.data.size} bytes larger than input buffer")
                    c.queueInputBuffer(index, 0, 0, frame.ptsUs, 0)
                    needIdr = true
                    return
                }
                buf.put(frame.data)
                c.queueInputBuffer(index, 0, frame.data.size, frame.ptsUs, 0)
                return
            }
            drainOutput()
            if (System.nanoTime() > deadline) {
                Log.w(TAG, "decoder input stalled, dropping frame")
                needIdr = true
                return
            }
        }
    }

    private fun drainOutput() {
        val c = codec ?: return
        while (true) {
            val index = try {
                c.dequeueOutputBuffer(bufferInfo, 0)
            } catch (e: IllegalStateException) {
                onCodecError(e)
                return
            }
            when {
                index >= 0 -> {
                    // render now: lowest latency, the sender already paces the frames
                    c.releaseOutputBuffer(index, bufferInfo.size > 0)
                    framesRendered++
                }
                index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> reportSize(c.outputFormat)
                else -> return
            }
        }
    }

    private fun reportSize(format: MediaFormat) {
        var w = format.getInteger(MediaFormat.KEY_WIDTH)
        var h = format.getInteger(MediaFormat.KEY_HEIGHT)
        if (format.containsKey("crop-left") && format.containsKey("crop-right")) {
            w = format.getInteger("crop-right") - format.getInteger("crop-left") + 1
        }
        if (format.containsKey("crop-top") && format.containsKey("crop-bottom")) {
            h = format.getInteger("crop-bottom") - format.getInteger("crop-top") + 1
        }
        if (w != lastWidth || h != lastHeight) {
            lastWidth = w
            lastHeight = h
            Log.i(TAG, "video size $w x $h")
            onVideoSize(w, h)
        }
    }

    private fun onCodecError(e: Exception) {
        Log.e(TAG, "decoder error, restarting at the next IDR", e)
        releaseCodec()
        if (surface != null && config != null) startCodec()
    }

    private fun releaseCodec() {
        codec?.let {
            try { it.stop() } catch (_: Exception) {}
            try { it.release() } catch (_: Exception) {}
        }
        codec = null
        needIdr = true
    }

    companion object {
        private const val TAG = "FireMirrorVideo"
        const val MIME_H264 = "video/avc"
        const val MIME_H265 = "video/hevc"
        private const val MAX_QUEUED_FRAMES = 240
        private const val MAX_GOP_FRAMES = 900
        private const val MAX_GOP_BYTES = 48L * 1024 * 1024
        private const val INPUT_WAIT_NS = 500_000_000L

        /**
         * H.264: SPS in csd-0, PPS in csd-1. H.265: VPS + SPS + PPS together in csd-0, as MediaCodec
         * expects. An H.265 config starts with a VPS (type 32), which no H.264 SPS header looks like.
         */
        fun parseConfig(annexB: ByteArray): CodecConfig? {
            val nals = splitAnnexB(annexB)
            fun h264(type: Int) = nals.firstOrNull { (it[0].toInt() and 0x1F) == type }
            fun h265(type: Int) = nals.firstOrNull { ((it[0].toInt() shr 1) and 0x3F) == type }
            if (nals.isNotEmpty() && ((nals[0][0].toInt() shr 1) and 0x3F) == 32) {
                val vps = h265(32) ?: return null
                val sps = h265(33) ?: return null
                val pps = h265(34) ?: return null
                return CodecConfig(MIME_H265, listOf(withStartCode(vps) + withStartCode(sps) + withStartCode(pps)))
            }
            val sps = h264(7) ?: return null
            val pps = h264(8) ?: return null
            return CodecConfig(MIME_H264, listOf(withStartCode(sps), withStartCode(pps)))
        }

        /** NAL units of an Annex-B buffer, without start codes. */
        fun splitAnnexB(data: ByteArray): List<ByteArray> {
            val starts = ArrayList<Pair<Int, Int>>() // (start code position, payload position)
            var i = 0
            while (i + 3 <= data.size) {
                if (data[i].toInt() == 0 && data[i + 1].toInt() == 0) {
                    if (data[i + 2].toInt() == 1) {
                        starts.add(i to i + 3); i += 3; continue
                    }
                    if (i + 4 <= data.size && data[i + 2].toInt() == 0 && data[i + 3].toInt() == 1) {
                        starts.add(i to i + 4); i += 4; continue
                    }
                }
                i++
            }
            val nals = ArrayList<ByteArray>()
            for (k in starts.indices) {
                val begin = starts[k].second
                val end = if (k + 1 < starts.size) starts[k + 1].first else data.size
                if (end > begin) nals.add(data.copyOfRange(begin, end))
            }
            return nals
        }

        fun withStartCode(nal: ByteArray): ByteArray = byteArrayOf(0, 0, 0, 1) + nal
    }
}
