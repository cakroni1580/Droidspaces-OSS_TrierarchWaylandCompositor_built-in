package com.droidspaces.app.wayland

import android.content.Context
import java.io.File

/**
 * Context:
 * Menyediakan guest-glibc GBM shim dari APK ke app-private storage.
 *
 * Tidak memasang shim ke Wayland runtime, tidak melakukan bind mount,
 * dan tidak mengeksekusi library.
 */
object GbmShimRuntime {

    private const val ASSET_PATH =
        "gbm-shim/arm64-v8a/libgbm-shim.so"

    private const val FILE_NAME = "libgbm-shim.so"

    /**
     * Mengekstrak GBM shim agar tersedia di direktori aplikasi.
     */
    @Synchronized
    fun prepare(context: Context): File {
        val appContext = context.applicationContext

        val directory = File(appContext.filesDir, "gbm-shim")
        check(directory.isDirectory || directory.mkdirs()) {
            "Unable to create GBM shim directory"
        }

        val destination = File(directory, FILE_NAME)
        val temporary = File(
            directory,
            ".$FILE_NAME.tmp"
        )

        appContext.assets.open(ASSET_PATH).use { input ->
            temporary.outputStream().use { output ->
                input.copyTo(output)
                output.fd.sync()
            }
        }

        check(temporary.renameTo(destination)) {
            temporary.delete()
            "Unable to prepare GBM shim"
        }

        return destination
    }
}
