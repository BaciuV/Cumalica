package com.example.myapplication.cumalica

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import java.net.Inet4Address
import java.net.NetworkInterface

/**
 * Process-wide, Compose-observable state shared between [StreamingService] and the
 * UI. Mutated only on the main thread.
 */
object ServerState {
    var running by mutableStateOf(false)
    var clientConnected by mutableStateOf(false)
    var lastLog by mutableStateOf("Idle")
    var log by mutableStateOf(listOf<String>())

    fun append(line: String) {
        lastLog = line
        log = (log + line).takeLast(50)
    }

    fun reset() {
        running = false
        clientConnected = false
        lastLog = "Idle"
        log = emptyList()
    }
}

/** Network helpers for showing the phone's reachable addresses. */
object Net {
    /** Non-loopback IPv4 addresses, e.g. Wi-Fi (wlan) and USB-tether (rndis). */
    fun localIp4s(): List<String> = buildList {
        runCatching {
            for (nif in NetworkInterface.getNetworkInterfaces()) {
                if (!nif.isUp || nif.isLoopback) continue
                for (addr in nif.inetAddresses) {
                    if (addr is Inet4Address && !addr.isLoopbackAddress) {
                        add("${addr.hostAddress}  (${nif.displayName})")
                    }
                }
            }
        }
    }
}
