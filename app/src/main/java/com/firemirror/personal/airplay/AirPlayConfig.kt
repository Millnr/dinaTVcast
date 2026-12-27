package com.firemirror.personal.airplay

/**
 * Everything the receiver advertises about itself.
 *
 * TXT record values are taken from UxPlay (lib/dnssdint.h, lib/global.h and the
 * feature bits set in uxplay.cpp), which iOS / iPadOS senders accept today.
 * The native RTSP handlers (app/src/main/cpp/airplay/dnssdint.h, global.h) use the
 * same model, version and "pi" values; keep both sides in sync.
 */
object AirPlayConfig {

    /** Name shown in Screen Mirroring on the iPhone / iPad (not the Fire TV device name). */
    const val RECEIVER_NAME = "Fire TV Mirror"

    /** RTSP/HTTP port of the AirPlay service (both _airplay._tcp and _raop._tcp point to it). */
    const val AIRPLAY_PORT = 7000

    const val SERVICE_TYPE_AIRPLAY = "_airplay._tcp"
    const val SERVICE_TYPE_RAOP = "_raop._tcp"

    const val MODEL = "AppleTV3,2"
    const val SOURCE_VERSION = "220.68"
    const val PI = "2e388006-13ba-4041-9a67-25dd4a43d536"
    const val VV = "2"
    const val STATUS_FLAGS = "0x4"

    /**
     * AirPlay feature bits, as set by UxPlay (uxplay.cpp, register_dnssd features):
     * 1 photo, 2 FairPlay video, 5 slideshow, 6, 7 screen mirroring, 9 audio, 10,
     * 11 audio redundancy, 12 FairPlay secure auth, 13 photo preloading, 14 FairPlay auth,
     * 15 artwork, 16 progress, 17 text metadata, 18-21 audio formats 1-4,
     * 22 FairPlay authentication, 25, 27 legacy pairing, 28, 30 RAOP,
     * 42 screen multi codec (UxPlay option -h265): newer iPhones mirror in H.265.
     * Video (bit 0) and HLS (bit 4) are off: this is a mirroring receiver.
     */
    val FEATURE_BITS: List<Int> = listOf(
        1, 2, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 25, 27, 28, 30, 42,
    )

    val FEATURES: Long = FEATURE_BITS.fold(0L) { acc, bit -> acc or (1L shl bit) }

    /** "0x5A7FFEE6,0x400": low 32 bits, high 32 bits. */
    val FEATURES_STRING: String =
        "0x%X,0x%X".format(FEATURES and 0xFFFFFFFFL, (FEATURES ushr 32) and 0xFFFFFFFFL)

    /** Mirroring / audio stream types used in SETUP. */
    const val STREAM_TYPE_AUDIO = 96
    const val STREAM_TYPE_MIRROR = 110

    /** RAOP "ct" values in an audio SETUP. */
    const val AUDIO_CT_ALAC = 2
    const val AUDIO_CT_AAC_LC = 4
    const val AUDIO_CT_AAC_ELD = 8

    const val AUDIO_SAMPLE_RATE = 44100
    const val AUDIO_CHANNELS = 2

    /** "AA:BB:CC:DD:EE:FF" (the "deviceid" TXT value). */
    fun deviceId(mac: ByteArray): String {
        require(mac.size == 6) { "MAC must be 6 bytes" }
        return mac.joinToString(":") { "%02X".format(it.toInt() and 0xFF) }
    }

    /** RAOP service instance name: "AABBCCDDEEFF@Fire TV Mirror". */
    fun raopServiceName(mac: ByteArray, name: String = RECEIVER_NAME): String {
        require(mac.size == 6) { "MAC must be 6 bytes" }
        return mac.joinToString("") { "%02X".format(it.toInt() and 0xFF) } + "@" + name
    }

    fun hex(bytes: ByteArray): String = bytes.joinToString("") { "%02x".format(it.toInt() and 0xFF) }

    /** TXT record of _airplay._tcp, in the order UxPlay registers it. */
    fun airplayTxt(mac: ByteArray, publicKey: ByteArray): List<Pair<String, String>> {
        require(publicKey.size == 32) { "Ed25519 public key must be 32 bytes" }
        return listOf(
            "deviceid" to deviceId(mac),
            "features" to FEATURES_STRING,
            "pw" to "false",
            "flags" to STATUS_FLAGS,
            "model" to MODEL,
            "pk" to hex(publicKey),
            "pi" to PI,
            "srcvers" to SOURCE_VERSION,
            "vv" to VV,
        )
    }

    /** TXT record of _raop._tcp (AirTunes audio), in the order UxPlay registers it. */
    fun raopTxt(publicKey: ByteArray): List<Pair<String, String>> {
        require(publicKey.size == 32) { "Ed25519 public key must be 32 bytes" }
        return listOf(
            "ch" to "2",
            "cn" to "0,1,2,3",
            "da" to "true",
            "et" to "0,3,5",
            "vv" to VV,
            "ft" to FEATURES_STRING,
            "am" to MODEL,
            "md" to "0,1,2",
            "rhd" to "5.6.0.0",
            "pw" to "false",
            "sf" to STATUS_FLAGS,
            "sr" to "44100",
            "ss" to "16",
            "sv" to "false",
            "tp" to "UDP",
            "txtvers" to "1",
            "vs" to SOURCE_VERSION,
            "vn" to "65537",
            "pk" to hex(publicKey),
        )
    }
}
