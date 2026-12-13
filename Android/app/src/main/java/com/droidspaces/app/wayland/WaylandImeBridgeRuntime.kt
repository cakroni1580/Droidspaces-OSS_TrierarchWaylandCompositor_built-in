
package com.droidspaces.app.wayland

import android.content.Context
import java.io.File

/** Installs guest-side IME and DMA-BUF runtime executables. */
object WaylandImeBridgeRuntime {
    private const val assetPath =
        "wayland-ime/arm64-v8a/trierarch-wayland-ime-bridge"
    private const val fileName = "trierarch-wayland-ime-bridge"

    private const val dmabufDeviceReportAssetPath =
        "wayland-dmabuf/arm64-v8a/trierarch-dmabuf-device-report"
    private const val dmabufDeviceReportFileName =
        "trierarch-dmabuf-device-report"

    /**
     * Installs both guest executables before Wayland session startup.
     * Returns the IME bridge executable.
     */
    fun executable(context: Context): File {
        val directory = File(context.filesDir, "wayland/runtime/ime")
        prepareDirectory(directory)

        val imeBridge = install(
            context, directory, assetPath, fileName
        )

        install(
            context,
            directory,
            dmabufDeviceReportAssetPath,
            dmabufDeviceReportFileName,
        )

        return imeBridge
    }

    fun dmabufDeviceReport(context: Context): File =
        File(
            File(context.filesDir, "wayland/runtime/ime"),
            dmabufDeviceReportFileName,
        )

    private fun prepareDirectory(directory: File) {
        check(directory.isDirectory || directory.mkdirs()) {
            "Unable to create Wayland IME runtime directory"
        }

        check(directory.setReadable(true, false))
        check(directory.setWritable(true, false))
        check(directory.setExecutable(true, false))
    }

    private fun install(
        context: Context,
        directory: File,
        assetPath: String,
        fileName: String,
    ): File {
        val destination = File(directory, fileName)
        val temporary = File(
            directory,
            ".$fileName.${System.nanoTime()}.tmp",
        )

        try {
            context.assets.open(assetPath).use { input ->
                temporary.outputStream().use(input::copyTo)
            }

            check(temporary.renameTo(destination)) {
                "Unable to install $fileName"
            }

            check(destination.setReadable(true, false)) {
                "Unable to make $fileName readable"
            }

            check(destination.setExecutable(true, false)) {
                "Unable to make $fileName executable"
            }

            return destination
        } finally {
            // Remove incomplete temporary files if installation fails.
            temporary.delete()
        }
    }

    fun socket(context: Context): File =
        File(context.filesDir, "wayland/runtime/ime/trierarch-ime.sock")

    fun clipboardSocket(context: Context): File =
        File(context.filesDir, "wayland/runtime/ime/trierarch-clipboard.sock")

    fun state(context: Context): File =
        File(context.filesDir, "wayland/runtime/ime/trierarch-ime-state")
}
