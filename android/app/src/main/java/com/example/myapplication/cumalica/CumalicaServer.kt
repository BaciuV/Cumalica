package com.example.myapplication.cumalica

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.os.Build
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

/**
 * TCP server (phone side). Binds 0.0.0.0:[port] so it's reachable over both
 * Wi-Fi and USB tethering, and handles one PC client at a time: handshake,
 * camera switching, runtime params, video streaming and PING/PONG keepalive.
 */
class CumalicaServer(
    private val ctx: Context,
    private val port: Int = 4747,
    private val onLog: (String) -> Unit = {},
    private val onClient: (connected: Boolean) -> Unit = {},
) {
    @Volatile private var running = false
    private var serverSocket: ServerSocket? = null
    private var acceptThread: Thread? = null
    @Volatile private var activeHandler: ClientHandler? = null
    @Volatile private var activeThread: Thread? = null

    fun start() {
        if (running) return
        running = true
        acceptThread = Thread({ acceptLoop() }, "cumalica-accept").also { it.start() }
    }

    fun stop() {
        running = false
        activeHandler?.stop()
        runCatching { serverSocket?.close() }
        acceptThread?.interrupt()
    }

    private fun acceptLoop() {
        try {
            ServerSocket().use { ss ->
                ss.reuseAddress = true
                ss.bind(InetSocketAddress("0.0.0.0", port))
                serverSocket = ss
                onLog("Listening on 0.0.0.0:$port")
                while (running) {
                    val sock = try {
                        ss.accept()
                    } catch (e: Exception) {
                        if (running) onLog("accept failed: ${e.message}")
                        break
                    }
                    // A new connection always wins: tear down any existing client (it may
                    // be a half-open dead link after a network reset) and free the camera
                    // before serving the newcomer. This makes "reconnect" always work
                    // instead of hanging behind a stuck previous connection.
                    onLog("New connection from ${sock.inetAddress?.hostAddress}")
                    activeHandler?.stop()
                    runCatching { activeThread?.join(3000) }
                    val h = ClientHandler(sock)
                    activeHandler = h
                    activeThread = Thread({
                        runCatching { h.run() }.onFailure { onLog("client ended: ${it.message}") }
                    }, "cumalica-client").also { it.start() }
                }
            }
        } catch (e: Exception) {
            onLog("server error: ${e.message}")
        } finally {
            onLog("Server stopped")
        }
    }

    /** Serves a single PC connection. */
    private inner class ClientHandler(private val sock: Socket) : StreamEngine.Listener {
        private lateinit var writer: FrameWriter
        private val seq = AtomicInteger(0)
        private var engine: StreamEngine? = null
        @Volatile private var alive = true
        @Volatile private var pingsSincePong = 0
        private var keepalive: ScheduledExecutorService? = null

        /** Force this client to end (closes the socket, unblocking the read loop). */
        fun stop() {
            alive = false
            runCatching { sock.close() }
        }

        fun run() {
            sock.tcpNoDelay = true
            sock.keepAlive = true
            // Roomy send buffer so bursty video frames hand off to the kernel quickly
            // instead of blocking the encoder when Wi-Fi throughput dips momentarily.
            runCatching { sock.sendBufferSize = 1 shl 20 }   // 1 MiB
            // If the link goes half-open (USB/Wi-Fi reset) no bytes ever arrive and a
            // blocking read would hang forever; time out so the handler unwinds and the
            // camera is freed for the next connection.
            sock.soTimeout = 15000
            val input = DataInputStream(BufferedInputStream(sock.getInputStream()))
            val output = DataOutputStream(BufferedOutputStream(sock.getOutputStream()))
            writer = FrameWriter(output)
            val reader = FrameReader(input)
            onClient(true)
            onLog("Client connected: ${sock.inetAddress?.hostAddress}")

            try {
                // 1) Handshake: first frame must be HELLO.
                val hello = reader.read()
                if (hello.type != Msg.HELLO) {
                    sendError("PROTOCOL", true, "expected HELLO, got 0x%02x".format(hello.type))
                    return
                }
                val desired = parseDesired(hello.payload)
                val cams = CameraEnumerator.list(ctx)
                val active = CameraEnumerator.defaultCamera(cams)
                val chosen = StreamEngine.negotiate(ctx, active, desired)

                // Reply promptly (PC aborts if HELLO_ACK is late), then start the
                // camera. VIDEO_CONFIG + frames follow once the stream is live.
                sendHelloAck(cams, active, chosen)

                val eng = StreamEngine(ctx, this)
                engine = eng
                eng.start(active, desired)

                startKeepalive()

                // 2) Control loop.
                while (alive && running) {
                    val f = reader.read()
                    when (f.type) {
                        Msg.PING -> writer.write(Msg.PONG, 0, f.stamp)
                        Msg.PONG -> pingsSincePong = 0
                        Msg.SET_CAMERA -> onSetCamera(f.payload)
                        Msg.SET_PARAMS -> onSetParams(f.payload)
                        Msg.BYE -> { onLog("Client sent BYE"); break }
                        Msg.HELLO -> { /* duplicate hello: ignore */ }
                        else -> { /* unknown type: skip (payload already consumed) */ }
                    }
                }
            } catch (e: java.io.EOFException) {
                onLog("Connection closed by peer")
            } catch (e: Exception) {
                if (running) onLog("client io: ${e.message ?: e.javaClass.simpleName}")
            } finally {
                alive = false
                keepalive?.shutdownNow()
                engine?.release()
                engine = null
                runCatching { sock.close() }
                onClient(false)
                onLog("Client disconnected")
            }
        }

        @Volatile private var firstStream = true

        // --- control handlers ------------------------------------------------

        private fun onSetCamera(payload: ByteArray) {
            val id = runCatching { JSONObject(String(payload, Charsets.UTF_8)).getString("id") }
                .getOrNull() ?: run { sendError("SET_CAMERA", false, "missing id"); return }
            onLog("SET_CAMERA -> $id")
            engine?.switchCamera(id)
            // STATUS + VIDEO_CONFIG follow from onStreamStarted.
        }

        private fun onSetParams(payload: ByteArray) {
            val json = runCatching { JSONObject(String(payload, Charsets.UTF_8)) }.getOrNull()
                ?: run { sendError("SET_PARAMS", false, "bad json"); return }
            onLog("SET_PARAMS $json")
            engine?.applyParams(json)
            // If no restart happens, StreamEngine won't fire onStreamStarted, so
            // acknowledge the live controls here.
            if (!json.has("width") && !json.has("height") && !json.has("fps")) {
                sendStatus("applied")
            }
        }

        // --- StreamEngine.Listener (called from camera thread) ---------------

        override fun onStreamStarted(cameraId: String, params: StreamParams) {
            sendVideoConfig(cameraId, params)
            if (firstStream) {
                firstStream = false
            } else {
                sendStatus("switched")   // camera/resolution switch acknowledgement
            }
        }

        override fun onVideoFrame(payload: ByteArray, keyframe: Boolean, ptsMs: Long) {
            if (!alive) return
            runCatching {
                writer.write(Msg.VIDEO_FRAME, if (keyframe) FLAG_KEYFRAME else 0, ptsMs, payload)
            }.onFailure { alive = false }
        }

        override fun onError(message: String) {
            onLog("engine: $message")
            runCatching { sendError("CAMERA", false, message) }
        }

        // --- outgoing control messages --------------------------------------

        private fun sendHelloAck(cams: List<CameraInfo>, activeCamera: String, params: StreamParams) {
            val json = JSONObject().apply {
                put("v", PROTOCOL_VERSION)
                put("device", "${Build.MANUFACTURER} ${Build.MODEL}")
                put("device_id", DeviceId.get(ctx))   // stable per-phone id for the PC
                put("active_camera", activeCamera)
                put("stream", streamJson(params))
                put("cameras", CameraEnumerator.toJsonArray(cams))
                putBattery(this)
            }
            send(Msg.HELLO_ACK, json)
        }

        private fun sendVideoConfig(cameraId: String, params: StreamParams) {
            val json = JSONObject().apply {
                put("codec", "h264")
                put("width", params.width)
                put("height", params.height)
                put("fps", params.fps)
                put("orientation", 0)
                put("camera_id", cameraId)
            }
            send(Msg.VIDEO_CONFIG, json)
        }

        private fun sendStatus(message: String) {
            val eng = engine ?: return
            val json = JSONObject().apply {
                put("ok", true)
                put("active_camera", eng.activeCamera)
                put("stream", streamJson(eng.params))
                put("message", message)
            }
            send(Msg.STATUS, json)
        }

        private fun sendError(code: String, fatal: Boolean, message: String) {
            val json = JSONObject().apply {
                put("code", code); put("fatal", fatal); put("message", message)
            }
            send(Msg.ERROR, json)
        }

        private fun streamJson(p: StreamParams) = JSONObject().apply {
            put("width", p.width); put("height", p.height)
            put("fps", p.fps); put("bitrate_kbps", p.bitrateKbps)
        }

        // Adds battery level (%) and charging state to a JSON object (for HELLO_ACK and
        // the periodic battery STATUS the PC shows next to each phone).
        private fun putBattery(json: JSONObject) {
            val i = runCatching {
                ctx.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            }.getOrNull()
            val level = i?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
            val scale = i?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
            val pct = if (level >= 0 && scale > 0) level * 100 / scale else -1
            val st = i?.getIntExtra(BatteryManager.EXTRA_STATUS, -1) ?: -1
            val charging = st == BatteryManager.BATTERY_STATUS_CHARGING ||
                st == BatteryManager.BATTERY_STATUS_FULL
            json.put("battery", pct)
            json.put("charging", charging)
        }

        // Lightweight STATUS carrying only battery info (no camera/stream fields, so it
        // doesn't disturb the PC's stream state) — sent periodically by the keepalive.
        private fun sendBatteryStatus() {
            val json = JSONObject().apply { put("ok", true); putBattery(this) }
            send(Msg.STATUS, json)
        }

        private fun send(type: Int, json: JSONObject) {
            runCatching {
                writer.write(type, 0, seq.incrementAndGet().toLong(),
                    json.toString().toByteArray(Charsets.UTF_8))
            }.onFailure { alive = false }
        }

        private fun parseDesired(payload: ByteArray): StreamParams {
            val def = StreamParams()
            val json = runCatching { JSONObject(String(payload, Charsets.UTF_8)) }.getOrNull()
                ?: return def
            val d = json.optJSONObject("desired") ?: return def
            return StreamParams(
                width = d.optInt("width", def.width),
                height = d.optInt("height", def.height),
                fps = d.optInt("fps", def.fps),
                bitrateKbps = d.optInt("bitrate_kbps", def.bitrateKbps),
            )
        }

        private fun startKeepalive() {
            keepalive = Executors.newSingleThreadScheduledExecutor().also {
                it.scheduleAtFixedRate({
                    if (!alive) return@scheduleAtFixedRate
                    if (pingsSincePong >= 3) {
                        onLog("keepalive: peer unresponsive, dropping")
                        alive = false
                        runCatching { sock.close() }
                        return@scheduleAtFixedRate
                    }
                    runCatching { writer.write(Msg.PING, 0, seq.incrementAndGet().toLong()) }
                        .onFailure { alive = false }
                    pingsSincePong++
                    runCatching { sendBatteryStatus() }   // keep the PC's battery readout fresh
                }, 5, 5, TimeUnit.SECONDS)
            }
        }
    }
}
