package com.firemirror.personal.airplay

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.Random

class DeviceIdentityTest {

    @Test
    fun randomMacIsLocallyAdministeredUnicast() {
        val random = Random(42)
        repeat(200) {
            val mac = DeviceIdentity.randomMac(random)
            assertEquals(6, mac.size)
            assertTrue(DeviceIdentity.isLocallyAdministeredUnicast(mac))
        }
    }

    @Test
    fun conversionKeepsOtherBits() {
        val mac = byteArrayOf(0xFF.toByte(), 1, 2, 3, 4, 5)
        val out = DeviceIdentity.toLocallyAdministeredUnicast(mac)
        assertEquals(0xFE, out[0].toInt() and 0xFF)
        assertEquals(1, out[1].toInt())
        assertEquals(0xFF.toByte(), mac[0]) // input untouched
    }

    @Test
    fun detectsGlobalAndMulticast() {
        assertFalse(DeviceIdentity.isLocallyAdministeredUnicast(byteArrayOf(0x00, 1, 2, 3, 4, 5)))
        assertFalse(DeviceIdentity.isLocallyAdministeredUnicast(byteArrayOf(0x03, 1, 2, 3, 4, 5)))
        assertFalse(DeviceIdentity.isLocallyAdministeredUnicast(ByteArray(5) { 2 }))
    }
}
