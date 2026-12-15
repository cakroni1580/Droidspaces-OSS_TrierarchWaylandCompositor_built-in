package com.droidspaces.app.wayland

import android.content.Context
import java.io.File
import java.io.FileOutputStream

/**
 * Context:
 * Handles Android-side VirGL payload deployment only.
 *
 * Native host lifecycle is managed by RendererSettingWayland.
 * This class does not invoke NativePtyBridge.
 */
object VirglHostController {

    private const val ASSET_ROOT = "virgl/arm64-v8a"

    data class HostRuntime(
        val payload: File,
        val runtime: File
    )

    private val angleLibraries = listOf(
        "libEGL_angle.so",
        "libGLESv1_CM_angle.so",
        "libGLESv2_angle.so",
        "libfeature_support_angle.so"
    )
    /**
     * CONTEXT NOTE:
     * Menyiapkan seluruh payload VirGL agar tersedia untuk runtime Droidspaces.
     * Tidak menjalankan binary maupun memuat library ke proses Android.
     */
    @JvmStatic
    fun prepareVirglPayload(context: Context): VirglHostController.HostRuntime {
        return VirglHostController.prepare(context)
    }

    /**
     * Extracts VirGL payload and prepares runtime directory.
     */
    @Synchronized
    fun prepare(context: Context): HostRuntime {
        val appContext = context.applicationContext

        val payload = File(appContext.filesDir, "virgl")
        extractPayload(appContext, payload)

        val runtime = File(appContext.filesDir, "virgl-run")
            .apply { mkdirs() }

        check(runtime.isDirectory) {
            "Unable to create the VirGL runtime directory"
        }

        return HostRuntime(
            payload = payload,
            runtime = runtime
        )
    }

    private fun extractPayload(
        context: Context,
        payload: File
    ) {
        copyAsset(
            context,
            "$ASSET_ROOT/virgl_test_server_android",
            File(payload, "bin/virgl_test_server_android")
        )

        copyAsset(
            context,
            "$ASSET_ROOT/virgl_render_server",
            File(payload, "bin/virgl_render_server")
        )

        copyAsset(
            context,
            "$ASSET_ROOT/libvirglrenderer.so",
            File(payload, "lib/libvirglrenderer.so")
        )

        copyAsset(
            context,
            "$ASSET_ROOT/libepoxy.so",
            File(payload, "lib/libepoxy.so")
        )

        angleLibraries.forEach { library ->
            copyAsset(
                context,
                "$ASSET_ROOT/angle/vulkan/$library",
                File(payload, "angle/vulkan/$library")
            )
        }
    }

    private fun copyAsset(
        context: Context,
        assetPath: String,
        destination: File
    ) {
        destination.parentFile?.mkdirs()

        context.assets.open(assetPath).use { input ->
            FileOutputStream(destination).use { output ->
                input.copyTo(output)
            }
        }
    }
}
