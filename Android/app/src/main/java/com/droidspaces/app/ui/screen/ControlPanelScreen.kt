package com.droidspaces.app.ui.screen

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Dashboard
import androidx.compose.material3.SnackbarHostState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import androidx.lifecycle.viewmodel.compose.viewModel
import com.droidspaces.app.R
import com.droidspaces.app.ui.component.DsSnackbarHost
import com.droidspaces.app.ui.component.EmptyState
import com.droidspaces.app.ui.component.ErrorState
import com.droidspaces.app.ui.component.KernelUnsupportedState
import com.droidspaces.app.ui.component.RootUnavailableState
import com.droidspaces.app.ui.component.RunningContainerCard
import com.droidspaces.app.ui.util.AnimatedListEntry
import com.droidspaces.app.ui.util.LoadingContent
import com.droidspaces.app.ui.util.rememberAnimatedEntries
import com.droidspaces.app.ui.util.showError
import com.droidspaces.app.ui.util.showSuccess
import com.droidspaces.app.ui.viewmodel.ContainerViewModel
import com.droidspaces.app.ui.viewmodel.SystemStatsViewModel
import com.droidspaces.app.util.AnlandUtils
import com.droidspaces.app.util.ContainerOSInfoManager
import kotlinx.coroutines.launch
import androidx.compose.ui.platform.LocalContext
import com.droidspaces.app.R
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.unit.sp
import com.droidspaces.app.util.Constants
import com.droidspaces.app.wayland.WaylandServiceConnection
import com.droidspaces.app.wayland.WaylandNotification
import com.droidspaces.app.util.PreferencesManager
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import android.util.Log
import android.widget.Toast
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * The Panel: every running container with what it uses right now.
 *
 * No PullToRefreshWrapper of its own: MainTabScreen's pager wraps it, and a
 * second wrapper inside the first glitches the gesture.
 */
@Composable
fun ControlPanelScreen(
    isBackendAvailable: Boolean,
    isRootAvailable: Boolean = true,
    isKernelSupported: Boolean = true,
    containerViewModel: ContainerViewModel,
    onNavigateToContainerDetails: (String) -> Unit = {},
    onNavigateToTerminal: (String) -> Unit = {},
    bottomBarInset: Dp = 0.dp,
    // The tabs stay composed, so being composed does not mean being looked at
    isVisible: Boolean = true,
    listState: LazyListState = rememberLazyListState(),
    onNavigateToWaylandDisplay: () -> Unit = {},
    emptyStateBottomInset: Dp = 0.dp,
) {
    val context = LocalContext.current
    val snackbarHostState = remember { SnackbarHostState() }
    val scope = rememberCoroutineScope()
    val systemStatsViewModel: SystemStatsViewModel = viewModel()
    val prefsManager = remember {
        PreferencesManager.getInstance(context.applicationContext)
    }

    val isWaylandEnabled by prefsManager.waylandCompositorEnabledFlow
        .collectAsStateWithLifecycle(
            initialValue = prefsManager.isWaylandCompositorEnabled
        )
    val compositorPrefs = remember {
        context.getSharedPreferences(
            "wayland_compositor",
            android.content.Context.MODE_PRIVATE
        )
    }

    var selectedCompositor by remember {
        mutableStateOf(
             compositorPrefs.getString("selected_compositor", "trierarch")
                 ?: "trierarch"
        )
    }

    val selectCompositor: (String) -> Unit = { compositor ->

        // CONTEXT: Single source of truth untuk Control Panel,
        // notification dan dynamic shortcut.
        val normalized = when (compositor) {
            "zygone" -> "zygone"
            else -> "trierarch"
        }

        // Simpan sebelum pilihan digunakan oleh launcher.
        val saved = compositorPrefs.edit()
            .putString("selected_compositor", normalized)
            .commit()

        if (saved) {
            selectedCompositor = normalized

            Log.i(
                "ControlPanelWayland",
                "Selected compositor=$normalized"
            )
        } else {
            Log.w(
                "ControlPanelWayland",
                "Unable to persist compositor=$normalized"
            )
        }
    }

    val hasRunningTrierarch = containerViewModel.containerList.any {
        it.isRunning &&
            it.enableWayland &&
            !it.enableAnland
    }

    val hasRunningZygone = containerViewModel.containerList.any {
        it.isRunning &&
            it.enableZygone &&
            !it.enableAnland
    }

    val hasRunningWayland = hasRunningTrierarch || hasRunningZygone
    LaunchedEffect(
        hasRunningTrierarch,
        hasRunningZygone
    ) {
        val target = when {
            hasRunningTrierarch && !hasRunningZygone ->
                "trierarch"

            hasRunningZygone && !hasRunningTrierarch ->
                "zygone"

            else -> null
        }

        if (target != null && selectedCompositor != target) {
            selectCompositor(target)
        }
    }

    LaunchedEffect(
        selectedCompositor,
        isWaylandEnabled,
        hasRunningZygone,
        Constants.isArm64
    ) {
        if (
            Constants.isArm64 &&
            isWaylandEnabled &&
            hasRunningZygone &&
            selectedCompositor == "zygone"
        ) {
            WaylandNotification.publishZygone(context)
        } else {
            WaylandNotification.clearZygone(context)
        }
    }

    val runningContainers = containerViewModel.containerList.filter { it.isRunning }
    val entries = rememberAnimatedEntries(runningContainers, containerViewModel.isFirstLoad) { it.name }

    // Starts over whenever another set of containers runs, and stops while nobody looks
    val lifecycleOwner = LocalLifecycleOwner.current
    DisposableEffect(context) {
        WaylandServiceConnection.connect(context)

        onDispose {
            WaylandServiceConnection.disconnect()
        }
    }

    // Refresh state ketika Control Panel kembali aktif.
    LaunchedEffect(lifecycleOwner) {
        lifecycleOwner.lifecycle.repeatOnLifecycle(
            Lifecycle.State.STARTED
        ) {
            WaylandServiceConnection.refreshState()
        }
    }
    LaunchedEffect(runningContainers, isVisible) {
        if (isVisible) lifecycleOwner.lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
            launch { ContainerOSInfoManager.endRunsThatAreOver() }
            // A container that died on its own (poweroff inside it) is only noticed by
            // this poll, so it has to tell the list, or its card stays up with no stats.
            systemStatsViewModel.monitorContainers(runningContainers, onStopped = containerViewModel::refresh)
        }
    }

    val openAnland = { name: String, socket: String ->
        if (!AnlandUtils.launchWindow(context, name, socket)) {
            scope.showError(snackbarHostState, context.getString(R.string.anland_not_installed))
        }
    }

    val addressCopied = { address: String ->
        // One held right after another: what the clipboard has now, and not in four seconds
        snackbarHostState.currentSnackbarData?.dismiss()
        scope.showSuccess(snackbarHostState, context.getString(R.string.address_copied, address))
    }

    Box(Modifier.fillMaxSize()) {
        // The bar floats over the page, so what is centred is centred in what is left
        val page = Modifier.padding(bottom = bottomBarInset)
        val usable = isRootAvailable && isBackendAvailable && isKernelSupported
        // The saved list a new start shows does not know what runs
        LoadingContent(usable && entries.isEmpty() && containerViewModel.isFirstLoad, indicatorModifier = page) {
            when {
                !isRootAvailable -> RootUnavailableState(page)
                !isBackendAvailable -> ErrorState(modifier = page)
                !isKernelSupported -> KernelUnsupportedState(page)
                entries.isEmpty() -> EmptyState(
                    icon = Icons.Outlined.Dashboard,
                    title = stringResource(R.string.no_containers_running),
                    description = stringResource(R.string.start_container_first),
                    modifier = page
                )
                else -> LazyColumn(
                    Modifier.fillMaxSize(),
                    state = listState,
                    contentPadding = PaddingValues(top = 8.dp, bottom = bottomBarInset + 4.dp)
                ) {
                    items(entries, key = { it.key }) { entry ->
                        val name = entry.item.name
                        // A reading comes every two seconds, and only the card it is about draws again
                        val live by remember(name) { derivedStateOf { ContainerOSInfoManager.live[name] } }
                        AnimatedListEntry(entry) {
                            RunningContainerCard(name, live, live == null && !ContainerOSInfoManager.noAnswer, onNavigateToContainerDetails, onNavigateToTerminal, openAnland, addressCopied)
                        }
                        // Wayland display card — shown on arm64 when compositor is running
                        val hasWaylandContainer = runningContainers.any {
                            it.enableWayland && !it.enableAnland
                        }
                        if (
                           Constants.isArm64 &&
                               isWaylandEnabled &&
                               hasRunningWayland
                        ) {
                           WaylandDisplayCard(
                           selectedCompositor = selectedCompositor,

                           trierarchAvailable = hasRunningTrierarch,
                           zygoneAvailable = hasRunningZygone,

                           trierarchRunning = WaylandServiceConnection.isRunning,
                           onSelectCompositor = selectCompositor,

                           onOpenTrierarch = {
                               if (prefsManager.isWaylandCompositorEnabled) {
                                   onNavigateToWaylandDisplay()
                               } else {
                                   Log.i(
                                       "ControlPanelWayland",
                                       "Display launch ignored: Wayland disabled in Settings"
                                   )

                                   scope.showError(
                                       snackbarHostState,
                                       "Wayland compositor is disabled in Settings"
                                   )
                                }
                             }
                          )
                       }
                    }
                }
            }
        }

        DsSnackbarHost(
            hostState = snackbarHostState,
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = bottomBarInset + 16.dp)
        )
    }
}

// BEFORE:
// Selector Trierarch/Zygone selalu tampil.

// AFTER:
// CONTEXT NOTE:
// Selector hanya muncul ketika kedua compositor aktif.
// Jika hanya satu aktif, langsung tampilkan action compositor tersebut.

@Composable
private fun WaylandDisplayCard(
    selectedCompositor: String,
    trierarchAvailable: Boolean,
    zygoneAvailable: Boolean,
    trierarchRunning: Boolean,
    onSelectCompositor: (String) -> Unit,
    onOpenTrierarch: () -> Unit,
) {
    val showSelector = trierarchAvailable && zygoneAvailable

    // CONTEXT NOTE:
    // Resolve langsung agar UI tidak menunggu LaunchedEffect
    // menyimpan pilihan otomatis ke SharedPreferences.
    val activeCompositor = when {
        trierarchAvailable && !zygoneAvailable ->
            "trierarch"

        zygoneAvailable && !trierarchAvailable ->
            "zygone"

        else -> selectedCompositor
    }

    Surface(
        shape = RoundedCornerShape(20.dp),
        color = MaterialTheme.colorScheme.surfaceContainer,
        border = BorderStroke(
            1.dp,
            MaterialTheme.colorScheme.outlineVariant
        ),
        modifier = Modifier.fillMaxWidth(),
        tonalElevation = 1.dp
    ) {
        Column(
            modifier = Modifier.padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                Icon(
                    imageVector = Icons.Default.DesktopWindows,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(26.dp)
                )

                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        "Wayland Display",
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.SemiBold
                    )

                    Text(
                        text = if (showSelector) {
                            "Select the compositor used by the display"
                        } else {
                            "Active compositor: ${
                                if (activeCompositor == "zygone")
                                    "Zygone"
                                else
                                    "Trierarch"
                            }"
                        },
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
            }

            // CONTEXT NOTE:
            // Selector manual hanya diperlukan jika kedua
            // compositor tersedia dari container yang running.
            if (showSelector) {
                Text(
                    "Compositor",
                    style = MaterialTheme.typography.labelLarge
                )

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    FilterChip(
                        selected = activeCompositor == "trierarch",
                        onClick = {
                            onSelectCompositor("trierarch")
                        },
                        label = { Text("Trierarch") },
                        modifier = Modifier.weight(1f)
                    )

                    FilterChip(
                        selected = activeCompositor == "zygone",
                        onClick = {
                            onSelectCompositor("zygone")
                        },
                        label = { Text("Zygone") },
                        modifier = Modifier.weight(1f)
                    )
                }
            }

            // CONTEXT NOTE:
            // Action tetap menggunakan implementasi masing-masing.
            when (activeCompositor) {
                "trierarch" -> {
                    TrierarchDisplayAction(
                        running = trierarchRunning,
                        onOpenDisplay = onOpenTrierarch
                    )
                }

                "zygone" -> {
                    ZygoneDisplayAction()
                }
            }
        }
    }
}

@Composable
private fun ZygoneDisplayAction() {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()

    // CONTEXT NOTE:
    // Zygone v1.6.0 binary pada Android host.
    // Integrasi container tetap ditangani oleh zygone.c.
    val zygoneBinary = "/data/local/zygone/bin/zygone"

    var zygoneRunning by remember {
        mutableStateOf<Boolean?>(null)
    }

    var zygonePid by remember {
        mutableStateOf<Int?>(null)
    }

    var checking by remember {
        mutableStateOf(false)
    }

    // CONTEXT NOTE:
    // Periksa status sekali saat card Zygone muncul.
    // Tidak menjalankan daemon, takeover, atau polling.
    LaunchedEffect(Unit) {
        checking = true

        try {
            val pid = withContext(Dispatchers.IO) {
                val process = ProcessBuilder(
                    "su",
                    "-c",
                    "$zygoneBinary status"
                ).redirectErrorStream(true).start()

                val output = process.inputStream
                    .bufferedReader()
                    .use { it.readText() }
                    .trim()

                val exitCode = process.waitFor()

                Log.i(
                    "ControlPanelWayland",
                    "Zygone status: exit=$exitCode output=$output"
                )

                val parsedPid = Regex(
                    """\brunning,\s*pid\s+(\d+)""",
                    RegexOption.IGNORE_CASE
                ).find(output)?.groupValues?.get(1)?.toIntOrNull()

                if (exitCode == 0) parsedPid else null
            }

            zygonePid = pid
            zygoneRunning = pid != null

        } catch (e: kotlinx.coroutines.CancellationException) {
            throw e

        } catch (e: Exception) {
            Log.e(
                "ControlPanelWayland",
                "Zygone status check failed",
                e
            )

            zygonePid = null
            zygoneRunning = false

        } finally {
            checking = false
        }
    }

    Column(
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            Surface(
                shape = RoundedCornerShape(50),
                color = when (zygoneRunning) {
                    true -> MaterialTheme.colorScheme.primary
                    false -> MaterialTheme.colorScheme.error
                    null -> MaterialTheme.colorScheme.outlineVariant
                },
                modifier = Modifier.size(7.dp)
            ) {}

            Text(
                text = when (zygoneRunning) {
                    true -> "Zygone running • PID $zygonePid"
                    false -> "Zygone compositor is not running"
                    null -> "Checking Zygone status..."
                },
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        }

        Button(
            onClick = {
                if (checking) return@Button

                scope.launch {
                    checking = true

                    try {
                        // CONTEXT NOTE:
                        // Validasi status sebelum menjalankan show.
                        val pid = withContext(Dispatchers.IO) {
                            val process = ProcessBuilder(
                                "su",
                                "-c",
                                "$zygoneBinary status"
                            ).redirectErrorStream(true).start()

                            val output = process.inputStream
                                .bufferedReader()
                                .use { it.readText() }
                                .trim()

                            val exitCode = process.waitFor()

                            Log.i(
                                "ControlPanelWayland",
                                "Zygone status: exit=$exitCode output=$output"
                            )

                            val parsedPid = Regex(
                                """\brunning,\s*pid\s+(\d+)""",
                                RegexOption.IGNORE_CASE
                            ).find(output)?.groupValues?.get(1)?.toIntOrNull()

                            if (exitCode == 0) parsedPid else null
                        }

                        zygonePid = pid
                        zygoneRunning = pid != null

                        if (pid == null) {
                            Toast.makeText(
                                context,
                                "Zygone compositor is not running.",
                                Toast.LENGTH_LONG
                            ).show()

                            return@launch
                        }

                        // CONTEXT NOTE:
                        // Hanya menampilkan desktop yang menunggu.
                        // Tidak menjalankan daemon atau takeover.
                        val showResult = withContext(Dispatchers.IO) {
                            val process = ProcessBuilder(
                                "su",
                                "-c",
                                "exec $zygoneBinary show"
                            ).redirectErrorStream(true).start()

                            val output = process.inputStream
                                .bufferedReader()
                                .use { it.readText() }
                                .trim()

                            val exitCode = process.waitFor()

                            Log.i(
                                "ControlPanelWayland",
                                "Zygone show: exit=$exitCode output=$output"
                            )

                            Pair(exitCode, output)
                        }

                        if (showResult.first != 0) {
                            Toast.makeText(
                                context,
                                showResult.second.ifBlank {
                                    "Zygone show failed (exit ${showResult.first})"
                                },
                                Toast.LENGTH_LONG
                            ).show()
                        }

                    } catch (e: kotlinx.coroutines.CancellationException) {
                        throw e

                    } catch (e: Exception) {
                        Log.e(
                            "ControlPanelWayland",
                            "Zygone display action failed",
                            e
                        )

                        Toast.makeText(
                            context,
                            "Unable to run Zygone: ${e.message}",
                            Toast.LENGTH_LONG
                        ).show()

                    } finally {
                        checking = false
                    }
                }
            },
            enabled = !checking,
            modifier = Modifier.fillMaxWidth()
        ) {
            if (checking) {
                CircularProgressIndicator(
                    modifier = Modifier.size(18.dp),
                    strokeWidth = 2.dp
                )
            } else {
                Icon(
                    Icons.Default.OpenInNew,
                    contentDescription = null
                )
            }

            Spacer(Modifier.width(8.dp))

            Text(
                if (checking) "Checking Zygone..."
                else "Tap to Open Display"
            )
        }
    }
} // END ZygoneDisplayAction

// CONTEXT NOTE:
// TrierarchDisplayAction tetap berada di top-level,
// bukan di dalam ZygoneDisplayAction.

@Composable
private fun TrierarchDisplayAction(
    running: Boolean,
    onOpenDisplay: () -> Unit
) {
    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            Surface(
                shape = RoundedCornerShape(50),
                color = if (running) {
                    MaterialTheme.colorScheme.primary
                } else {
                    MaterialTheme.colorScheme.error
                },
                modifier = Modifier.size(7.dp)
            ) {}

            Text(
                text = when {
                    !WaylandServiceConnection.isConnected ->
                        "Connecting to Wayland service..."

                running ->
                    "Trierarch compositor active"

                else ->
                    "Trierarch compositor is not running"
                },
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        }

        Button(
            onClick = onOpenDisplay,
            enabled = true,
            modifier = Modifier.fillMaxWidth()
        ) {
            Icon(Icons.Default.OpenInNew, contentDescription = null)
            Spacer(Modifier.width(8.dp))
            Text("Tap to Open Display")
        }
    }
}

