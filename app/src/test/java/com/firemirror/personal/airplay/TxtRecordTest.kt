package com.firemirror.personal.airplay

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Test

class TxtRecordTest {

    @Test
    fun encodesLengthPrefixedEntries() {
        val bytes = TxtRecord.encode(listOf("pw" to "false", "vv" to "2"))
        val expected = byteArrayOf(8) + "pw=false".toByteArray() + byteArrayOf(4) + "vv=2".toByteArray()
        assertArrayEquals(expected, bytes)
    }

    @Test
    fun emptyValueKeepsEqualsSign() {
        assertArrayEquals(byteArrayOf(2) + "k=".toByteArray(), TxtRecord.encode(listOf("k" to "")))
    }

    @Test
    fun roundTrip() {
        val entries = listOf("deviceid" to "02:11:22:33:44:55", "features" to "0x5A7FFEE6,0x0", "name" to "Fire TV Mirror")
        assertEquals(entries, TxtRecord.decode(TxtRecord.encode(entries)))
    }

    @Test
    fun utf8ValueLengthCountsBytes() {
        val bytes = TxtRecord.encode(listOf("n" to "é"))
        assertEquals(4, bytes[0].toInt())
    }

    @Test
    fun entryOf255BytesIsAccepted() {
        val value = "x".repeat(253)
        assertEquals(256, TxtRecord.encode(listOf("k" to value)).size)
    }

    @Test(expected = IllegalArgumentException::class)
    fun rejectsEntryOver255Bytes() {
        TxtRecord.encode(listOf("k" to "x".repeat(254)))
    }

    @Test(expected = IllegalArgumentException::class)
    fun rejectsDuplicateKeysCaseInsensitive() {
        TxtRecord.encode(listOf("pk" to "1", "PK" to "2"))
    }

    @Test(expected = IllegalArgumentException::class)
    fun rejectsEqualsInKey() {
        TxtRecord.encode(listOf("a=b" to "c"))
    }

    @Test(expected = IllegalArgumentException::class)
    fun rejectsEmptyKey() {
        TxtRecord.encode(listOf("" to "c"))
    }

    @Test(expected = IllegalArgumentException::class)
    fun decodeRejectsTruncatedRecord() {
        TxtRecord.decode(byteArrayOf(10, 'a'.code.toByte()))
    }

    @Test
    fun decodeSkipsEmptyStringsAndKeysWithoutValue() {
        val bytes = byteArrayOf(0) + byteArrayOf(4) + "flag".toByteArray()
        assertEquals(listOf("flag" to ""), TxtRecord.decode(bytes))
    }
}
