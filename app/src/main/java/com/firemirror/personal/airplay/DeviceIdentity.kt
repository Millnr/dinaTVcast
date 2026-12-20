package com.firemirror.personal.airplay

import android.content.Context
import android.util.Base64
import java.security.SecureRandom

/**
 * Persistent receiver identity: the Ed25519 seed used for pairing and the
 * 6-byte "MAC" used as deviceid. Android 11 hides the real Wi-Fi MAC from
 * apps, so a random locally administered address is generated once and kept.
 * Keeping both stable means iOS sees the same receiver after every restart.
 */
class DeviceIdentity(val seed: ByteArray, val mac: ByteArray) {

    companion object {
        private const val PREFS = "identity"
        private const val KEY_SEED = "pairing_seed"
        private const val KEY_MAC = "device_mac"

        fun load(context: Context): DeviceIdentity {
            val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
            val random = SecureRandom()
            val seed = prefs.getString(KEY_SEED, null)?.let { Base64.decode(it, Base64.NO_WRAP) }
                ?.takeIf { it.size == 32 }
                ?: ByteArray(32).also { random.nextBytes(it) }
            val mac = prefs.getString(KEY_MAC, null)?.let { Base64.decode(it, Base64.NO_WRAP) }
                ?.takeIf { it.size == 6 && isLocallyAdministeredUnicast(it) }
                ?: randomMac(random)
            prefs.edit()
                .putString(KEY_SEED, Base64.encodeToString(seed, Base64.NO_WRAP))
                .putString(KEY_MAC, Base64.encodeToString(mac, Base64.NO_WRAP))
                .apply()
            return DeviceIdentity(seed, mac)
        }

        fun randomMac(random: java.util.Random): ByteArray {
            val mac = ByteArray(6)
            random.nextBytes(mac)
            return toLocallyAdministeredUnicast(mac)
        }

        /** bit 1 of the first octet set (locally administered), bit 0 clear (unicast). */
        fun toLocallyAdministeredUnicast(mac: ByteArray): ByteArray {
            val copy = mac.copyOf()
            copy[0] = ((copy[0].toInt() and 0xFC) or 0x02).toByte()
            return copy
        }

        fun isLocallyAdministeredUnicast(mac: ByteArray): Boolean =
            mac.size == 6 && (mac[0].toInt() and 0x03) == 0x02
    }
}
