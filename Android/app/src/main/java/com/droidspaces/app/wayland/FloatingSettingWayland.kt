package com.droidspaces.app.wayland

import android.content.Context
import android.content.ContextWrapper
import android.graphics.Color as AndroidColor
import android.graphics.drawable.ColorDrawable
import android.util.Log
import android.view.Gravity
import android.view.WindowManager
import android.widget.Toast
import kotlin.math.roundToInt

import androidx.activity.ComponentActivity
import androidx.activity.ComponentDialog
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.ComposeView
import androidx.compose.ui.platform.ViewCompositionStrategy
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.graphics.StrokeCap

/**
 * CONTEXT NOTE:
 * Compact translucent Material 3 settings panel.
 *
 * Renderer, buffer mode, and desktop scale are applied
 * through WaylandBridge.restart().
 *
 * VirGL server runs on Android host, not Debian guest.
 *
 * Dialog uses ComponentDialog to provide lifecycle,
 * SavedStateRegistry and ViewModelStore ownership.
 */
private val WAYLAND_SCALE_VALUES = listOf(
    100, 125, 150, 175, 200, 225, 250
)

/**
 * CONTEXT NOTE:
 * Zygone berjalan pada Android host melalui root shell.
 * Tidak menggunakan native renderer Trierarch.
 *
 * Perintah:
 * cd /data/local/tmp && ./zygone show
 */
private object ZygoneBinary {

    private const val TAG = "ZygoneBinary"

    const val PATH = "/data/local/tmp/zygone"

    fun isAvailable(): Boolean {
        return try {
            val process = ProcessBuilder(
                "su",
                "-c",
                "[ -f '$PATH' ] && [ -x '$PATH' ]"
            )
                .redirectErrorStream(true)
                .start()

            val output = process.inputStream
                .bufferedReader()
                .use { it.readText() }

            val exitCode = process.waitFor()

            Log.i(
                TAG,
                "Binary check: path=$PATH " +
                    "exit=$exitCode output=$output"
            )

            exitCode == 0

        } catch (e: Exception) {
            Log.e(TAG, "Binary check failed", e)
            false
        }
    }

    fun openDisplay(activity: ComponentActivity) {

        // CONTEXT NOTE:
        // Jalankan root process di background agar command show
        // tidak memblokir UI selama display Zygone aktif.
        Thread({
            try {
                Log.i(TAG, "Launching Zygone display")

                val process = ProcessBuilder(
                    "su",
                    "-c",
                    "cd /data/local/tmp && ./zygone show"
                )
                    .redirectErrorStream(true)
                    .start()

                process.inputStream.bufferedReader().useLines { lines ->
                    lines.forEach { line ->
                        Log.i(TAG, "zygone: $line")
                    }
                }

                val exitCode = process.waitFor()

                Log.i(TAG, "Zygone show exited: $exitCode")

                if (exitCode != 0) {
                    activity.runOnUiThread {
                        if (!activity.isFinishing && !activity.isDestroyed) {
                            Toast.makeText(
                                activity,
                                "Failed to open Zygone display " +
                                    "(exit=$exitCode)",
                                Toast.LENGTH_LONG
                            ).show()
                        }
                    }
                }

            } catch (e: Exception) {
                Log.e(TAG, "Cannot execute Zygone", e)

                activity.runOnUiThread {
                    if (!activity.isFinishing && !activity.isDestroyed) {
                        Toast.makeText(
                            activity,
                            "Cannot open Zygone display",
                            Toast.LENGTH_LONG
                        ).show()
                    }
                }
            }
        }, "ZygoneDisplay").start()
    }
}

private object CompositorSettingWayland {

    const val TRIERARCH = "trierarch"
    const val ZYGONE = "zygone"

    private const val PREFS = "wayland_compositor"
    private const val KEY = "selected_compositor"

    fun saved(context: Context): String {
        return context.getSharedPreferences(
            PREFS,
            Context.MODE_PRIVATE
        ).getString(KEY, TRIERARCH) ?: TRIERARCH
    }

    fun save(context: Context, compositor: String) {
        context.getSharedPreferences(
            PREFS,
            Context.MODE_PRIVATE
        ).edit()
            .putString(KEY, compositor)
            .apply()
    }
}

/**
 * CONTEXT NOTE:
 * Resolve ComponentActivity from wrapped Context.
 *
 * ComponentDialog requires a ComponentActivity parent.
 * Do not fall back to applicationContext because it has
 * no Activity lifecycle.
 */
private fun Context.findActivity(): ComponentActivity? {
    var current: Context = this

    while (true) {
        when (current) {
            is ComponentActivity -> return current

            is ContextWrapper -> {
                val base = current.baseContext

                if (base === current) {
                    return null
                }

                current = base
            }

            else -> return null
        }
    }
}

object FloatingSettingWayland {

    private const val TAG = "FloatingSettingWayland"

    /**
     * CONTEXT NOTE:
     * ComponentDialog owns the lifecycle required by ComposeView.
     *
     * No manual ViewTree owner injection is necessary.
     * ComposeView is attached to ComponentDialog's decor tree.
     */
    fun show(context: Context) {
        val activity = context.findActivity()

        if (
            activity == null ||
            activity.isFinishing ||
            activity.isDestroyed
        ) {
            Log.e(
                TAG,
                "Cannot show settings: ComponentActivity unavailable"
            )
            return
        }

        val appContext = activity.applicationContext
        val dialog = ComponentDialog(activity)

        try {
            // CONTEXT NOTE:
            // ComposeView uses ComponentDialog as its Context.
            // ComponentDialog provides lifecycle and saved-state ownership.

            val composeView = ComposeView(activity).apply {

                setViewCompositionStrategy(
                    ViewCompositionStrategy.DisposeOnDetachedFromWindow
                )

                setContent {
                    // CONTEXT NOTE:
                    // Ikuti konfigurasi dark/light mode dari Android.
                    // Compose akan melakukan recomposition saat konfigurasi berubah.
                    val isDarkTheme = isSystemInDarkTheme()

                        MaterialTheme(
                            colorScheme = if (isDarkTheme) {
                            darkColorScheme()
                        } else {
                            lightColorScheme()
                        }
                    ) {
                        WaylandSettingsContent(
                           currentCompositor =
                               CompositorSettingWayland.saved(appContext),

                          currentRenderer =
                             RendererSettingWayland.savedRenderer(appContext),

                         currentMode =
                             WaylandBridge.savedBufferMode(appContext),

                          currentScale =
                             WaylandBridge.savedDesktopScale(appContext),

                          onDismiss = {
                             dialog.dismiss()
                          },
                        onOpenZygone = {
                           // CONTEXT NOTE:
                           // Validasi binary sebelum menjalankan Zygone.
                           if (!ZygoneBinary.isAvailable()) {

                               Toast.makeText(
                                activity,
                                   "Zygone binary unavailable.\n" +
                                       "Please install Zygone first.\n\n" +
                                       "For more information, check the releases:\n" +
                                       "https://github.com/ravindu644/zygone/releases",
                                   Toast.LENGTH_LONG
                                ).show()

                           } else {
                                dialog.dismiss()
                                   ZygoneBinary.openDisplay(activity)
                                }
                           },

                           onApply = { compositor, renderer, mode, scale ->
                               applySettings(
                                  context = activity,
                                  appContext = appContext,
                                  compositor = compositor,
                                  renderer = renderer,
                                  mode = mode,
                                  scale = scale
                              )

                              dialog.dismiss()
                            }
                         )
                      }
                   }
                }

                dialog.setContentView(composeView)

                 dialog.window?.apply {
                    setBackgroundDrawable(
                        ColorDrawable(AndroidColor.TRANSPARENT)
                 )

                 setDimAmount(0.18f)

                 setGravity(Gravity.CENTER)

                 // Window width is recalculated after show().
                 setLayout(
                      WindowManager.LayoutParams.MATCH_PARENT,
                      WindowManager.LayoutParams.WRAP_CONTENT
                 )

                 addFlags(
                     WindowManager.LayoutParams.FLAG_DIM_BEHIND
                 )
            }

            dialog.show()

            dialog.window?.apply {
                 // Keep floating panel narrower than the screen.
                 val displayMetrics = activity.resources.displayMetrics
                 val screenWidth = displayMetrics.widthPixels

                 val horizontalMargin =
                     (24 * displayMetrics.density).toInt()

                 val dialogWidth = minOf(
                     screenWidth - (horizontalMargin * 2),
                     (460 * displayMetrics.density).toInt()
                 )

                 setLayout(
                     dialogWidth,
                     WindowManager.LayoutParams.WRAP_CONTENT
                 )

                  setGravity(Gravity.CENTER)
            }

            Log.i(
                TAG,
                "Wayland settings dialog displayed"
            )

        } catch (e: Exception) {

            Log.e(
                TAG,
                "Failed to create Wayland settings dialog",
                e
            )

            dialog.dismiss()
        }
    }

    /**
     * CONTEXT NOTE:
     * Runtime configuration transaction.
     *
     * Existing VirGL lifecycle and rollback behavior retained.
     */
    private fun applySettings(
    context: Context,
    appContext: Context,
    compositor: String,
    renderer: String,
    mode: String,
    scale: Int
) {
    // CONTEXT NOTE:
    // Zygone tidak menggunakan konfigurasi renderer,
    // buffer dan desktop scale milik Trierarch.
    val currentCompositor =
        CompositorSettingWayland.saved(appContext)

    if (compositor == CompositorSettingWayland.ZYGONE) {

        if (!ZygoneBinary.isAvailable()) {

            // CONTEXT NOTE:
            // Jangan menyimpan pilihan Zygone jika binary belum tersedia.
            // Pertahankan compositor sebelumnya.
            Log.w(
                TAG,
                "Zygone binary unavailable: ${ZygoneBinary.PATH}"
            )

            Toast.makeText(
                context,
                "Zygone binary unavailable.\n" +
                    "Please install Zygone first.\n\n" +
                    "For more information, check the releases:\n" +
                    "https://github.com/ravindu644/zygone/releases",
                Toast.LENGTH_LONG
            ).show()

            return
         }

        // Binary tersedia dan executable.
        CompositorSettingWayland.save(
            appContext,
            compositor
        )

        Log.i(
            TAG,
            "Selected compositor: Zygone, binary=${ZygoneBinary.PATH}"
        )

        Toast.makeText(
            context,
            "Zygone selected",
            Toast.LENGTH_SHORT
        ).show()

        return
    }
        val currentRenderer =
            RendererSettingWayland.savedRenderer(appContext)

        val currentMode =
            WaylandBridge.savedBufferMode(appContext)

        val currentScale =
            WaylandBridge.savedDesktopScale(appContext)

        val rendererChanged =
            renderer != currentRenderer

        val runtimeChanged =
            mode != currentMode || scale != currentScale

        val compositorChanged =
            currentCompositor != compositor

        if (!rendererChanged && !runtimeChanged && !compositorChanged) {
            return
        }

        val wasVirglRunning =
            VirglHostController.isRunning()

        var virglStartedByThisApply = false

        try {
            // PHASE 1:
            // Prepare Android-side VirGL host.
            if (renderer == "virgl") {

                if (mode == WaylandBridge.BUFFER_DMABUF) {
                    GbmShimRuntime.prepare(appContext)
                }

                if (!wasVirglRunning) {
                    VirglHostController.start(appContext)
                    virglStartedByThisApply = true
                }
            }

            // PHASE 2:
            // Save renderer before native restart.
            if (rendererChanged) {
                RendererSettingWayland.saveRenderer(
                    appContext,
                    renderer
                )
            }

            // PHASE 3:
            // Restart native Wayland host.
            val started = WaylandBridge.restart(
                context = appContext,
                bufferMode = mode,
                desktopScalePercent = scale
            )

            if (!started) {

                if (rendererChanged) {
                    RendererSettingWayland.saveRenderer(
                        appContext,
                        currentRenderer
                    )
                }

                if (virglStartedByThisApply) {
                    VirglHostController.stop()
                }

                Toast.makeText(
                    context,
                    "Wayland restart failed. Previous renderer restored.",
                    Toast.LENGTH_LONG
                ).show()

                return
            }

            // Simpan pilihan Trierarch setelah restart berhasil.
            CompositorSettingWayland.save(
               appContext,
               CompositorSettingWayland.TRIERARCH
            )
            if (
                currentRenderer == "virgl" &&
                renderer != "virgl"
            ) {
                VirglHostController.stop()
            }

            Toast.makeText(
                context,
                "Renderer: $renderer\n" +
                    "Buffer: $mode\n" +
                    "Scale: $scale%",
                Toast.LENGTH_LONG
            ).show()

        } catch (e: Exception) {

            // Roll back renderer preference.
            if (rendererChanged) {
                RendererSettingWayland.saveRenderer(
                    appContext,
                    currentRenderer
                )
            }

            if (virglStartedByThisApply) {
                VirglHostController.stop()
            }

            Log.e(
                TAG,
                "Failed to apply Wayland settings",
                e
            )

            Toast.makeText(
                context,
                "Failed to apply settings: ${e.message}",
                Toast.LENGTH_LONG
            ).show()
        }
    }
}

/**
 * CONTEXT NOTE:
 * Compact translucent Material 3 presentation.
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun WaylandSettingsContent(
    currentCompositor: String,
    currentRenderer: String,
    currentMode: String,
    currentScale: Int,
    onDismiss: () -> Unit,

    // CONTEXT NOTE: Membuka display eksternal Zygone.
    onOpenZygone: () -> Unit,

    onApply: (String, String, String, Int) -> Unit
) {
    // CONTEXT NOTE:
    // State compositor menentukan visibilitas pengaturan.
    var selectedCompositor by remember {
        mutableStateOf(currentCompositor)
    }

    var selectedRenderer by remember {
        mutableStateOf(currentRenderer)
    }

    var selectedMode by remember {
        mutableStateOf(currentMode)
    }

    var selectedScale by remember {
        mutableIntStateOf(currentScale)
    }

    val scheme = MaterialTheme.colorScheme

    // Shared translucent chip colors.
    val chipColors = FilterChipDefaults.filterChipColors(
        containerColor = scheme.surface.copy(alpha = 0.24f),
        labelColor = scheme.onSurface,
        selectedContainerColor = scheme.primary.copy(alpha = 0.35f),
        selectedLabelColor = scheme.onSurface
    )

    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 8.dp),

        shape = RoundedCornerShape(26.dp),

        // Main translucent panel.
        color = scheme.surfaceContainerLow.copy(alpha = 0.76f),

        tonalElevation = 0.dp,
        shadowElevation = 0.dp
    ) {

        Column(
            modifier = Modifier
                .fillMaxWidth()
                .verticalScroll(rememberScrollState())
                .padding(horizontal = 18.dp)
                .padding(bottom = 14.dp),

            verticalArrangement = Arrangement.spacedBy(13.dp)
        ) {

            // Drag handle.
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(top = 9.dp),

                contentAlignment = Alignment.Center
            ) {
                Box(
                    modifier = Modifier
                        .size(width = 32.dp, height = 4.dp)
                        .background(
                            scheme.onSurfaceVariant.copy(alpha = 0.45f),
                            RoundedCornerShape(50)
                        )
                )
            }

            // HEADER.
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Column {
                    Text(
                         text = "Wayland Settings",
                         style = MaterialTheme.typography.titleLarge,
                         fontWeight = FontWeight.Bold,
                         color = scheme.onSurface
                    )

                    Text(
                        text = "Runtime configuration",
                        style = MaterialTheme.typography.bodySmall,
                        color = scheme.onSurfaceVariant
                    )
                }

                Icon(
                    imageVector = Icons.Default.Settings,
                    contentDescription = null,
                    tint = scheme.primary
                )
            }

            HorizontalDivider(
                color = scheme.outlineVariant.copy(alpha = 0.35f)
            )

            // CONTEXT NOTE:
            // Compositor selector selalu tampil di bagian atas.
            Column(
                verticalArrangement = Arrangement.spacedBy(7.dp)
            ) {
                SectionLabel("WAYLAND COMPOSITOR")

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
           ) {
                listOf(
                     CompositorSettingWayland.TRIERARCH to "Trierarch",
                     CompositorSettingWayland.ZYGONE to "Zygone"
                ).forEach { (value, label) ->

                     val selected = selectedCompositor == value

                     FilterChip(
                         modifier = Modifier.weight(1f),

                         selected = selected,

                         onClick = {
                             selectedCompositor = value
                         },

                         label = {
                            Text(
                               text = label,
                               modifier = Modifier.fillMaxWidth(),
                               textAlign = TextAlign.Center,
                               fontSize = 12.sp
                            )
                         },

                         colors = chipColors,

                         border = FilterChipDefaults.filterChipBorder(
                            enabled = true,
                            selected = selected,
                            borderColor =
                                scheme.outline.copy(alpha = 0.25f),
                            selectedBorderColor =
                                scheme.primary.copy(alpha = 0.65f)
                        )
                    )
                }
            }
       }

       // CONTEXT NOTE:
       // Pengaturan berikut hanya berlaku untuk Trierarch.
       if (selectedCompositor == CompositorSettingWayland.TRIERARCH) {

            // GRAPHICS RENDERER.
            Column(
                verticalArrangement = Arrangement.spacedBy(7.dp)
            ) {
                SectionLabel("GRAPHICS RENDERER")

                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalArrangement = Arrangement.spacedBy(0.dp)
                ) {
                    RendererSettingWayland.options.forEach { renderer ->

                        FilterChip(
                            selected =
                                selectedRenderer == renderer.value,

                            onClick = {
                                selectedRenderer = renderer.value
                            },

                            label = {
                                Text(
                                    renderer.label,
                                    fontSize = 12.sp
                                )
                            },

                            colors = chipColors,

                            border = FilterChipDefaults.filterChipBorder(
                                enabled = true,
                                selected =
                                    selectedRenderer == renderer.value,
                                borderColor = scheme.outline.copy(alpha = 0.25f),
                                selectedBorderColor =
                                    scheme.primary.copy(alpha = 0.65f)
                            )
                        )
                    }
                }
            }

            // BUFFER MODE.
            Column(
                verticalArrangement = Arrangement.spacedBy(7.dp)
            ) {
                SectionLabel("BUFFER MODE")

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    FilterChip(
                        modifier = Modifier.weight(1f),

                        selected =
                            selectedMode == WaylandBridge.BUFFER_DMABUF,

                        onClick = {
                            selectedMode = WaylandBridge.BUFFER_DMABUF
                        },

                        label = {
                            Text(
                                "DMA-BUF",
                                modifier = Modifier.fillMaxWidth(),
                                textAlign = TextAlign.Center,
                                fontSize = 12.sp
                            )
                        },

                        colors = chipColors,

                        border = FilterChipDefaults.filterChipBorder(
                            enabled = true,
                            selected =
                                selectedMode == WaylandBridge.BUFFER_DMABUF,
                            borderColor = scheme.outline.copy(alpha = 0.25f),
                            selectedBorderColor =
                                scheme.primary.copy(alpha = 0.65f)
                        )
                    )

                    FilterChip(
                        modifier = Modifier.weight(1f),

                        selected =
                            selectedMode == WaylandBridge.BUFFER_SHM,

                        onClick = {
                            selectedMode = WaylandBridge.BUFFER_SHM
                        },

                        label = {
                            Text(
                                "SHM (CPU)",
                                modifier = Modifier.fillMaxWidth(),
                                textAlign = TextAlign.Center,
                                fontSize = 12.sp
                            )
                        },

                        colors = chipColors,

                        border = FilterChipDefaults.filterChipBorder(
                            enabled = true,
                            selected =
                                selectedMode == WaylandBridge.BUFFER_SHM,
                            borderColor = scheme.outline.copy(alpha = 0.25f),
                            selectedBorderColor =
                                scheme.primary.copy(alpha = 0.65f)
                        )
                    )
                }
            }

            // DESKTOP SCALE.
            DesktopScaleSlider(
               value = selectedScale,
                  onValueChange = { selectedScale = it }
            )

            } else {

                // CONTEXT NOTE:
                // Zygone menggunakan SurfaceControl dan SurfaceFlinger
                // untuk jalur presentasi Android.
                Surface(
                   modifier = Modifier.fillMaxWidth(),
                   shape = RoundedCornerShape(14.dp),
                   color = scheme.surfaceVariant.copy(alpha = 0.45f),
                   tonalElevation = 0.dp
                ) {
                   Column(
                       modifier = Modifier.padding(14.dp),
                       verticalArrangement = Arrangement.spacedBy(6.dp)
                  ) {
                      Text(
                          text = "Zygone Compositor",
                          style = MaterialTheme.typography.titleMedium,
                          fontWeight = FontWeight.SemiBold,
                          color = scheme.primary
                      )

                      Text(
                          text = "Zygone takes over display presentation " +
                              "through Android SurfaceFlinger. " +
                              "Trierarch renderer, buffer mode and " +
                              "desktop scale settings are not used.",
                          style = MaterialTheme.typography.bodySmall,
                          color = scheme.onSurfaceVariant
                     )
                 }
                   Button(
                    modifier = Modifier.fillMaxWidth(),
                    onClick = onOpenZygone,
                    shape = RoundedCornerShape(14.dp)
                ) {
                    Text(
                        text = "Tap to Open Display",
                        style = MaterialTheme.typography.labelLarge,
                        fontWeight = FontWeight.SemiBold
                    )
                }
             }
         }

          HorizontalDivider(
              color = scheme.outlineVariant.copy(alpha = 0.35f)
          )

            // ACTIONS.
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.End,
                verticalAlignment = Alignment.CenterVertically
            ) {
                TextButton(
                    onClick = onDismiss
                ) {
                    Text("Cancel")
                }

                Spacer(Modifier.width(6.dp))

                Button(
                    onClick = {
                        onApply(
                            selectedCompositor,
                            selectedRenderer,
                            selectedMode,
                        selectedScale
                    )
                }
                ) {
                   Text("Apply")
                }
            }
        }
    }
}

@Composable
private fun SectionLabel(text: String) {
    Text(
        text = text,
        style = MaterialTheme.typography.labelMedium,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
        fontWeight = FontWeight.SemiBold
    )
}
@Composable
private fun DesktopScaleSlider(
    value: Int,
    onValueChange: (Int) -> Unit
) {
    val values = WAYLAND_SCALE_VALUES
    val scheme = MaterialTheme.colorScheme

    val selectedIndex = values.indexOf(value).coerceAtLeast(0)
    val lastIndex = (values.size - 1).coerceAtLeast(1)
    val inset = 10.dp.value
    val density = androidx.compose.ui.platform.LocalDensity.current.density

    // Memetakan posisi sentuhan ke salah satu dari tujuh nilai diskrit.
    fun indexFromPosition(x: Float, width: Float): Int {
        val insetPx = inset * density
        val usableWidth = (width - insetPx * 2).coerceAtLeast(1f)

        val fraction = ((x - insetPx) / usableWidth).coerceIn(0f, 1f)
        return (fraction * lastIndex).roundToInt()
    }

    Column(
        modifier = Modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text(
                text = "DESKTOP SCALE",
                style = MaterialTheme.typography.labelMedium,
                color = scheme.onSurfaceVariant,
                fontWeight = FontWeight.Medium
            )

            Text(
                text = "$value%",
                style = MaterialTheme.typography.titleMedium,
                color = scheme.primary,
                fontWeight = FontWeight.SemiBold
            )
        }

        Canvas(
            modifier = Modifier
                .fillMaxWidth()
                .height(36.dp)
                // Tap untuk memilih nilai terdekat.
                .pointerInput(values) {
                    detectTapGestures { position ->
                        val index = indexFromPosition(
                            position.x,
                            size.width.toFloat()
                        )
                        onValueChange(values[index])
                    }
                }
                // Drag untuk menggeser thumb.
                .pointerInput(values) {
                    detectDragGestures(
                        onDragStart = { position ->
                            val index = indexFromPosition(
                                position.x,
                                size.width.toFloat()
                            )
                            onValueChange(values[index])
                        },
                        onDrag = { change, _ ->
                            change.consume()

                            val index = indexFromPosition(
                                change.position.x,
                                size.width.toFloat()
                            )
                            onValueChange(values[index])
                        }
                    )
                }
        ) {
            val inset = 10.dp.toPx()
            val centerY = size.height / 2f
            val trackStart = inset
            val trackEnd = size.width - inset
            val trackWidth = trackEnd - trackStart

            val trackThickness = 5.dp.toPx()
            val tickRadius = 1.5.dp.toPx()
            val thumbRadius = 8.dp.toPx()

            val thumbX = trackStart +
                (selectedIndex.toFloat() / lastIndex) * trackWidth

            // Track utama.
            drawLine(
                color = scheme.outlineVariant,
                start = Offset(trackStart, centerY),
                end = Offset(trackEnd, centerY),
                strokeWidth = trackThickness,
                cap = StrokeCap.Round
            )

            // Track aktif sampai posisi thumb.
            drawLine(
                color = scheme.primary,
                start = Offset(trackStart, centerY),
                end = Offset(thumbX, centerY),
                strokeWidth = trackThickness,
                cap = StrokeCap.Round
            )

            // Tick dots kecil berada tepat di tengah track.
            values.indices.forEach { index ->
                val tickX = trackStart +
                    (index.toFloat() / lastIndex) * trackWidth

                drawCircle(
                    color = if (index <= selectedIndex) {
                        scheme.onPrimary
                    } else {
                        scheme.surface
                    },
                    radius = tickRadius,
                    center = Offset(tickX, centerY)
                )
            }

            // Thumb besar digambar terakhir agar menutupi tick aktif.
            drawCircle(
                color = scheme.surface,
                radius = thumbRadius + 2.dp.toPx(),
                center = Offset(thumbX, centerY)
            )

            drawCircle(
                color = scheme.primary,
                radius = thumbRadius,
                center = Offset(thumbX, centerY)
            )
        }

        // Label nilai tetap ditampilkan di bawah slider.
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            values.forEachIndexed { index, scale ->
                Text(
                    text = scale.toString(),
                    style = MaterialTheme.typography.labelSmall,
                    color = if (index == selectedIndex) {
                        scheme.primary
                    } else {
                        scheme.onSurfaceVariant
                    },
                    fontWeight = if (index == selectedIndex) {
                        FontWeight.Bold
                    } else {
                        FontWeight.Normal
                    }
                )
            }
        }
    }
}

