package com.firemirror.personal.airplay

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AirPlayConfigTest {

    private val mac = byteArrayOf(0x02, 0x1A, 0x2B, 0x3C, 0x4D, 0x5E)
    private val pk = ByteArray(32) { it.toByte() }

    @Test
    fun receiverNameAndPort() {
        assertEquals("Fire TV Mirror", AirPlayConfig.RECEIVER_NAME)
        assertEquals(7000, AirPlayConfig.AIRPLAY_PORT)
        assertEquals("_airplay._tcp", AirPlayConfig.SERVICE_TYPE_AIRPLAY)
        assertEquals("_raop._tcp", AirPlayConfig.SERVICE_TYPE_RAOP)
    }

    @Test
    fun featuresMatchUxPlay() {
        assertEquals(0x400_5A7FFEE6L, AirPlayConfig.FEATURES)
        assertEquals("0x5A7FFEE6,0x400", AirPlayConfig.FEATURES_STRING)
    }

    @Test
    fun screenMirroringBitsSet() {
        val f = AirPlayConfig.FEATURES
        assertTrue("bit 7 screen mirroring", f and (1L shl 7) != 0L)
        assertTrue("bit 9 audio", f and (1L shl 9) != 0L)
        assertTrue("bit 14 FairPlay auth", f and (1L shl 14) != 0L)
        assertTrue("bit 27 legacy pairing", f and (1L shl 27) != 0L)
        assertTrue("bit 42 multi codec (H.265)", f and (1L shl 42) != 0L)
        assertFalse("bit 0 video", f and 1L != 0L)
        assertFalse("bit 4 HLS", f and (1L shl 4) != 0L)
    }

    @Test
    fun identityValuesMatchNativeSide() {
        // must equal GLOBAL_MODEL / GLOBAL_VERSION in cpp/airplay/global.h and AIRPLAY_PI / AIRPLAY_VV in dnssdint.h
        assertEquals("AppleTV3,2", AirPlayConfig.MODEL)
        assertEquals("220.68", AirPlayConfig.SOURCE_VERSION)
        assertEquals("2e388006-13ba-4041-9a67-25dd4a43d536", AirPlayConfig.PI)
        assertEquals("2", AirPlayConfig.VV)
        assertEquals("0x4", AirPlayConfig.STATUS_FLAGS)
    }

    @Test
    fun deviceIdAndRaopName() {
        assertEquals("02:1A:2B:3C:4D:5E", AirPlayConfig.deviceId(mac))
        assertEquals("021A2B3C4D5E@Fire TV Mirror", AirPlayConfig.raopServiceName(mac))
    }

    @Test(expected = IllegalArgumentException::class)
    fun deviceIdRejectsBadMac() {
        AirPlayConfig.deviceId(ByteArray(5))
    }

    @Test
    fun airplayTxtValues() {
        val txt = AirPlayConfig.airplayTxt(mac, pk).toMap()
        assertEquals(
            listOf("deviceid", "features", "pw", "flags", "model", "pk", "pi", "srcvers", "vv"),
            AirPlayConfig.airplayTxt(mac, pk).map { it.first },
        )
        assertEquals("02:1A:2B:3C:4D:5E", txt["deviceid"])
        assertEquals("0x5A7FFEE6,0x400", txt["features"])
        assertEquals("false", txt["pw"])
        assertEquals("0x4", txt["flags"])
        assertEquals("AppleTV3,2", txt["model"])
        assertEquals("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", txt["pk"])
        assertEquals("220.68", txt["srcvers"])
        assertEquals("2", txt["vv"])
    }

    @Test
    fun raopTxtValues() {
        val txt = AirPlayConfig.raopTxt(pk).toMap()
        assertEquals("2", txt["ch"])
        assertEquals("0,1,2,3", txt["cn"])
        assertEquals("true", txt["da"])
        assertEquals("0,3,5", txt["et"])
        assertEquals("0x5A7FFEE6,0x400", txt["ft"])
        assertEquals("AppleTV3,2", txt["am"])
        assertEquals("0,1,2", txt["md"])
        assertEquals("false", txt["pw"])
        assertEquals("0x4", txt["sf"])
        assertEquals("44100", txt["sr"])
        assertEquals("16", txt["ss"])
        assertEquals("UDP", txt["tp"])
        assertEquals("1", txt["txtvers"])
        assertEquals("220.68", txt["vs"])
        assertEquals("65537", txt["vn"])
        assertEquals(64, txt["pk"]!!.length)
    }

    @Test
    fun txtRecordsEncodeWithinLimits() {
        // NsdManager and the /info reply both need every entry <= 255 bytes and unique keys
        TxtRecord.encode(AirPlayConfig.airplayTxt(mac, pk))
        TxtRecord.encode(AirPlayConfig.raopTxt(pk))
    }

    @Test(expected = IllegalArgumentException::class)
    fun rejectsShortPublicKey() {
        AirPlayConfig.airplayTxt(mac, ByteArray(31))
    }
}
