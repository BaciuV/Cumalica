package com.example.myapplication.cumalica

import android.os.Build
import org.json.JSONObject
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress

/**
 * Answers the PC's Wi-Fi discovery broadcast (PROTOCOL.md §7) so the desktop app can
 * find the phone without adb or typing an IP. Listens on UDP [discoveryPort] and, on
 * receiving the probe, unicasts back the device name + the TCP server port.
 */
class DiscoveryResponder(
    private val tcpPort: Int = 4747,
    private val discoveryPort: Int = 4748,
    private val onLog: (String) -> Unit = {},
) {
    @Volatile private var running = false
    private var socket: DatagramSocket? = null
    private var thread: Thread? = null

    fun start() {
        if (running) return
        running = true
        thread = Thread({ loop() }, "cumalica-discovery").also { it.start() }
    }

    fun stop() {
        running = false
        runCatching { socket?.close() }
        thread?.interrupt()
    }

    private fun loop() {
        try {
            val s = DatagramSocket(null).apply {
                reuseAddress = true
                broadcast = true
                bind(InetSocketAddress(discoveryPort))
            }
            socket = s
            onLog("Discovery listening on :$discoveryPort")
            val buf = ByteArray(256)
            while (running) {
                val pkt = DatagramPacket(buf, buf.size)
                try {
                    s.receive(pkt)
                } catch (e: Exception) {
                    if (running) continue else break
                }
                val msg = String(pkt.data, 0, pkt.length, Charsets.UTF_8).trim()
                if (msg == PROBE) {
                    val reply = JSONObject().apply {
                        put("name", "${Build.MANUFACTURER} ${Build.MODEL}")
                        put("port", tcpPort)
                        put("v", PROTOCOL_VERSION)
                    }.toString().toByteArray(Charsets.UTF_8)
                    runCatching {
                        s.send(DatagramPacket(reply, reply.size, pkt.address, pkt.port))
                    }
                }
            }
        } catch (e: Exception) {
            onLog("discovery error: ${e.message}")
        }
    }

    companion object {
        const val PROBE = "CUMALICA-DISCOVER-1"
    }
}
