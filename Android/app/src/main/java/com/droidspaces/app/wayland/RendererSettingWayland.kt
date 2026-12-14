package com.droidspaces.app.wayland

import android.content.Context

/**
 * Context:
 * Renderer configuration is guest-side environment configuration.
 * It does not change the Android host renderer or install guest drivers.
 */
object RendererSettingWayland {

    private const val PREFS_NAME = "wayland_runtime_settings"
    private const val KEY_GRAPHICS_RENDERER = "graphics_renderer"

    const val RENDERER_AUTO = "auto"
    const val RENDERER_LLVMPIPE = "llvmpipe"
    const val RENDERER_VIRGL = "virgl"
    const val RENDERER_VENUS = "venus"
    const val RENDERER_ADRENO = "adreno"

    private const val ENV_BEGIN = "# BEGIN DROIDSPACES TRIERARCH RENDERER"
    private const val ENV_END = "# END DROIDSPACES TRIERARCH RENDERER"

    private const val VIRGL_SOCKET =
        "/run/wayland/socket/tvgd.sock"

    private const val VIRGL_GBM_SHIM =
        "/run/wayland/socket/gbm/libgbm-shim.so"

    private val supportedRenderers = setOf(
        RENDERER_AUTO,
        RENDERER_LLVMPIPE,
        RENDERER_VIRGL,
        RENDERER_VENUS,
        RENDERER_ADRENO
    )

    private val managedEnvironmentKeys = setOf(
        "TRIERARCH_RENDERER",
        "TRIERARCH_BUFFER",
        "LIBGL_ALWAYS_SOFTWARE",
        "GALLIUM_DRIVER",
        "MESA_LOADER_DRIVER_OVERRIDE",
        "TRIERARCH_TVG_SOCKET",
        "VN_DEBUG",
        "TURNIP_KMD",
        "FD_FORCE_KGSL",
        "KWIN_COMPOSE",
        "WLR_RENDERER",
        "QT_QUICK_BACKEND"
    )

    data class RendererOption(
        val value: String,
        val label: String
    )

    val options = listOf(
        RendererOption(RENDERER_AUTO, "Automatic"),
        RendererOption(RENDERER_LLVMPIPE, "LLVMpipe (CPU)"),
        RendererOption(RENDERER_VIRGL, "VirGL"),
        RendererOption(RENDERER_VENUS, "Venus (Vulkan)"),
        RendererOption(RENDERER_ADRENO, "Adreno (KGSL)")
    )

    private fun preferences(context: Context) =
        context.applicationContext.getSharedPreferences(
            PREFS_NAME,
            Context.MODE_PRIVATE
        )

    @JvmStatic
    fun savedRenderer(context: Context): String {
        val value = preferences(context)
            .getString(KEY_GRAPHICS_RENDERER, RENDERER_AUTO)
            ?: RENDERER_AUTO

        return value.takeIf { it in supportedRenderers }
            ?: RENDERER_AUTO
    }

    @JvmStatic
    fun saveRenderer(context: Context, renderer: String) {
        require(renderer in supportedRenderers) {
            "Unsupported Trierarch renderer: $renderer"
        }

        preferences(context).edit()
            .putString(KEY_GRAPHICS_RENDERER, renderer)
            .apply()
    }

    /**
     * Generates guest environment using the selected renderer
     * and the currently saved Wayland buffer mode.
     */
    @JvmStatic
    fun rendererEnvironment(context: Context): List<String> {
        val renderer = savedRenderer(context)
        val buffer = WaylandBridge.savedBufferMode(context)

        return buildList {
            add("TRIERARCH_RENDERER=$renderer")
            add("TRIERARCH_BUFFER=$buffer")

            when (renderer) {
                RENDERER_LLVMPIPE -> {
                    add("LIBGL_ALWAYS_SOFTWARE=1")
                    add("GALLIUM_DRIVER=llvmpipe")
                    add("MESA_LOADER_DRIVER_OVERRIDE=llvmpipe")
                }

                RENDERER_VIRGL -> {
                    add("LIBGL_ALWAYS_SOFTWARE=1")
                    add("GALLIUM_DRIVER=virpipe")
                    add("TRIERARCH_TVG_SOCKET=$VIRGL_SOCKET")

                    if (buffer == WaylandBridge.BUFFER_DMABUF) {
                        add("LD_PRELOAD=$VIRGL_GBM_SHIM")
                    }
                }

                RENDERER_VENUS -> {
                    add("TRIERARCH_TVG_SOCKET=$VIRGL_SOCKET")
                    add("VN_DEBUG=vtest")
                }

                RENDERER_ADRENO -> {
                    add("TURNIP_KMD=kgsl")
                    add("FD_FORCE_KGSL=1")
                }
            }

            if (renderer != RENDERER_VIRGL &&
                renderer != RENDERER_VENUS
            ) {
                add("QT_QUICK_BACKEND=software")
            }

            if (buffer == WaylandBridge.BUFFER_SHM) {
                add("KWIN_COMPOSE=Q")
                add("WLR_RENDERER=pixman")
            }
        }
    }

    @JvmStatic
    fun mergeRendererEnvironment(
        context: Context,
        existing: String
    ): String {
        // CONTEXT NOTE:
        // Hanya isi blok renderer yang boleh diperbarui.
        // Semua karakter di luar blok dipertahankan persis seperti aslinya.

        val beginIndex = existing.indexOf(ENV_BEGIN)
        val endIndex = if (beginIndex >= 0) {
            existing.indexOf(ENV_END, beginIndex + ENV_BEGIN.length)
        } else {
            -1
        }

        val generated = rendererEnvironment(context)

        val managedBlock = buildString {
            appendLine(ENV_BEGIN)
            generated.forEach { line ->
                appendLine(line)
            }
            append(ENV_END)
        }

        // Blok lama ditemukan: hanya ganti rentang blok tersebut.
        if (beginIndex >= 0 && endIndex >= 0) {
            val endExclusive = endIndex + ENV_END.length

            return existing.substring(0, beginIndex) +
                managedBlock +
                existing.substring(endExclusive)
        }

        // Blok belum ada: tambahkan tanpa mengubah isi sebelumnya.
        return buildString {
           append(existing)

           if (existing.isNotEmpty() && !existing.endsWith("\n")) {
               append('\n')
           }

           if (existing.isNotEmpty() && !existing.endsWith("\n\n")) {
               append('\n')
           }

           append(managedBlock)
           append('\n')
       }
   }
}
