package com.firemirror.personal.airplay

import java.io.ByteArrayOutputStream

/**
 * DNS-SD TXT record encoding (RFC 6763 section 6): a sequence of
 * length-prefixed "key=value" strings.
 *
 * NsdManager encodes the advertised record itself; this encoder produces the
 * same bytes for the "txtAirPlay" / "txtRAOP" fields of the GET /info reply,
 * which senders compare with what they saw in mDNS.
 */
object TxtRecord {

    fun encode(entries: List<Pair<String, String>>): ByteArray {
        val out = ByteArrayOutputStream()
        val seen = HashSet<String>()
        for ((key, value) in entries) {
            require(key.isNotEmpty()) { "empty TXT key" }
            require('=' !in key) { "TXT key must not contain '=': $key" }
            require(key.all { it.code in 0x20..0x7E }) { "TXT key must be printable ASCII: $key" }
            require(seen.add(key.lowercase())) { "duplicate TXT key: $key" }
            val entry = (key + "=" + value).toByteArray(Charsets.UTF_8)
            require(entry.size <= 255) { "TXT entry longer than 255 bytes: $key" }
            out.write(entry.size)
            out.write(entry)
        }
        return out.toByteArray()
    }

    fun decode(bytes: ByteArray): List<Pair<String, String>> {
        val result = ArrayList<Pair<String, String>>()
        var pos = 0
        while (pos < bytes.size) {
            val len = bytes[pos].toInt() and 0xFF
            pos++
            require(pos + len <= bytes.size) { "truncated TXT record" }
            val entry = String(bytes, pos, len, Charsets.UTF_8)
            pos += len
            if (entry.isEmpty()) continue
            val eq = entry.indexOf('=')
            if (eq < 0) result.add(entry to "") else result.add(entry.substring(0, eq) to entry.substring(eq + 1))
        }
        return result
    }
}
