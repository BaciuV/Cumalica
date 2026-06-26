package com.example.myapplication.cumalica

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.util.Log
import androidx.core.app.NotificationCompat

/**
 * Foreground service (type=camera) that keeps the [CumalicaServer] — and the
 * camera stream — alive while the app is backgrounded.
 */
class StreamingService : Service() {

    private var server: CumalicaServer? = null
    private var discovery: DiscoveryResponder? = null
    private val main = Handler(Looper.getMainLooper())
    private var wakeLock: PowerManager.WakeLock? = null
    private var wifiLock: WifiManager.WifiLock? = null

    override fun onCreate() {
        super.onCreate()
        createChannel()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) {
            stopSelf()
            return START_NOT_STICKY
        }
        startForegroundCompat()
        acquireLocks()

        if (server == null) {
            server = CumalicaServer(
                ctx = applicationContext,
                port = PORT,
                onLog = { line ->
                    Log.i(TAG, line)
                    main.post { ServerState.append(line) }
                },
                onClient = { connected ->
                    Log.i(TAG, "client connected=$connected")
                    main.post { ServerState.clientConnected = connected }
                },
            ).also { it.start() }
            discovery = DiscoveryResponder(
                tcpPort = PORT,
                onLog = { line -> Log.i(TAG, line); main.post { ServerState.append(line) } },
            ).also { it.start() }
            main.post {
                ServerState.running = true
                ServerState.append("Server started on :$PORT")
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        server?.stop()
        server = null
        discovery?.stop()
        discovery = null
        releaseLocks()
        main.post { ServerState.reset() }
        super.onDestroy()
    }

    /** Keep the CPU and Wi-Fi radio fully awake so streaming doesn't stall/disconnect
     *  when the screen turns off or the OS tries to power-save the network. */
    private fun acquireLocks() {
        if (wakeLock == null) {
            val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
            wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "Cumalica:stream").apply {
                setReferenceCounted(false); acquire()
            }
        }
        if (wifiLock == null) {
            val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
            val mode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q)
                WifiManager.WIFI_MODE_FULL_LOW_LATENCY else WifiManager.WIFI_MODE_FULL_HIGH_PERF
            wifiLock = wm.createWifiLock(mode, "Cumalica:wifi").apply {
                setReferenceCounted(false); acquire()
            }
        }
    }

    private fun releaseLocks() {
        runCatching { wakeLock?.takeIf { it.isHeld }?.release() }; wakeLock = null
        runCatching { wifiLock?.takeIf { it.isHeld }?.release() }; wifiLock = null
    }

    override fun onBind(intent: Intent?): IBinder? = null

    private fun startForegroundCompat() {
        val notif = buildNotification()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA)
        } else {
            startForeground(NOTIF_ID, notif)
        }
    }

    private fun buildNotification(): Notification =
        NotificationCompat.Builder(this, CHANNEL_ID)
            .setContentTitle("Cumalica by Animala")
            .setContentText("Streaming server on port $PORT")
            .setSmallIcon(android.R.drawable.presence_video_online)
            .setOngoing(true)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .build()

    private fun createChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val mgr = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            mgr.createNotificationChannel(
                NotificationChannel(CHANNEL_ID, "Cumalica streaming",
                    NotificationManager.IMPORTANCE_LOW)
            )
        }
    }

    companion object {
        const val PORT = 4747
        private const val TAG = "Cumalica"
        private const val CHANNEL_ID = "cumalica_stream"
        private const val NOTIF_ID = 1
        const val ACTION_STOP = "com.example.myapplication.cumalica.STOP"
    }
}
