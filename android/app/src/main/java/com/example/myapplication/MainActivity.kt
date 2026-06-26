package com.example.myapplication

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.graphics.Matrix
import android.graphics.SurfaceTexture
import android.view.Surface
import android.view.TextureView
import com.example.myapplication.cumalica.CameraPreview
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.content.ContextCompat
import com.example.myapplication.cumalica.Net
import com.example.myapplication.cumalica.ServerState
import com.example.myapplication.cumalica.StreamingService
import com.example.myapplication.ui.theme.MyApplicationTheme

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            MyApplicationTheme {
                Scaffold(modifier = Modifier.fillMaxSize()) { padding ->
                    CumalicaScreen(
                        modifier = Modifier.padding(padding),
                        onStart = ::startStreaming,
                        onStop = ::stopStreaming,
                    )
                }
            }
        }
        // Debug affordance: `adb ... am start ... --ez autostart true` starts the
        // server without a manual tap. CAMERA must already be granted.
        if (intent?.getBooleanExtra("autostart", false) == true) startStreaming()
    }

    private fun startStreaming() {
        val intent = Intent(this, StreamingService::class.java)
        ContextCompat.startForegroundService(this, intent)
    }

    private fun stopStreaming() {
        val intent = Intent(this, StreamingService::class.java)
            .apply { action = StreamingService.ACTION_STOP }
        startService(intent)
    }
}

@Composable
private fun CumalicaScreen(
    modifier: Modifier = Modifier,
    onStart: () -> Unit,
    onStop: () -> Unit,
) {
    val ctx = androidx.compose.ui.platform.LocalContext.current
    val ips = remember { Net.localIp4s() }

    val permLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) { grants ->
        if (grants[Manifest.permission.CAMERA] == true) onStart()
    }

    fun requestAndStart() {
        val needed = buildList {
            add(Manifest.permission.CAMERA)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU)
                add(Manifest.permission.POST_NOTIFICATIONS)
        }.filter {
            ContextCompat.checkSelfPermission(ctx, it) != PackageManager.PERMISSION_GRANTED
        }
        if (needed.isEmpty()) onStart() else permLauncher.launch(needed.toTypedArray())
    }

    Column(
        modifier = modifier
            .fillMaxSize()
            .padding(20.dp)
            .verticalScroll(rememberScrollState()),
        verticalArrangement = Arrangement.spacedBy(16.dp),
    ) {
        Text("Cumalica by Animala", fontSize = 24.sp, fontWeight = FontWeight.Bold)
        Text(
            "Turn this phone into a PC webcam. Start the server, then connect the " +
                "Cumalica PC app to one of the addresses below (port ${StreamingService.PORT}).",
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )

        StatusCard(ips)

        Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Button(onClick = { requestAndStart() }, enabled = !ServerState.running) {
                Text("Start server")
            }
            Button(onClick = onStop, enabled = ServerState.running) {
                Text("Stop server")
            }
        }

        PreviewCard()
        LogCard()
    }
}

@Composable
private fun PreviewCard() {
    // Re-applies the transform whenever the engine reports a new camera format
    // (resolution / lens / orientation). Bumping this recomposition tick re-runs update.
    var formatTick by remember { mutableStateOf(0) }
    DisposableEffect(Unit) {
        val cb: () -> Unit = { formatTick++ }
        CameraPreview.registerFormat(cb)
        onDispose { CameraPreview.unregisterFormat(cb) }
    }

    // The portrait preview box matches the displayed (rotation-corrected) aspect ratio
    // so the image fills it with no stretching. Back camera sensor is landscape and
    // shown rotated, so the displayed aspect is height:width of the stream.
    val displayAspect = run {
        formatTick   // read so this recomputes on format change
        val w = CameraPreview.bufferWidth.toFloat()
        val h = CameraPreview.bufferHeight.toFloat()
        val rotated = (CameraPreview.sensorOrientation % 180) != 0
        if (rotated) h / w else w / h        // portrait box for a 90°/270° sensor
    }

    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text("Preview", fontWeight = FontWeight.SemiBold)
            // TextureView so we can apply a transform matrix (rotate + aspect-correct
            // fill). The camera renders into its SurfaceTexture while streaming; frames
            // only appear while a PC client is connected. Black otherwise.
            AndroidView(
                modifier = Modifier
                    .fillMaxWidth()
                    .aspectRatio(if (displayAspect > 0f) displayAspect else 9f / 16f),
                factory = { ctx ->
                    TextureView(ctx).apply {
                        surfaceTextureListener = object : TextureView.SurfaceTextureListener {
                            override fun onSurfaceTextureAvailable(st: SurfaceTexture, w: Int, h: Int) {
                                st.setDefaultBufferSize(CameraPreview.bufferWidth, CameraPreview.bufferHeight)
                                applyPreviewTransform(this@apply, w, h)
                                CameraPreview.setSurface(Surface(st))
                            }
                            override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, w: Int, h: Int) {
                                st.setDefaultBufferSize(CameraPreview.bufferWidth, CameraPreview.bufferHeight)
                                applyPreviewTransform(this@apply, w, h)
                            }
                            override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
                                CameraPreview.setSurface(null)
                                return true
                            }
                            override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}
                        }
                    }
                },
                update = { tv ->
                    formatTick   // recompose hook
                    tv.surfaceTexture?.setDefaultBufferSize(
                        CameraPreview.bufferWidth, CameraPreview.bufferHeight)
                    if (tv.width > 0 && tv.height > 0) applyPreviewTransform(tv, tv.width, tv.height)
                },
            )
            if (!ServerState.clientConnected) {
                Text(
                    if (ServerState.running) "Waiting for the PC app to connect..."
                    else "Start the server and connect the PC app to see the live camera.",
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    fontSize = 12.sp,
                )
            }
        }
    }
}

/**
 * Maps the camera SurfaceTexture buffer (rendered in sensor orientation, landscape)
 * into the TextureView with the correct rotation and aspect-correct center-crop fill,
 * so the preview isn't stretched, rotated wrong, or mirrored. Front camera is mirrored
 * like a selfie view.
 *
 * Derivation: TextureView draws the buffer stretched to fill the view, so a buffer
 * pixel p lands at v(p) = (p.x*viewW/bufW, p.y*viewH/bufH). We want it instead at
 * f(p) = center the buffer, rotate by R, (mirror), uniformly scale to fill, recenter.
 * The transform matrix is therefore M = f ∘ v⁻¹, built below with post-ops (each
 * postX left-multiplies, so they compose in the order added).
 */
private fun applyPreviewTransform(tv: TextureView, viewW: Int, viewH: Int) {
    if (viewW == 0 || viewH == 0) return
    val bufW = CameraPreview.bufferWidth.toFloat()
    val bufH = CameraPreview.bufferHeight.toFloat()
    if (bufW <= 0f || bufH <= 0f) return

    val sensor = ((CameraPreview.sensorOrientation % 360) + 360) % 360
    val displayDeg = when (tv.display?.rotation) {
        Surface.ROTATION_90 -> 90
        Surface.ROTATION_180 -> 180
        Surface.ROTATION_270 -> 270
        else -> 0
    }
    val front = CameraPreview.frontFacing
    // Clockwise rotation that makes the scene upright for the current screen orientation,
    // minus a 90° left (counter-clockwise) correction for this device's preview.
    val base = if (front) (sensor + displayDeg) % 360
               else (sensor - displayDeg + 360) % 360
    val rot = (base - 90 + 360) % 360

    val rotated = rot == 90 || rot == 270
    val contentW = if (rotated) bufH else bufW   // displayed size before fill-scaling
    val contentH = if (rotated) bufW else bufH
    val scale = maxOf(viewW / contentW, viewH / contentH)   // center-crop fill

    val m = Matrix()
    m.postScale(bufW / viewW, bufH / viewH)   // v⁻¹: view coords -> buffer pixel coords
    m.postTranslate(-bufW / 2f, -bufH / 2f)   // center the buffer at the origin
    m.postRotate(rot.toFloat())               // rotate upright about center
    if (front) m.postScale(-1f, 1f)           // mirror horizontally (selfie)
    m.postScale(scale, scale)                 // uniform fill scale
    m.postTranslate(viewW / 2f, viewH / 2f)   // move back to the view center
    tv.setTransform(m)
}

@Composable
private fun StatusCard(ips: List<String>) {
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("Server", fontWeight = FontWeight.SemiBold)
                Text(if (ServerState.running) "RUNNING" else "stopped")
            }
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("PC client", fontWeight = FontWeight.SemiBold)
                Text(if (ServerState.clientConnected) "connected" else "—")
            }
            Spacer(Modifier.height(4.dp))
            Text("Reachable addresses (Wi-Fi / USB tethering):", fontWeight = FontWeight.SemiBold)
            if (ips.isEmpty()) {
                Text("No network — join Wi-Fi or enable USB tethering.")
            } else {
                ips.forEach { Text("  $it", fontFamily = FontFamily.Monospace, fontSize = 13.sp) }
            }
            Spacer(Modifier.height(4.dp))
            Text("PC:  cumalica --host <addr>   |   cumalica --usb",
                fontFamily = FontFamily.Monospace, fontSize = 13.sp,
                color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

@Composable
private fun LogCard() {
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text("Log", fontWeight = FontWeight.SemiBold)
            Spacer(Modifier.height(4.dp))
            if (ServerState.log.isEmpty()) {
                Text(ServerState.lastLog, fontFamily = FontFamily.Monospace, fontSize = 12.sp)
            } else {
                ServerState.log.reversed().forEach {
                    Text(it, fontFamily = FontFamily.Monospace, fontSize = 12.sp)
                }
            }
        }
    }
}
