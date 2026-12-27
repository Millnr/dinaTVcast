package com.firemirror.personal

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.IBinder
import android.os.PowerManager
import android.provider.Settings
import android.util.Log
import android.view.Surface
import com.firemirror.personal.airplay.AirPlayAdvertiser
import com.firemirror.personal.airplay.AirPlayConfig
import com.firemirror.personal.airplay.DeviceIdentity
import com.firemirror.personal.airplay.NativeReceiver
import com.firemirror.personal.airplay.TxtRecord
import com.firemirror.personal.media.AudioPlayer
import com.firemirror.personal.media.VideoDecoder
import java.net.Inet4Address

/**
 * Foreground service that keeps the AirPlay receiver advertised and listening
 * after launch and while the screen is off. Each new sender connection is
 * handled by the native server without a restart; a Wi-Fi drop restarts the
 * server and the mDNS registrations once the network is back.
 */
class MirrorService : Service(), NativeReceiver.Listener {

    private lateinit var identity: DeviceIdentity
    private lateinit var advertiser: AirPlayAdvertiser
    private lateinit var video: VideoDecoder
    private lateinit var audio: AudioPlayer
    private lateinit var connectivity: ConnectivityManager
    private lateinit var worker: Handler
    private val workerThread = HandlerThread("mirror-control")

    private var receiver: NativeReceiver? = null
    private var port = 0
    private var publicKey = ByteArray(32)
    private var wifiLock: WifiManager.WifiLock? = null
    private var multicastLock: WifiManager.MulticastLock? = null
    private var cpuLock: PowerManager.WakeLock? = null
    private var currentNetwork: Network? = null
    private var currentAddress: String? = null
    private val mainHandler by lazy { Handler(mainLooper) }
    @Volatile private var mirroring = false
    @Volatile private var audioActive = false
    private var networkLost = false

    override fun onCreate() {
        super.onCreate()
        instance = this
        startForeground(NOTIFICATION_ID, buildNotification())

        workerThread.start()
        worker = Handler(workerThread.looper)
        identity = DeviceIdentity.load(this)
        advertiser = AirPlayAdvertiser(this)
        connectivity = getSystemService(ConnectivityManager::class.java)
        video = VideoDecoder { w, h -> MirrorHub.update { it.copy(videoWidth = w, videoHeight = h) } }
        audio = AudioPlayer()
        acquireLocks()
        MirrorHub.surface?.let { video.setSurface(it) }

        MirrorHub.endSessionAction = { worker.post { endSession() } }
        MirrorHub.update { it.copy(receiverName = AirPlayConfig.RECEIVER_NAME, phase = MirrorHub.Phase.STARTING) }

        worker.post { startReceiver() }
        registerNetworkCallback()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int = START_STICKY

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        try { connectivity.unregisterNetworkCallback(networkCallback) } catch (_: Exception) {}
        MirrorHub.endSessionAction = null
        advertiser.stop()
        worker.post { stopReceiver() }
        workerThread.quitSafely()
        workerThread.join(3000)
        video.release()
        audio.release()
        releaseLocks()
        instance = null
        super.onDestroy()
    }

    /** Called by the activity's SurfaceView callbacks. Blocks until the decoder has switched. */
    fun attachSurface(surface: Surface?) = video.setSurface(surface)

    // ------------------------------------------------------------------ receiver lifecycle

    private fun startReceiver() {
        publicKey = NativeReceiver.publicKey(identity.seed)
        val airplayTxt = AirPlayConfig.airplayTxt(identity.mac, publicKey)
        val raopTxt = AirPlayConfig.raopTxt(publicKey)
        val r = NativeReceiver.create(
            this, AirPlayConfig.RECEIVER_NAME, identity.mac, identity.seed,
            TxtRecord.encode(airplayTxt), TxtRecord.encode(raopTxt), AirPlayConfig.FEATURES,
        )
        if (r == null) {
            fail("Could not create the AirPlay receiver")
            return
        }
        var p = r.start(AirPlayConfig.AIRPLAY_PORT)
        if (p <= 0) {
            Log.w(TAG, "port ${AirPlayConfig.AIRPLAY_PORT} busy, using a free port")
            p = r.start(0)
        }
        if (p <= 0) {
            r.destroy()
            fail("Could not open the AirPlay port")
            return
        }
        receiver = r
        port = p
        Log.i(TAG, "receiver '${AirPlayConfig.RECEIVER_NAME}' deviceid ${AirPlayConfig.deviceId(identity.mac)} port $p")
        Log.i("airplay", "TXT _airplay._tcp: $airplayTxt")
        Log.i("airplay", "TXT _raop._tcp: $raopTxt")
        onMain { advertiser.start(AirPlayConfig.RECEIVER_NAME, identity.mac, p, airplayTxt, raopTxt) }
        if (currentAddress == null) currentAddress = findIpv4Address()
        MirrorHub.update {
            it.copy(
                phase = if (mirroring) MirrorHub.Phase.MIRRORING else MirrorHub.Phase.WAITING,
                ipAddress = currentAddress, port = p, message = null,
            )
        }
    }

    private fun onMain(block: () -> Unit) {
        mainHandler.post(block)
    }

    private fun stopReceiver() {
        onMain { advertiser.stop() }
        receiver?.let {
            it.stop()
            it.destroy()
        }
        receiver = null
    }

    /** Wi-Fi came back (possibly with a new address): restart server and announcements. */
    private fun restartReceiver() {
        Log.i(TAG, "network changed, restarting receiver")
        stopReceiver()
        onMirrorStop()
        audio.stop()
        startReceiver()
    }

    private fun endSession() {
        Log.i(TAG, "ending session on user request")
        receiver?.disconnectAll()
        onMirrorStop()
        audio.stop()
    }

    private fun fail(message: String) {
        Log.e(TAG, message)
        MirrorHub.update { it.copy(phase = MirrorHub.Phase.ERROR, message = message) }
        // try again later: the network may not be ready yet at boot
        worker.postDelayed({ if (receiver == null) startReceiver() }, 10_000)
    }

    // ------------------------------------------------------------------ native callbacks (native threads)

    override fun onVideoConfig(config: ByteArray, width: Int, height: Int) {
        Log.i(TAG, "video config ${config.size} bytes, ${width}x$height")
        video.submitConfig(config, width, height)
    }

    override fun onVideoFrame(frame: ByteArray, ptsUs: Long, idr: Boolean) {
        video.submitFrame(frame, ptsUs, idr)
    }

    override fun onAudioStart(ct: Int, spf: Int) {
        audioActive = true
        audio.start(ct, spf)
        MirrorHub.update { if (it.phase != MirrorHub.Phase.MIRRORING) it.copy(audioOnly = true) else it }
    }

    override fun onAudioStop() {
        audioActive = false
        audio.stop()
        MirrorHub.update { it.copy(audioOnly = false) }
    }

    override fun onAudioFrame(data: ByteArray, pcm: Boolean) = audio.submit(data, pcm)

    override fun onAudioFlush() = audio.flush()

    override fun onVolume(volumeDb: Float) = audio.setVolumeDb(volumeDb)

    override fun onMirrorStart() {
        Log.i(TAG, "mirroring session started")
        mirroring = true
        video.reset()
        MirrorHub.update { it.copy(phase = MirrorHub.Phase.MIRRORING, audioOnly = false, videoWidth = 0, videoHeight = 0) }
        bringActivityToFront()
    }

    override fun onMirrorStop() {
        if (!mirroring) return
        Log.i(TAG, "mirroring session ended")
        mirroring = false
        video.reset()
        MirrorHub.update {
            it.copy(phase = if (receiver != null) MirrorHub.Phase.WAITING else it.phase, videoWidth = 0, videoHeight = 0)
        }
    }

    private fun bringActivityToFront() {
        // wake the screen if the TV went to standby
        val pm = getSystemService(PowerManager::class.java)
        @Suppress("DEPRECATION")
        val wake = pm.newWakeLock(
            PowerManager.FULL_WAKE_LOCK or PowerManager.ACQUIRE_CAUSES_WAKEUP or PowerManager.ON_AFTER_RELEASE,
            "FireMirror:session",
        )
        wake.acquire(5_000)
        if (MainActivity.isVisible) return
        val intent = Intent(this, MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT)
        try {
            // allowed from the background once "display over other apps" is granted (see README)
            startActivity(intent)
            if (!Settings.canDrawOverlays(this)) {
                Log.w(TAG, "activity start may be blocked: overlay permission not granted")
            }
        } catch (e: Exception) {
            Log.w(TAG, "could not bring the app to the front", e)
        }
    }

    // ------------------------------------------------------------------ network

    private val networkCallback = object : ConnectivityManager.NetworkCallback() {
        override fun onAvailable(network: Network) {
            Log.i(TAG, "network available: $network")
            worker.post { onNetworkChanged(network) }
        }

        override fun onLinkPropertiesChanged(network: Network, linkProperties: LinkProperties) {
            worker.post { onNetworkChanged(network) }
        }

        override fun onLost(network: Network) {
            Log.w(TAG, "network lost: $network")
            worker.post {
                if (network == currentNetwork) {
                    currentNetwork = null
                    networkLost = true
                    MirrorHub.update { it.copy(ipAddress = null) }
                }
            }
        }
    }

    private fun registerNetworkCallback() {
        val request = NetworkRequest.Builder()
            .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
            .addTransportType(NetworkCapabilities.TRANSPORT_ETHERNET)
            .build()
        connectivity.registerNetworkCallback(request, networkCallback)
    }

    private fun onNetworkChanged(network: Network) {
        val address = connectivity.getLinkProperties(network)?.linkAddresses
            ?.map { it.address }?.firstOrNull { it is Inet4Address && !it.isLoopbackAddress }?.hostAddress
            ?: return
        if (network == currentNetwork && address == currentAddress && !networkLost) return
        val previous = currentAddress
        val restart = networkLost || (previous != null && previous != address)
        currentNetwork = network
        currentAddress = address
        networkLost = false
        Log.i(TAG, "network $network address $address (previous $previous)")
        when {
            receiver == null -> startReceiver()
            restart -> restartReceiver()
            else -> {
                // first callback after start: the server already listens on all interfaces
                onMain { advertiser.restart() }
                MirrorHub.update { it.copy(ipAddress = address) }
            }
        }
    }

    private fun findIpv4Address(): String? {
        val nets = currentNetwork?.let { listOf(it) } ?: connectivity.allNetworks.toList()
        for (n in nets) {
            val caps = connectivity.getNetworkCapabilities(n) ?: continue
            if (!caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) &&
                !caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)
            ) continue
            val addr = connectivity.getLinkProperties(n)?.linkAddresses
                ?.map { it.address }?.firstOrNull { it is Inet4Address && !it.isLoopbackAddress }
            if (addr != null) return addr.hostAddress
        }
        return null
    }

    // ------------------------------------------------------------------ locks & notification

    private fun acquireLocks() {
        val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        @Suppress("DEPRECATION")
        wifiLock = wifi.createWifiLock(WifiManager.WIFI_MODE_FULL_HIGH_PERF, "FireMirror:wifi").apply {
            setReferenceCounted(false); acquire()
        }
        multicastLock = wifi.createMulticastLock("FireMirror:mdns").apply {
            setReferenceCounted(false); acquire()
        }
        cpuLock = getSystemService(PowerManager::class.java)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "FireMirror:cpu").apply {
                setReferenceCounted(false); acquire()
            }
    }

    private fun releaseLocks() {
        wifiLock?.release()
        multicastLock?.release()
        cpuLock?.release()
    }

    private fun buildNotification(): Notification {
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE,
        )
        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            getSystemService(NotificationManager::class.java).createNotificationChannel(
                NotificationChannel(CHANNEL_ID, getString(R.string.notification_channel), NotificationManager.IMPORTANCE_LOW),
            )
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }
        return builder
            .setContentTitle(getString(R.string.app_name))
            .setContentText(getString(R.string.notification_text, AirPlayConfig.RECEIVER_NAME))
            .setSmallIcon(R.drawable.ic_notification)
            .setContentIntent(open)
            .setOngoing(true)
            .build()
    }

    companion object {
        private const val TAG = "FireMirror"
        private const val CHANNEL_ID = "receiver"
        private const val NOTIFICATION_ID = 1

        @Volatile var instance: MirrorService? = null
            private set

        fun start(context: Context) {
            val intent = Intent(context, MirrorService::class.java)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                context.startForegroundService(intent)
            } else {
                context.startService(intent)
            }
        }
    }
}
