
package com.droidspaces.app.wayland

import android.content.Context
import java.io.File

/**
 * Installs guest-side IME and DMA-BUF runtime executables.
 *
 * All files are app-owned and exposed to the guest through the
 * existing Wayland runtime bind mount.
 */
object WaylandImeBridgeRuntime {

    private const val ASSET_ROOT = "wayland/runtime/ime"

    private const val IME_ASSET =
        "wayland-ime/arm64-v8a/trierarch-wayland-ime-bridge"
    private const val IME_BINARY = "trierarch-wayland-ime-bridge"

    private const val DMABUF_ASSET =
        "wayland-dmabuf/arm64-v8a/trierarch-dmabuf-device-report"
    private const val DMABUF_BINARY = "trierarch-dmabuf-device-report"

    private const val IME_SOCKET = "trierarch-ime.sock"
    private const val CLIPBOARD_SOCKET = "trierarch-clipboard.sock"
    private const val IME_STATE = "trierarch-ime-state"

    /**
     * Installs both guest executables before Wayland session startup.
     * Returns the IME bridge executable.
     */
    fun executable(context: Context): File {
        val directory = runtimeDirectory(context)

        install(context, directory, IME_ASSET, IME_BINARY)
        install(context, directory, DMABUF_ASSET, DMABUF_BINARY)

        return File(directory, IME_BINARY)
    }

    /** Returns the installed DMA-BUF device report executable. */
    fun dmabufDeviceReport(context: Context): File {
        val executable = File(runtimeDirectory(context), DMABUF_BINARY)

        check(executable.isFile) {
            "DMA-BUF device report executable is not installed"
        }

        return executable
    }

    /**
     * Guest bind-mount runtime directory.
     * Guest processes need traversal and write access for socket/state creation.
     */
    private fun runtimeDirectory(context: Context): File {
        val directory = File(context.filesDir, ASSET_ROOT)

        check(directory.isDirectory || directory.mkdirs()) {
            "Unable to create Wayland IME runtime directory"
        }

        check(directory.setReadable(true, false)) {
            "Unable to make Wayland IME runtime readable"
        }
        check(directory.setWritable(true, false)) {
            "Unable to make Wayland IME runtime writable"
        }
        check(directory.setExecutable(true, false)) {
            "Unable to make Wayland IME runtime traversable"
        }

        return directory
    }

    /**
     * Replaces an APK asset through a temporary file.
     * Existing binary is replaced only after the complete asset is copied.
     */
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
                temporary.outputStream().use { output ->
                    input.copyTo(output)
                    output.fd.sync()
                }
            }

            check(temporary.isFile && temporary.length() > 0L) {
                "Invalid or empty asset: $assetPath"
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
            if (temporary.exists()) {
                temporary.delete()
            }
        }
    }

    /** IME control socket created by the guest bridge. */
    fun socket(context: Context): File =
        File(runtimeDirectory(context), IME_SOCKET)

    /** Clipboard socket served by the bridge's --clipboard mode. */
    fun clipboardSocket(context: Context): File =
        File(runtimeDirectory(context), CLIPBOARD_SOCKET)

    /** Text-input focus state file written by the guest bridge. */
    fun state(context: Context): File =
        File(runtimeDirectory(context), IME_STATE)
}
