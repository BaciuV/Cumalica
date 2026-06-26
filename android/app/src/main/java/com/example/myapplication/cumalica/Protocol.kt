package com.example.myapplication.cumalica

import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.IOException

/**
 * CPCP — Cumalica Phone Camera Protocol v1.
 *
 * The phone is the TCP server, the PC the client. One connection carries both
 * control messages and the H.264 video stream, multiplexed by message [type].
 * See docs/PROTOCOL.md in the Cumalica repo — this file must stay byte-for-byte
 * compatible with the PC side.
 */
object Msg {
    const val HELLO = 0x01
    const val HELLO_ACK = 0x02
    const val CAMERA_LIST = 0x03
    const val SET_CAMERA = 0x04
    const val SET_PARAMS = 0x05
    const val STATUS = 0x06
    const val ERROR = 0x07
    const val PING = 0x08
    const val PONG = 0x09
    const val BYE = 0x0A
    const val VIDEO_CONFIG = 0x20
    const val VIDEO_FRAME = 0x21
}

const val FLAG_KEYFRAME = 0x01
const val PROTOCOL_VERSION = 1

private const val MAGIC0 = 'P'.code        // 0x50
private const val MAGIC1 = 'C'.code        // 0x43
private const val MAX_PAYLOAD = 16 * 1024 * 1024   // 16 MiB hard cap

/** One decoded frame: a 12-byte header plus its payload. */
class Frame(val type: Int, val flags: Int, val stamp: Long, val payload: ByteArray)

/**
 * Serializes frames onto a single socket. ALL writers (control thread + video
 * thread) MUST go through one instance — every [write] is synchronized so the
 * two never interleave bytes on the wire.
 */
class FrameWriter(private val out: DataOutputStream) {
    private val lock = Any()

    fun write(type: Int, flags: Int, stamp: Long, payload: ByteArray = EMPTY) {
        synchronized(lock) {
            out.writeByte(MAGIC0)
            out.writeByte(MAGIC1)
            out.writeByte(type)
            out.writeByte(flags)
            out.writeInt(payload.size)                       // u32 BE (big-endian)
            out.writeInt((stamp and 0xFFFFFFFFL).toInt())    // u32 BE
            if (payload.isNotEmpty()) out.write(payload)
            out.flush()
        }
    }

    companion object {
        private val EMPTY = ByteArray(0)
    }
}

/** Reads framed messages, resyncing on the "PC" magic after any corruption. */
class FrameReader(private val inp: DataInputStream) {

    fun read(): Frame {
        // Scan forward byte-by-byte until we find the 'P','C' magic.
        var prev = inp.readUnsignedByte()
        while (true) {
            if (prev == MAGIC0) {
                val next = inp.readUnsignedByte()
                if (next == MAGIC1) break
                prev = next
            } else {
                prev = inp.readUnsignedByte()
            }
        }
        val type = inp.readUnsignedByte()
        val flags = inp.readUnsignedByte()
        val len = inp.readInt()
        val stamp = inp.readInt().toLong() and 0xFFFFFFFFL
        if (len < 0 || len > MAX_PAYLOAD) throw IOException("bad payload_len=$len")
        val payload = ByteArray(len)
        if (len > 0) inp.readFully(payload)
        return Frame(type, flags, stamp, payload)
    }
}
