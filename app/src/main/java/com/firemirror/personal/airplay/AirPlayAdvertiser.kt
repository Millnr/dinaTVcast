package com.firemirror.personal.airplay

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.os.Handler
import android.os.Looper
import android.util.Log

/**
 * Registers _airplay._tcp and _raop._tcp with NsdManager so iPhones and iPads
 * list "Fire TV Mirror" under Screen Mirroring. Failed registrations are retried.
 */
class AirPlayAdvertiser(context: Context) {

    private val nsd = context.getSystemService(Context.NSD_SERVICE) as NsdManager
    private val handler = Handler(Looper.getMainLooper())
    private val active = HashMap<String, NsdManager.RegistrationListener>()
    private var services: List<NsdServiceInfo> = emptyList()
    private var running = false
    private var retryDelayMs = INITIAL_RETRY_MS

    fun start(
        name: String,
        mac: ByteArray,
        port: Int,
        airplayTxt: List<Pair<String, String>>,
        raopTxt: List<Pair<String, String>>,
    ) {
        stop()
        services = listOf(
            serviceInfo(name, AirPlayConfig.SERVICE_TYPE_AIRPLAY, port, airplayTxt),
            serviceInfo(AirPlayConfig.raopServiceName(mac, name), AirPlayConfig.SERVICE_TYPE_RAOP, port, raopTxt),
        )
        running = true
        retryDelayMs = INITIAL_RETRY_MS
        services.forEach { register(it) }
    }

    fun stop() {
        running = false
        handler.removeCallbacksAndMessages(null)
        for ((_, listener) in active) {
            try {
                nsd.unregisterService(listener)
            } catch (e: IllegalArgumentException) {
                // listener was not registered (registration failed or already removed)
            }
        }
        active.clear()
    }

    /** Re-announces both services, e.g. after the Wi-Fi network came back. */
    fun restart() {
        if (services.isEmpty()) return
        val current = services
        stop()
        services = current
        running = true
        retryDelayMs = INITIAL_RETRY_MS
        current.forEach { register(it) }
    }

    private fun serviceInfo(name: String, type: String, port: Int, txt: List<Pair<String, String>>) =
        NsdServiceInfo().apply {
            serviceName = name
            serviceType = type
            setPort(port)
            for ((k, v) in txt) setAttribute(k, v)
        }

    private fun register(info: NsdServiceInfo) {
        val key = info.serviceType
        val listener = object : NsdManager.RegistrationListener {
            override fun onServiceRegistered(registered: NsdServiceInfo) {
                Log.i(TAG, "registered ${registered.serviceName} ${info.serviceType} port ${info.port}")
            }

            override fun onRegistrationFailed(failed: NsdServiceInfo, errorCode: Int) {
                Log.w(TAG, "registration of ${info.serviceType} failed: $errorCode, retrying")
                handler.post {
                    if (active[key] === this) active.remove(key)
                    scheduleRetry(info)
                }
            }

            override fun onServiceUnregistered(unregistered: NsdServiceInfo) {
                Log.i(TAG, "unregistered ${info.serviceType}")
            }

            override fun onUnregistrationFailed(failed: NsdServiceInfo, errorCode: Int) {
                Log.w(TAG, "unregistration of ${info.serviceType} failed: $errorCode")
            }
        }
        active[key] = listener
        try {
            nsd.registerService(info, NsdManager.PROTOCOL_DNS_SD, listener)
            Log.i(TAG, "registering '${info.serviceName}' ${info.serviceType} on port ${info.port}")
        } catch (e: RuntimeException) {
            Log.w(TAG, "registerService threw", e)
            active.remove(key)
            scheduleRetry(info)
        }
    }

    private fun scheduleRetry(info: NsdServiceInfo) {
        if (!running) return
        val delay = retryDelayMs
        retryDelayMs = (retryDelayMs * 2).coerceAtMost(MAX_RETRY_MS)
        handler.postDelayed({ if (running && !active.containsKey(info.serviceType)) register(info) }, delay)
    }

    companion object {
        private const val TAG = "FireMirrorNsd"
        private const val INITIAL_RETRY_MS = 2_000L
        private const val MAX_RETRY_MS = 60_000L
    }
}
