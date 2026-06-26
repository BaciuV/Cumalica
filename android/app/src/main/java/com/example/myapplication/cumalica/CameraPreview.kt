package com.example.myapplication.cumalica

import android.view.Surface

/**
 * Bridges the on-screen preview (a TextureView owned by the Activity) and the camera
 * engine (running in the service). The Activity publishes its Surface here; the
 * [StreamEngine] adds it as a second camera target so the phone shows a live preview
 * of exactly what's being streamed. The camera only runs during an active PC session,
 * so the preview is live whenever the phone is actually being used as a webcam.
 *
 * The engine also publishes the camera output size + sensor orientation so the UI can
 * size/rotate the TextureView correctly (no stretching).
 */
object CameraPreview {
    @Volatile var surface: Surface? = null
        private set
    @Volatile private var onSurface: (() -> Unit)? = null

    // Published by the engine so the UI can apply the right aspect ratio + rotation.
    @Volatile var bufferWidth: Int = 1280; private set
    @Volatile var bufferHeight: Int = 720; private set
    @Volatile var sensorOrientation: Int = 90; private set
    @Volatile var frontFacing: Boolean = false; private set
    @Volatile private var onFormat: (() -> Unit)? = null

    /** The engine registers to be told when the preview surface appears/disappears. */
    fun register(cb: () -> Unit) { onSurface = cb }
    fun unregister(cb: () -> Unit) { if (onSurface === cb) onSurface = null }

    /** The UI registers to be told when the camera format/orientation changes. */
    fun registerFormat(cb: () -> Unit) { onFormat = cb }
    fun unregisterFormat(cb: () -> Unit) { if (onFormat === cb) onFormat = null }

    /** The Activity sets/clears its TextureView's surface here. */
    fun setSurface(s: Surface?) {
        if (surface === s) return
        surface = s
        onSurface?.invoke()
    }

    /** The engine reports the camera output dimensions + orientation for this stream. */
    fun setFormat(width: Int, height: Int, orientation: Int, front: Boolean) {
        bufferWidth = width
        bufferHeight = height
        sensorOrientation = orientation
        frontFacing = front
        onFormat?.invoke()
    }
}
