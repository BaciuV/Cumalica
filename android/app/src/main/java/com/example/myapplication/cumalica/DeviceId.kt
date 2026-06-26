package com.example.myapplication.cumalica

import android.content.Context
import java.util.UUID

/**
 * A stable, random per-install identifier for this phone. Generated once and kept in
 * SharedPreferences so the PC app can recognize the same phone across reconnects/
 * restarts (e.g. to restore its assigned switch hotkey). Not tied to any hardware id,
 * so it needs no special permissions and survives app updates (cleared on uninstall).
 */
object DeviceId {
    private const val PREFS = "cumalica"
    private const val KEY = "device_id"

    fun get(ctx: Context): String {
        val prefs = ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        prefs.getString(KEY, null)?.let { return it }
        val id = UUID.randomUUID().toString()
        prefs.edit().putString(KEY, id).apply()
        return id
    }
}
