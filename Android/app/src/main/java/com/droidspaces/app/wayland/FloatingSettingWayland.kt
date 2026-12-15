package com.droidspaces.app.wayland

import android.app.AlertDialog
import android.content.Context
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import android.widget.Toast

/**
 * CONTEXT NOTE:
 * Pengaturan runtime compositor dipisahkan dari FloatingActionMenuView.
 *
 * Buffer mode dan desktop scale diterapkan melalui restart native server.
 * Preferensi hanya disimpan jika restart berhasil.
 */
object FloatingSettingWayland {

    private val scaleValues = listOf(
        100, 125, 150, 175, 200, 225, 250
    )

    fun show(context: Context) {
        val currentMode = WaylandBridge.savedBufferMode(context)
        val currentScale = WaylandBridge.savedDesktopScale(context)
        // CONTEXT NOTE:
        // Renderer preference dikelola terpisah dari native host.
        val currentRenderer = RendererSettingWayland.savedRenderer(context)

        val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(
                context.dp(24),
                context.dp(8),
                context.dp(24),
                context.dp(8)
            )
        }

        // CONTEXT NOTE:
        // Renderer selection menghasilkan guest environment variables.
        // Pilihan ini tidak mengganti renderer EGL/GLES milik Android host.
        root.addView(TextView(context).apply {
            text = "Graphics renderer"
            textSize = 16f
        })

        val rendererGroup = RadioGroup(context).apply {
            orientation = RadioGroup.VERTICAL
        }

        RendererSettingWayland.options.forEachIndexed { index, renderer ->
           rendererGroup.addView(RadioButton(context).apply {
               id = ID_RENDERER_BASE + index
               text = renderer.label
               isChecked = currentRenderer == renderer.value
           })
        }

        root.addView(rendererGroup)

        root.addView(TextView(context).apply {
            text = "Buffer mode"
            textSize = 16f
            setPadding(0, context.dp(16), 0, context.dp(4))
        })

        val bufferGroup = RadioGroup(context).apply {
            orientation = RadioGroup.VERTICAL
        }

        bufferGroup.addView(RadioButton(context).apply {
            id = ID_DMABUF
            text = "DMA-BUF"
            isChecked = currentMode == WaylandBridge.BUFFER_DMABUF
        })

        bufferGroup.addView(RadioButton(context).apply {
            id = ID_SHM
            text = "SHM (CPU)"
            isChecked = currentMode == WaylandBridge.BUFFER_SHM
        })

        root.addView(bufferGroup)

        root.addView(TextView(context).apply {
            text = "Desktop scale"
            textSize = 16f
            setPadding(0, context.dp(16), 0, context.dp(4))
        })

        val scaleGroup = RadioGroup(context).apply {
            orientation = RadioGroup.VERTICAL
        }

        scaleValues.forEachIndexed { index, scale ->
            scaleGroup.addView(RadioButton(context).apply {
                id = ID_SCALE_BASE + index
                text = "$scale%"
                isChecked = currentScale == scale
            })
        }

        root.addView(scaleGroup)

        AlertDialog.Builder(context)
            .setTitle("Wayland Settings")
            .setView(root)
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Apply") { _, _ ->

                val selectedMode = when (bufferGroup.checkedRadioButtonId) {
                    ID_SHM -> WaylandBridge.BUFFER_SHM
                    else -> WaylandBridge.BUFFER_DMABUF
                }

                val selectedScale = scaleValues.getOrElse(
                    scaleGroup.checkedRadioButtonId - ID_SCALE_BASE
                ) {
                    currentScale
                }

                val selectedRenderer = RendererSettingWayland.options
                    .getOrNull(
                        rendererGroup.checkedRadioButtonId - ID_RENDERER_BASE
                    )
                    ?.value ?: currentRenderer

                val rendererChanged = selectedRenderer != currentRenderer
                val runtimeChanged =
                    selectedMode != currentMode ||
                    selectedScale != currentScale

                if (!rendererChanged && !runtimeChanged) {
                    return@setPositiveButton
                }

                // AFTER
                // CONTEXT NOTE:
                // Renderer, buffer, dan scale memengaruhi konfigurasi runtime.
                // Karena itu semua perubahan tersebut harus melewati restart Wayland.
                //
                // VirGL host harus tersedia SEBELUM native Wayland host dimulai,
                // sebab wayland.c akan memvalidasi dan bind-mount virgl-run/tvgd.sock.

                val appContext = context.applicationContext

                val rendererChanged = selectedRenderer != currentRenderer
                val runtimeChanged =
                    selectedMode != currentMode ||
                    selectedScale != currentScale

                val configurationChanged = rendererChanged || runtimeChanged

                if (!configurationChanged) {
                    return@setPositiveButton
                }

                val wasVirglRunning = VirglHostController.isRunning()
                var virglStartedByThisApply = false

                try {
                     // PHASE 1:
                     // Siapkan payload dan jalankan Android-side VirGL host.
                     // start() menunggu tvgd.sock sebelum mengembalikan hasil.
                     if (selectedRenderer == RendererSettingWayland.RENDERER_VIRGL) {

                        if (selectedMode == WaylandBridge.BUFFER_DMABUF) {
                            GbmShimRuntime.prepare(appContext)
                        }

                        if (!wasVirglRunning) {
                            VirglHostController.start(appContext)
                            virglStartedByThisApply = true
                        }
                     }

                     // PHASE 2:
                     // Simpan renderer sebelum restart agar wayland.c membaca
                     // pilihan terbaru ketika native host melakukan setup.
                     if (rendererChanged) {
                         RendererSettingWayland.saveRenderer(
                             appContext,
                             selectedRenderer
                         )
                     }

                     // PHASE 3:
                     // Renderer change juga wajib restart, bukan hanya buffer/scale.
                     val started = WaylandBridge.restart(
                         context = appContext,
                         bufferMode = selectedMode,
                         desktopScalePercent = selectedScale
                     )

                     if (!started) {
                         // Rollback renderer preference jika native restart gagal.
                         if (rendererChanged) {
                             RendererSettingWayland.saveRenderer(
                                 appContext,
                                 currentRenderer
                         )
                      }

                      // Hanya hentikan server jika proses baru dibuat oleh Apply ini.
                      if (virglStartedByThisApply) {
                          VirglHostController.stop()
                      }

                      Toast.makeText(
                          context,
                          "Wayland restart failed. Previous configuration restored.",
                          Toast.LENGTH_LONG
                      ).show()

                      return@setPositiveButton
                   }

                   // PHASE 4:
                   // Jika berpindah dari VirGL ke renderer lain, server host
                   // dihentikan setelah restart berhasil.
                   if (
                       currentRenderer == RendererSettingWayland.RENDERER_VIRGL &&
                       selectedRenderer != RendererSettingWayland.RENDERER_VIRGL
                   ) {
                       VirglHostController.stop()
                   }

                   Toast.makeText(
                       context,
                           "Renderer: $selectedRenderer\n" +
                           "Buffer: $selectedMode\n" +
                           "Scale: $selectedScale%",
                       Toast.LENGTH_LONG
                   ).show()

               } catch (e: Exception) {

                   // Rollback konfigurasi renderer apabila proses persiapan
                   // atau restart melempar exception.
                   if (rendererChanged) {
                       RendererSettingWayland.saveRenderer(
                           appContext,
                           currentRenderer
                       )
                   }

                   if (virglStartedByThisApply) {
                        VirglHostController.stop()
                   }

                   android.util.Log.e(
                       "FloatingSettingWayland",
                       "Failed to apply Wayland renderer configuration",
                       e
                   )

                   Toast.makeText(
                       context,
                       "Failed to apply renderer: ${e.message}",
                       Toast.LENGTH_LONG
                   ).show()
                }
            .show()
    }

    private fun Context.dp(value: Int): Int =
        (value * resources.displayMetrics.density).toInt()

    private const val ID_DMABUF = 101
    private const val ID_SHM = 102
    private const val ID_SCALE_BASE = 200
    private const val ID_RENDERER_BASE = 300
}
