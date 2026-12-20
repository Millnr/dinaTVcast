package com.firemirror.personal.media

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Test

class MediaHelpersTest {

    @Test
    fun splitsMixedStartCodes() {
        val data = byteArrayOf(0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 0x65, 9)
        val nals = VideoDecoder.splitAnnexB(data)
        assertEquals(3, nals.size)
        assertArrayEquals(byteArrayOf(0x67, 1, 2), nals[0])
        assertArrayEquals(byteArrayOf(0x68, 3), nals[1])
        assertArrayEquals(byteArrayOf(0x65, 9), nals[2])
    }

    @Test
    fun noStartCodeGivesNothing() {
        assertEquals(0, VideoDecoder.splitAnnexB(byteArrayOf(1, 2, 3)).size)
    }

    @Test
    fun withStartCodePrefixes() {
        assertArrayEquals(byteArrayOf(0, 0, 0, 1, 0x67), VideoDecoder.withStartCode(byteArrayOf(0x67)))
    }

    @Test
    fun volumeMapping() {
        assertEquals(0f, AudioPlayer.volumeDbToGain(-144f), 0f)
        assertEquals(1f, AudioPlayer.volumeDbToGain(0f), 0f)
        assertEquals(0.5f, AudioPlayer.volumeDbToGain(-6.0206f), 0.001f)
        assertEquals(0.0316f, AudioPlayer.volumeDbToGain(-30f), 0.001f)
    }

    @Test
    fun aacEldConfigMatchesUxPlay() {
        assertArrayEquals(byteArrayOf(0xF8.toByte(), 0xE8.toByte(), 0x50, 0x00), AudioPlayer.AAC_ELD_44100_STEREO_ASC)
    }
}
