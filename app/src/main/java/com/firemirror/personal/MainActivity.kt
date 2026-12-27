package com.firemirror.personal

import android.app.Activity
import android.content.res.Configuration
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView

/**
 * Single full-screen activity. Shows the waiting screen until a sender starts
 * mirroring, then the video. Back ends the session (or leaves the app when idle).
 * Built in code: there is nothing to navigate, so no focusable widgets are needed.
 */
class MainActivity : Activity(), MirrorHub.Observer, SurfaceHolder.Callback {

    private lateinit var root: FrameLayout
    private lateinit var videoView: SurfaceView
    private lateinit var waiting: LinearLayout
    private lateinit var title: TextView
    private lateinit var address: TextView
    private lateinit var status: TextView
    private var lastState = MirrorHub.State()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(true)
            setTurnScreenOn(true)
        } else {
            @Suppress("DEPRECATION")
            window.addFlags(
                WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED or WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON,
            )
        }
        buildViews()
        MirrorService.start(this)
    }

    private fun buildViews() {
        root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }

        videoView = SurfaceView(this)
        videoView.holder.addCallback(this)
        root.addView(videoView, FrameLayout.LayoutParams(MATCH, MATCH, Gravity.CENTER))

        title = text(34f, Color.WHITE)
        address = text(22f, 0xFFB0BEC5.toInt())
        status = text(18f, 0xFF78909C.toInt())
        val hint = text(18f, 0xFF78909C.toInt()).apply { setText(R.string.waiting_hint) }
        waiting = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(0xFF101418.toInt())
            addView(title)
            addView(address, margins(top = 24))
            addView(hint, margins(top = 48))
            addView(status, margins(top = 16))
        }
        root.addView(waiting, FrameLayout.LayoutParams(MATCH, MATCH))
        setContentView(root)
    }

    private fun text(sizeSp: Float, color: Int) = TextView(this).apply {
        setTextSize(TypedValue.COMPLEX_UNIT_SP, sizeSp)
        setTextColor(color)
        gravity = Gravity.CENTER
    }

    private fun margins(top: Int) = LinearLayout.LayoutParams(WRAP, WRAP).apply {
        topMargin = (top * resources.displayMetrics.density).toInt()
    }

    override fun onStart() {
        super.onStart()
        isVisible = true
        MirrorHub.observe(this)
    }

    override fun onStop() {
        MirrorHub.unobserve(this)
        isVisible = false
        super.onStop()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        // configChanges keeps the activity (and the surface) alive; just refit the video
        root.post { fitVideo(lastState) }
    }

    // ------------------------------------------------------------------ state

    override fun onStateChanged(state: MirrorHub.State) {
        lastState = state
        val name = state.receiverName.ifEmpty { getString(R.string.receiver_name) }
        title.text = getString(R.string.ready_to_mirror, name)
        address.text = state.ipAddress?.let { getString(R.string.tv_address, it) }
            ?: getString(R.string.no_network)
        status.text = when {
            state.phase == MirrorHub.Phase.ERROR -> state.message ?: getString(R.string.error_retrying)
            state.phase == MirrorHub.Phase.STARTING -> getString(R.string.starting)
            state.audioOnly -> getString(R.string.audio_only)
            else -> ""
        }

        val mirroring = state.phase == MirrorHub.Phase.MIRRORING
        waiting.visibility = if (mirroring) View.GONE else View.VISIBLE
        if (mirroring) {
            window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        } else {
            window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
        fitVideo(state)
        hideSystemBars()
    }

    /** Letterbox the SurfaceView to the sender's aspect ratio (portrait iPhone, landscape iPad...). */
    private fun fitVideo(state: MirrorHub.State) {
        val rw = root.width
        val rh = root.height
        val lp = videoView.layoutParams as FrameLayout.LayoutParams
        val (w, h) = if (state.videoWidth > 0 && state.videoHeight > 0 && rw > 0 && rh > 0) {
            val scale = minOf(rw.toFloat() / state.videoWidth, rh.toFloat() / state.videoHeight)
            (state.videoWidth * scale).toInt() to (state.videoHeight * scale).toInt()
        } else {
            MATCH to MATCH
        }
        if (lp.width != w || lp.height != h) {
            lp.width = w
            lp.height = h
            lp.gravity = Gravity.CENTER
            videoView.layoutParams = lp
        }
    }

    @Suppress("DEPRECATION")
    private fun hideSystemBars() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            window.decorView.systemUiVisibility = (
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or View.SYSTEM_UI_FLAG_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                    View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                )
        }
    }

    // ------------------------------------------------------------------ remote

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK && lastState.phase == MirrorHub.Phase.MIRRORING) {
            MirrorHub.endSession()
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    // ------------------------------------------------------------------ surface

    override fun surfaceCreated(holder: SurfaceHolder) {
        MirrorHub.surface = holder.surface
        MirrorService.instance?.attachSurface(holder.surface)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) = Unit

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        MirrorHub.surface = null
        // must detach before returning: the surface is gone afterwards
        MirrorService.instance?.attachSurface(null)
    }

    companion object {
        private const val MATCH = FrameLayout.LayoutParams.MATCH_PARENT
        private const val WRAP = LinearLayout.LayoutParams.WRAP_CONTENT

        /** Read by the service to decide whether it must bring the app to the front. */
        @Volatile var isVisible = false
            private set
    }
}
