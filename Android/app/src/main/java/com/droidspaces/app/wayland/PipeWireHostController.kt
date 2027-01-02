package com.droidspaces.app.wayland

import android.content.Context
import android.util.Log
import java.io.File
import java.io.IOException
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants

object PipeWireHostController {

    private const val TAG = "PipeWireHost"
    private const val ASSET_ROOT = "pipewire/arm64-v8a"

    private val children = mutableListOf<Process>()

    private val components = listOf(
        "pipewire",
        "wireplumber",
        "aaudio-sink",
        "pipewire-pulse"
    )
    private fun cleanupSockets(runtime: File) {
        val names = listOf(
            "pipewire-0",
            "pipewire-0.lock",
            "pipewire-0-manager",
            "pipewire-0-manager.lock",
            "pulse/native",
            "pulse/native.lock"
        )

        for (name in names) {
            val path = File(runtime, name)

            try {
                // lstat mendeteksi entry termasuk dangling symlink.
                Os.lstat(path.absolutePath)

                check(path.delete()) {
                    "Cannot delete stale runtime entry: $path"
                }

                Log.i(TAG, "Removed stale runtime entry: $path")

            } catch (e: ErrnoException) {
                if (e.errno != OsConstants.ENOENT) {
                    throw IOException(
                        "Cannot inspect runtime entry: $path",
                        e
                    )
                }
            }
        }
    }

    /*
     * CONTEXT NOTE:
     * Blocking startup. Jalankan dari worker thread
     * milik WaylandForegroundService, bukan main thread.
     */
    @Synchronized
    fun start(context: Context): File {

        val payload = File(context.filesDir, "pipewire")
        val runtime = File(context.filesDir, "pipewire-run")

        Log.i(TAG, "Starting fresh PipeWire host")
        
        stop()

        check(runtime.isDirectory || runtime.mkdirs()) {
           "Cannot create PipeWire runtime: $runtime"
        }

        cleanupSockets(runtime)

        Log.i(TAG, "PipeWire runtime prepared: $runtime")

        check(
            context.assets.list(ASSET_ROOT)
                .orEmpty().isNotEmpty()
        ) {
            "PipeWire Android runtime is not packaged"
        }

        Log.i(TAG, "Deploying PipeWire payload")

        copyTree(context, ASSET_ROOT, payload)

        val bin = File(payload, "bin")
        val lib = File(payload, "lib")
        val spa = File(lib, "spa-0.2")

        val config = File(runtime, "config")
        val share = File(runtime, "share")
        val pulse = File(runtime, "pulse")

        for (component in components) {
            check(File(bin, component).isFile) {
                "Missing PipeWire binary: $component"
            }
        }

        for (name in listOf(
            "libpipewire-0.3.so",
            "libspa-support.so",
            "libspa-audioconvert.so"
        )) {
            check(File(lib, name).isFile) {
                "Missing PipeWire library: $name"
            }
        }

        for (dir in listOf(runtime, config, share, pulse)) {
            check(dir.isDirectory || dir.mkdirs()) {
                "Cannot create directory: $dir"
            }
        }
        runtime.setReadable(true, false)
        runtime.setExecutable(true, false)
        pulse.setReadable(true, false)
        pulse.setExecutable(true, false)
        android.system.Os.chmod(runtime.absolutePath, 0x1C9) // 0711
        android.system.Os.chmod(pulse.absolutePath, 0x1C9)   // 0711

        /*
         * CONTEXT NOTE:
         * WirePlumber membutuhkan Lua scripts,
         * configuration dan shared data.
         */
        val archive = File(
            payload,
            "share/wireplumber-share.tar"
        )

        check(archive.isFile) {
            "Missing WirePlumber share archive"
        }

        unpackShare(archive, share)

        writeConfigs(runtime, config)

        val log = File(runtime, "pipewire_host.log")

        val linker = if (
            android.os.Process.is64Bit()
        ) {
            "/system/bin/linker64"
        } else {
            "/system/bin/linker"
        }

        val libraryPath = listOf(
            lib.absolutePath,
            context.applicationInfo.nativeLibraryDir,
            spa.absolutePath,
            "/system/lib64",
            "/system/lib"
        ).joinToString(":")

        /*
         * CONTEXT NOTE:
         * Environment ini khusus proses Android.
         * Tidak diwariskan ke guest melalui pipewire.c.
         */
        val env = mapOf(
            "HOME" to runtime.absolutePath,
            "XDG_RUNTIME_DIR" to runtime.absolutePath,
            "PIPEWIRE_RUNTIME_DIR" to runtime.absolutePath,
            "PULSE_RUNTIME_PATH" to runtime.absolutePath,
            "PIPEWIRE_CONFIG_DIR" to config.absolutePath,
            "PIPEWIRE_MODULE_DIR" to lib.absolutePath,
            "SPA_PLUGIN_DIR" to spa.absolutePath,
            "WIREPLUMBER_CONFIG_DIR" to
                File(share, "wireplumber").absolutePath,
            "WIREPLUMBER_MODULE_DIR" to lib.absolutePath,
            "XDG_DATA_DIRS" to share.absolutePath,
            "LD_LIBRARY_PATH" to libraryPath,
            "PIPEWIRE_DEBUG" to "2,mod.access:5,mod.protocol-pulse:5"
        )

        try {

            // 1. PipeWire server
            val pipewire = spawn(
                linker,
                File(bin, "pipewire"),
                listOf(
                    "-c",
                    File(config, "pipewire.conf").absolutePath
                ),
                runtime,
                env,
                log
            )

            waitForSocket(
                "pipewire",
                pipewire,
                File(runtime, "pipewire-0")
            )

            // 2. WirePlumber
            val wireplumber = spawn(
                linker,
                File(bin, "wireplumber"),
                emptyList(),
                runtime,
                env,
                log
            )

            ensureRunning("wireplumber", wireplumber)

            // 3. Android AAudio sink
            val sink = spawn(
                linker,
                File(bin, "aaudio-sink"),
                listOf(
                    "--node-name", "trierarch-aaudio-sink",
                    "--rate", "48000",
                    "--channels", "2",
                    "--buffer-ms", "120"
                ),
                runtime,
                env,
                log
            )

            ensureRunning("aaudio-sink", sink)

            // 4. PulseAudio compatibility
            val pulseServer = spawn(
                linker,
                File(bin, "pipewire-pulse"),
                listOf(
                    "-c",
                    File(
                        config,
                        "pipewire-pulse.conf"
                    ).absolutePath
                ),
                runtime,
                env,
                log
            )

            waitForSocket(
                "pipewire-pulse",
                pulseServer,
                File(pulse, "native")
            )

            check(children.all { it.isAlive }) {
                "A PipeWire component exited during startup"
            }
            Log.i(TAG, "PipeWire host started")
            return runtime

        } catch (e: Exception) {

            Log.e(TAG, "PipeWire startup failed", e)

            stop()

            throw e
        }
    }

    /*
     * CONTEXT NOTE:
     * PipeWire lifecycle dimiliki Kotlin controller.
     * Tidak membutuhkan JNI khusus PipeWire.
     */
    @Synchronized
    fun stop() {

        Log.i(TAG, "Stopping PipeWire host")

        // Kirim terminate dalam urutan terbalik.
        for (child in children.asReversed()) {
            if (child.isAlive) {
                child.destroy()
            }
        }

        // Pastikan seluruh process benar-benar berhenti.
        for (child in children.asReversed()) {

            try {

                if (!child.waitFor(
                        500,
                        java.util.concurrent.TimeUnit.MILLISECONDS
                    )
                ) {
                    child.destroyForcibly()

                    check(
                        child.waitFor(
                            2000,
                            java.util.concurrent.TimeUnit.MILLISECONDS
                        )
                    ) {
                        "Cannot terminate PipeWire child process"
                    }
                }

            } catch (e: InterruptedException) {

                child.destroyForcibly()
                Thread.currentThread().interrupt()

                throw IOException(
                    "PipeWire shutdown interrupted",
                    e
                )
            }
        }
        children.clear()
        Log.i(TAG, "PipeWire host stopped")
    }
    private fun spawn(
        linker: String,
        executable: File,
        args: List<String>,
        runtime: File,
        env: Map<String, String>,
        log: File
    ): Process {

        val command = mutableListOf(
            linker,
            executable.absolutePath
        )

        command.addAll(args)

        val builder = ProcessBuilder(command)

        builder.directory(runtime)
        builder.redirectErrorStream(true)
        builder.redirectOutput(
            ProcessBuilder.Redirect.appendTo(log)
        )

        builder.environment().putAll(env)

        val process = builder.start()

        children.add(process)

        Log.i(
            TAG,
            "Started ${executable.name}"
        )

        return process
    }

    private fun waitForSocket(
        name: String,
        process: Process,
        socket: File
    ) {

        val deadline =
            android.os.SystemClock.elapsedRealtime() + 5000

        while (
            android.os.SystemClock.elapsedRealtime() < deadline
        ) {

            check(process.isAlive) {
                "$name exited: ${process.exitValue()}"
            }

            if (socketReady(socket)) {

                android.system.Os.chmod(socket.absolutePath, 0x1B6)

                Log.i(TAG, "$name socket ready: $socket")

                return
            }

            Thread.sleep(50)
        }

        throw IOException(
            "Timeout waiting for $name socket: $socket"
        )
    }

    private fun socketReady(socket: File): Boolean {
        return try {
            val stat = android.system.Os.stat(
                socket.absolutePath
            )

            if (!android.system.OsConstants.S_ISSOCK(stat.st_mode)) {
                return false
            }

            android.system.Os.chmod(socket.absolutePath, 0x1B6) // 0666

            android.net.LocalSocket().use { client ->
                client.connect(
                    android.net.LocalSocketAddress(
                        socket.absolutePath,
                        android.net.LocalSocketAddress.Namespace.FILESYSTEM
                    )
                )
            }

            true
        } catch (_: Exception) {
            false
        }
    }

    private fun ensureRunning(
        name: String,
        process: Process
    ) {

        Thread.sleep(300)

        check(process.isAlive) {
            "$name exited: ${process.exitValue()}"
        }
    }
    /*
     * CONTEXT NOTE:
     * Archive berasal dari APK sendiri, bukan input guest.
     * Extract hanya ke runtime share milik host.
     */
    private fun unpackShare(
        archive: File,
        destination: File
    ) {

        val process = ProcessBuilder(
            "/system/bin/tar",
            "-xf",
            archive.absolutePath,
            "-C",
            destination.absolutePath
        )
            .redirectErrorStream(true)
            .redirectOutput(
                ProcessBuilder.Redirect.appendTo(
                    File(
                        destination.parentFile,
                        "pipewire_host.log"
                    )
                )
            )
            .start()

        check(process.waitFor() == 0) {
            "Cannot extract WirePlumber share archive"
        }
    }

    private fun copyTree(
        context: Context,
        assetPath: String,
        destination: File
    ) {

        val children = context.assets
            .list(assetPath)
            .orEmpty()

        if (children.isEmpty()) {

            destination.parentFile?.mkdirs()

            context.assets.open(assetPath).use { input ->
                destination.outputStream().use { output ->
                    input.copyTo(output)
                }
            }

            return
        }

        check(destination.isDirectory || destination.mkdirs()) {
            "Cannot create payload directory: $destination"
        }

        children.forEach { child ->

            copyTree(
                context,
                "$assetPath/$child",
                File(destination, child)
            )
        }
    }

    private fun writeConfigs(
        runtime: File,
        config: File
    ) {

        val spaLibs = """
            context.spa-libs = {
                support.* = support/libspa-support
                audio.convert.* = audioconvert/libspa-audioconvert
                audio.adapt = audioconvert/libspa-audioconvert
                audio.mixer.* = audiomixer/libspa-audiomixer
            }
        """.trimIndent()

        File(config, "pipewire.conf").writeText(
            """
            context.properties = {
                core.daemon = true
                core.name = pipewire-0
                default.clock.rate = 48000
                default.clock.allowed-rates = [ 48000 ]
                default.clock.quantum = 1024
                link.max-buffers = 16
                mem.warn-mlock = false
            }

            $spaLibs

            context.modules = [
                { name = libpipewire-module-rt flags = [ ifexists nofail ] }
                { name = libpipewire-module-protocol-native }
                { name = libpipewire-module-profiler flags = [ ifexists nofail ] }
                { name = libpipewire-module-metadata }
                { name = libpipewire-module-spa-device-factory }
                { name = libpipewire-module-spa-node-factory }
                { name = libpipewire-module-client-node }
                { name = libpipewire-module-client-device }
                { name = libpipewire-module-access args = {
                    access.socket = {
                        pipewire-0 = "unrestricted"
                        pipewire-0-manager = "unrestricted"
                    }
                } }
                { name = libpipewire-module-adapter }
                { name = libpipewire-module-link-factory }
            ]

            context.objects = [
                { factory = spa-node-factory
                    args = {
                        factory.name = support.node.driver
                        node.name = Dummy-Driver
                        node.group = pipewire.dummy
                        node.sync-group = sync.dummy
                        priority.driver = 200000
                    }
                }
                { factory = spa-node-factory
                    args = {
                        factory.name = support.node.driver
                        node.name = Freewheel-Driver
                        priority.driver = 190000
                        node.group = pipewire.freewheel
                        node.sync-group = sync.dummy
                        node.freewheel = true
                    }
                }
            ]
            """.trimIndent()
        )

        File(config, "client.conf").writeText(
            """
            context.properties = {
                application.name = trierarch-pipewire-aaudio-sink
            }

            $spaLibs

            context.modules = [
                { name = libpipewire-module-protocol-native }
                { name = libpipewire-module-client-node }
                { name = libpipewire-module-adapter }
            ]
            """.trimIndent()
        )

        val pulseSocket = File(runtime, "pulse/native")

        File(config, "pipewire-pulse.conf").writeText(
            """
            context.properties = {
                mem.warn-mlock = false
            }

            $spaLibs

            context.modules = [
                { name = libpipewire-module-rt flags = [ ifexists nofail ] }
                { name = libpipewire-module-protocol-native }
                { name = libpipewire-module-client-node }
                { name = libpipewire-module-adapter }
                { name = libpipewire-module-metadata }
                { name = libpipewire-module-protocol-pulse }
            ]

            pulse.properties = {
                server.address = [ "unix:${pulseSocket.absolutePath}" ]
                pulse.allow-module-loading = false
                pulse.min.req = 256/48000
                pulse.default.req = 960/48000
                pulse.min.quantum = 256/48000
                pulse.idle.timeout = 0
            }

            stream.properties = {
                node.autoconnect = true
                resample.quality = 4
            }

            pulse.cmd = [ ]
            pulse.rules = [ ]
            """.trimIndent()
        )
    }
}
