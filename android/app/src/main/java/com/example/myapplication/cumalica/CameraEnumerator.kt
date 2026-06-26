package com.example.myapplication.cumalica

import android.content.Context
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.media.MediaRecorder
import android.os.Build
import android.util.Size
import org.json.JSONArray
import org.json.JSONObject

/** Negotiated stream parameters, mirrored in HELLO_ACK.stream / VIDEO_CONFIG. */
data class StreamParams(
    var width: Int = 1280,
    var height: Int = 720,
    var fps: Int = 30,
    var bitrateKbps: Int = 6000,
)

/** A physical/logical lens, as advertised to the PC (PROTOCOL.md §6.3). */
data class CameraInfo(
    val id: String,
    val label: String,
    val facing: String,
    val type: String,
    val focalMm: Float?,
    val hasFlash: Boolean,
    val maxW: Int,
    val maxH: Int,
    val maxFps: Int,
) {
    fun toJson(): JSONObject = JSONObject().apply {
        put("id", id)
        put("label", label)
        put("facing", facing)
        put("type", type)
        if (focalMm != null) put("focal_mm", focalMm.toDouble()) else put("focal_mm", JSONObject.NULL)
        put("has_flash", hasFlash)
        put("max", JSONObject().apply {
            put("width", maxW); put("height", maxH); put("fps", maxFps)
        })
    }
}

/**
 * Enumerates and classifies the phone's lenses (wide / main / macro / tele /
 * front) from Camera2 characteristics. Android never labels a lens "macro", so
 * the type is inferred from the 35mm-equivalent focal length and the minimum
 * focus distance. See ANDROID_INTEGRATION.md §3.
 */
object CameraEnumerator {

    fun list(ctx: Context): List<CameraInfo> {
        val cm = ctx.getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val out = mutableListOf<CameraInfo>()
        for (id in cm.cameraIdList) {
            val c = runCatching { cm.getCameraCharacteristics(id) }.getOrNull() ?: continue
            diag(id, c)
            out += describe(id, c)

            // Reach physical sub-lenses hidden behind a logical multi-camera (API 28+).
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                val caps = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: IntArray(0)
                if (caps.contains(
                        CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_LOGICAL_MULTI_CAMERA)) {
                    for (pid in c.physicalCameraIds) {
                        val pc = runCatching { cm.getCameraCharacteristics(pid) }.getOrNull() ?: continue
                        out += describe(pid, pc)
                    }
                }
            }
        }
        return out.distinctBy { it.id }
    }

    /** Pick a sensible default lens: the back "main" camera, else the first one. */
    fun defaultCamera(cams: List<CameraInfo>): String {
        return cams.firstOrNull { it.facing == "back" && it.type == "main" }?.id
            ?: cams.firstOrNull { it.facing == "back" }?.id
            ?: cams.firstOrNull()?.id
            ?: "0"
    }

    fun toJsonArray(cams: List<CameraInfo>): JSONArray =
        JSONArray().apply { cams.forEach { put(it.toJson()) } }

    // Temporary diagnostics: dump what Camera2 exposes to a 3rd-party app.
    private fun diag(id: String, c: CameraCharacteristics) {
        val caps = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES)?.toList() ?: emptyList()
        val isLogicalMulti = caps.contains(
            CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_LOGICAL_MULTI_CAMERA)
        val level = c.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL)
        val phys = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P)
            runCatching { c.physicalCameraIds.toList() }.getOrDefault(emptyList()) else emptyList()
        val fpsRanges = c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)
            ?.joinToString(",") { "${it.lower}-${it.upper}" }
        val map2 = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
        val hsSizes = map2?.highSpeedVideoSizes?.joinToString(",") { "${it.width}x${it.height}" }
        android.util.Log.i("Cumalica",
            "CAM id=$id facing=${facingString(c)} type=${classify(c)} hwLevel=$level " +
                "logicalMulti=$isLogicalMulti physicalIds=$phys focal35=${equiv35(c)}")
        android.util.Log.i("Cumalica", "CAM id=$id aeFpsRanges=[$fpsRanges] highSpeedSizes=[$hsSizes]")
    }

    private fun describe(id: String, c: CameraCharacteristics): CameraInfo {
        val type = classify(c)
        val map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
        val maxSize = map?.getOutputSizes(MediaRecorder::class.java)
            ?.maxByOrNull { it.width.toLong() * it.height } ?: Size(1920, 1080)
        return CameraInfo(
            id = id,
            label = labelFor(type, c),
            facing = facingString(c),
            type = type,
            focalMm = equiv35(c),
            hasFlash = c.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) ?: false,
            maxW = maxSize.width,
            maxH = maxSize.height,
            maxFps = 30,
        )
    }

    private fun classify(c: CameraCharacteristics): String {
        val facing = c.get(CameraCharacteristics.LENS_FACING)
        if (facing == CameraCharacteristics.LENS_FACING_FRONT) return "front"

        val minFocusDist = c.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE)
        // Macro lenses focus extremely close → large diopter value (>~14 ≈ <7 cm).
        if (minFocusDist != null && minFocusDist > 14f) return "macro"

        val eq = equiv35(c)
        return when {
            eq == null -> "unknown"
            eq < 20f -> "ultrawide"
            eq < 45f -> "main"
            else -> "tele"
        }
    }

    /** 35mm-equivalent focal length = focal * (36mm / sensorWidthMm). */
    private fun equiv35(c: CameraCharacteristics): Float? {
        val focals = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)
        val sensor = c.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE)
        return if (focals != null && focals.isNotEmpty() && sensor != null && sensor.width > 0f)
            focals[0] * (36f / sensor.width) else null
    }

    private fun facingString(c: CameraCharacteristics): String = when (c.get(CameraCharacteristics.LENS_FACING)) {
        CameraCharacteristics.LENS_FACING_FRONT -> "front"
        CameraCharacteristics.LENS_FACING_BACK -> "back"
        else -> "external"
    }

    private fun labelFor(type: String, c: CameraCharacteristics): String {
        val side = if (c.get(CameraCharacteristics.LENS_FACING) ==
            CameraCharacteristics.LENS_FACING_FRONT) "Front" else "Back"
        return when (type) {
            "ultrawide" -> "$side Ultra-Wide"
            "main" -> "$side Main"
            "tele" -> "$side Tele"
            "macro" -> "$side Macro"
            "front" -> "Front"
            else -> "$side Camera"
        }
    }
}
