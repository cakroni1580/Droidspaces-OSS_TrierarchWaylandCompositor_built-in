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
    private const val KEY_RENDERER_ENVIRONMENT = "renderer_environment"

    private const val ENV_BEGIN = "# BEGIN DROIDSPACES TRIERARCH RENDERER"
    private const val ENV_END = "# END DROIDSPACES TRIERARCH RENDERER"

    const val RENDERER_AUTO = "auto"
    const val RENDERER_LLVMPIPE = "llvmpipe"
    const val RENDERER_VIRGL = "virgl"
    const val RENDERER_VENUS = "venus"
    const val RENDERER_ADRENO = "adreno"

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
   @Synchronized
   fun initializeDefaults(context: Context) {
       val prefs = preferences(context)

       val renderer = prefs.getString(
           KEY_GRAPHICS_RENDERER,
           RENDERER_AUTO
       )?.takeIf {
           it in supportedRenderers
       } ?: RENDERER_AUTO

       val buffer = prefs.getString(
           "buffer_mode",
           "dmabuf"
       )?.takeIf {
           it == "shm" || it == "dmabuf"
       } ?: "dmabuf"

       val editor = prefs.edit()
       var changed = false

       if (!prefs.contains(KEY_GRAPHICS_RENDERER)) {
           editor.putString(KEY_GRAPHICS_RENDERER, renderer)
           changed = true
       }

       if (!prefs.contains(KEY_RENDERER_ENVIRONMENT)) {
           editor.putString(
               KEY_RENDERER_ENVIRONMENT,
               buildRendererEnvironmentBlock(renderer, buffer)
           )
           changed = true
       }

       if (changed) {
           editor.apply()

           android.util.Log.i(
               "RendererSettingWayland",
               "Renderer defaults initialized: " +
                   "renderer=$renderer buffer=$buffer"
           )
       }
    }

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

        val buffer = WaylandBridge.savedBufferMode(context)

        // CONTEXT NOTE:
        // Renderer preference dan hasil environment disimpan bersama.
        // Tidak ada lagi penulisan renderer environment ke .env container.
        preferences(context).edit()
            .putString(KEY_GRAPHICS_RENDERER, renderer)
            .putString(
                KEY_RENDERER_ENVIRONMENT,
                buildRendererEnvironmentBlock(renderer, buffer)
            )
            .apply()
    }
    /**
     * Generates guest environment using saved renderer and buffer mode.
     */
    @JvmStatic
    fun rendererEnvironment(context: Context): List<String> {
       val renderer = savedRenderer(context)
       val buffer = WaylandBridge.savedBufferMode(context)
       return buildRendererEnvironment(
           renderer = renderer,
           buffer = buffer
       )
    }

    /**
     * CONTEXT NOTE:
     * Environment disimpan sebagai satu string di SharedPreferences.
     * Marker dipertahankan sebagai pembatas konfigurasi renderer.
     */
    private fun buildRendererEnvironmentBlock(
        renderer: String,
        buffer: String
    ): String {
        return buildString {
            appendLine(ENV_BEGIN)

            buildRendererEnvironment(renderer, buffer).forEach {
                appendLine(it)
            }

            append(ENV_END)
        }
    }

    private fun buildRendererEnvironment(
       renderer: String,
        buffer: String
    ): List<String> {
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
                    // CONTEXT NOTE:
                    // Official Trierarch VirGL guest contract.
                    // Socket must point to the per-session vtest socket
                    // exposed through the container bind mount.
                    add("LIBGL_ALWAYS_SOFTWARE=1")
                    add("GALLIUM_DRIVER=virpipe")
                    add("VTEST_SOCKET_NAME=$VIRGL_SOCKET")
                    add("VTEST_RENDERER_SOCKET_NAME=$VIRGL_SOCKET")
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

    /**
     * Memperbarui environment ketika buffer mode berubah.
     */
    @JvmStatic
    fun syncRendererEnvironment(context: Context) {
        val renderer = savedRenderer(context)
        val buffer = WaylandBridge.savedBufferMode(context)

        preferences(context).edit()
            .putString(
                KEY_RENDERER_ENVIRONMENT,
                buildRendererEnvironmentBlock(renderer, buffer)
            )
            .apply()
    }

    @JvmStatic
   fun savedRendererEnvironment(context: Context): String {
       val renderer = savedRenderer(context)
       val buffer = WaylandBridge.savedBufferMode(context)
       val prefs = preferences(context)

       return prefs.getString(KEY_RENDERER_ENVIRONMENT, null)
           ?: buildRendererEnvironmentBlock(renderer, buffer)
   }
}
