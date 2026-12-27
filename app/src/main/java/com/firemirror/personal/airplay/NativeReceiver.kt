package com.firemirror.personal.airplay

/**
 * JNI wrapper around the AirPlay receiver ported from RPiPlay / UxPlay
 * (app/src/main/cpp). Callbacks arrive on native threads.
 */
class NativeReceiver private constructor(private var handle: Long) {

    interface Listener {
        /** Annex-B SPS+PPS (H.264) or VPS+SPS+PPS (H.265), sent at stream start and on every format change (rotation). */
        fun onVideoConfig(config: ByteArray, width: Int, height: Int)

        /** Annex-B access unit; for an IDR frame the codec config is prepended. */
        fun onVideoFrame(frame: ByteArray, ptsUs: Long, idr: Boolean)

        /** ct: 2 = ALAC (decoded to PCM natively), 4 = AAC-LC, 8 = AAC-ELD; spf = samples per frame. */
        fun onAudioStart(ct: Int, spf: Int)
        fun onAudioStop()

        /** pcm = true: 16-bit stereo PCM; false: one compressed AAC frame. */
        fun onAudioFrame(data: ByteArray, pcm: Boolean)
        fun onAudioFlush()

        /** AirPlay volume in dB: -30..0, or -144 for mute. */
        fun onVolume(volumeDb: Float)

        fun onMirrorStart()
        fun onMirrorStop()
    }

    /** Starts the RTSP server. Returns the bound port, or -1. */
    fun start(port: Int): Int = nativeStart(handle, port)

    fun stop() = nativeStop(handle)

    /** Drops every connected sender (the remote's Back button). */
    fun disconnectAll() = nativeDisconnectAll(handle)

    fun destroy() {
        if (handle != 0L) {
            nativeDestroy(handle)
            handle = 0L
        }
    }

    companion object {
        init {
            System.loadLibrary("firemirror")
        }

        fun create(
            listener: Listener,
            name: String,
            mac: ByteArray,
            seed: ByteArray,
            airplayTxt: ByteArray,
            raopTxt: ByteArray,
            features: Long,
        ): NativeReceiver? {
            val h = nativeCreate(listener, name, mac, seed, airplayTxt, raopTxt, features)
            return if (h == 0L) null else NativeReceiver(h)
        }

        /** Ed25519 public key for a 32-byte seed (the "pk" TXT value). */
        fun publicKey(seed: ByteArray): ByteArray = nativePublicKey(seed)
            ?: throw IllegalArgumentException("seed must be 32 bytes")

        @JvmStatic
        private external fun nativeCreate(
            listener: Listener, name: String, mac: ByteArray, seed: ByteArray,
            airplayTxt: ByteArray, raopTxt: ByteArray, features: Long,
        ): Long

        @JvmStatic private external fun nativeStart(handle: Long, port: Int): Int
        @JvmStatic private external fun nativeStop(handle: Long)
        @JvmStatic private external fun nativeDisconnectAll(handle: Long)
        @JvmStatic private external fun nativeDestroy(handle: Long)
        @JvmStatic private external fun nativePublicKey(seed: ByteArray): ByteArray?
    }
}
