package com.firemirror.personal

import android.os.Handler
import android.os.Looper

/**
 * Shared state between MirrorService (owns the receiver) and MainActivity (shows it).
 * Same process, so a main-thread observable singleton is enough.
 */
object MirrorHub {

    enum class Phase { STARTING, WAITING, MIRRORING, ERROR }

    data class State(
        val phase: Phase = Phase.STARTING,
        val receiverName: String = "",
        val ipAddress: String? = null,
        val port: Int = 0,
        val audioOnly: Boolean = false,
        val videoWidth: Int = 0,
        val videoHeight: Int = 0,
        val message: String? = null,
    )

    interface Observer {
        fun onStateChanged(state: State)
    }

    private val main = Handler(Looper.getMainLooper())
    private val observers = LinkedHashSet<Observer>()

    @Volatile var state = State()
        private set

    /** The activity's current video surface, picked up by a service that starts later. */
    @Volatile var surface: android.view.Surface? = null

    /** Set by the service; called by the activity (Back button). */
    @Volatile var endSessionAction: (() -> Unit)? = null

    fun update(transform: (State) -> State) {
        main.post {
            val next = transform(state)
            if (next != state) {
                state = next
                observers.toList().forEach { it.onStateChanged(next) }
            }
        }
    }

    fun observe(observer: Observer) {
        observers.add(observer)
        observer.onStateChanged(state)
    }

    fun unobserve(observer: Observer) {
        observers.remove(observer)
    }

    fun endSession() {
        endSessionAction?.invoke()
    }
}
