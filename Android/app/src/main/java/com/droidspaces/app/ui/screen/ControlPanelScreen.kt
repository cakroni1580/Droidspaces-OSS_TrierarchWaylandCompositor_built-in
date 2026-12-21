package com.droidspaces.app.ui.screen

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.rememberVectorPainter
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.repeatOnLifecycle
import com.droidspaces.app.ui.component.DsSnackbarHost
import com.droidspaces.app.ui.component.EmptyState
import com.droidspaces.app.ui.component.ErrorState
import com.droidspaces.app.ui.component.KernelUnsupportedState
import com.droidspaces.app.ui.component.RootUnavailableState
import com.droidspaces.app.ui.component.PullToRefreshWrapper
import com.droidspaces.app.ui.component.RunningContainerCard
import com.droidspaces.app.ui.util.AnimatedListEntry
import com.droidspaces.app.ui.util.showError
import com.droidspaces.app.ui.util.rememberAnimatedEntries
import com.droidspaces.app.ui.viewmodel.ContainerViewModel
import com.droidspaces.app.ui.viewmodel.SystemStatsViewModel
import com.droidspaces.app.util.AnlandUtils
import com.droidspaces.app.util.TermuxX11Utils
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
 * Control Panel screen - shows system stats and running containers.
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

    val hasRunningWayland = containerViewModel.containerList.any {
        it.isRunning && it.enableWayland &&
             !it.enableTermuxX11 && !it.enableAnland
    }

    // CONTEXT: Zygone tidak memakai WaylandForegroundService.
    // Publikasikan entry saat pilihan dan container memenuhi kondisi ini.
    // Jangan cleanup di onDispose: pindah tab bukan berarti container berhenti.
    LaunchedEffect(
        selectedCompositor,
        isWaylandEnabled,
        hasRunningWayland,
        Constants.isArm64
    ) {
        if (
            Constants.isArm64 &&
            isWaylandEnabled &&
            hasRunningWayland &&
            selectedCompositor == "zygone"
        ) {
            WaylandNotification.publishZygone(context)
        } else {
            WaylandNotification.clearZygone(context)
        }
    }

    // Get running containers - derived from ViewModel state
    val runningContainers = containerViewModel.containerList.filter { it.isRunning }
    val entries = rememberAnimatedEntries(runningContainers) { it.name }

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

    // Poll only while this screen is composed (i.e. the Panel tab is selected)
    // AND the app is in the foreground (Lifecycle STARTED).  repeatOnLifecycle
    // cancels the loop on background / tab-away and restarts it on return, so
    // re-opening the app on the Panel tab resumes polling without a tab switch.
    // Restarts whenever the running container set changes.
    LaunchedEffect(runningContainers) {
        lifecycleOwner.lifecycle.repeatOnLifecycle(Lifecycle.State.STARTED) {
            // A container that died on its own (poweroff inside it) is only noticed by
            // this poll, so it has to tell the list, or its card stays up with no stats.
            systemStatsViewModel.monitorContainers(runningContainers, onStopped = containerViewModel::refresh)
        }
    }

    val containerUsageMap = systemStatsViewModel.containerUsageMap

    Box(modifier = Modifier.fillMaxSize()) {
        // Show content based on root and backend availability
        // Using when instead of early return to prevent UI glitches during recomposition
        when {
            !isRootAvailable -> {
                RootUnavailableState(modifier = Modifier.padding(bottom = bottomBarInset))
            }
            !isBackendAvailable -> {
                ErrorState(modifier = Modifier.padding(bottom = bottomBarInset))
            }
            !isKernelSupported -> {
                KernelUnsupportedState(modifier = Modifier.padding(bottom = bottomBarInset))
            }
            else -> {
                if (entries.isEmpty()) {
                    EmptyState(
                        icon = Icons.Default.Dashboard,
                        title = context.getString(R.string.no_containers_running),
                        description = context.getString(R.string.start_container_first),
                        // Reserve the floating tab bar's space so the centered
                        // content sits in the visible region, not behind the bar.
                        modifier = Modifier.padding(bottom = bottomBarInset)
                    )
                } else {
                    Column(
                        modifier = Modifier
                            .fillMaxSize()
                            .verticalScroll(rememberScrollState())
                            .padding(horizontal = 16.dp)
                            // Each card carries its own 16dp gap (AnimatedListEntry) on top of this
                            .padding(top = 8.dp, bottom = bottomBarInset + 16.dp),
                    ) {
                        entries.forEach { entry ->
                            val container = entry.item
                            // The heartbeat reports the broker's socket or x11 only for a container
                            // booted with that display, so it gates the pill, not the saved config.
                            val anlandSock = containerUsageMap[container.name]?.anlandSocket
                            val (displayLabel, displayIcon) = when {
                                anlandSock != null -> context.getString(R.string.anland_option) to rememberVectorPainter(Icons.Default.DesktopWindows)
                                containerUsageMap[container.name]?.x11 == true -> context.getString(R.string.termux_x11_option) to painterResource(R.drawable.ic_x11)
                                else -> null to null
                            }
                            // Keyed, so a card's state stays with its container when one leaves.
                            key(entry.key) {
                                AnimatedListEntry(entry) {
                                    RunningContainerCard(
                                        container = container,
                                        onEnter = {
                                            onNavigateToContainerDetails(container.name)
                                        },
                                        onTerminalClick = {
                                            onNavigateToTerminal(container.name)
                                        },
                                        displayLabel = displayLabel,
                                        displayIcon = displayIcon,
                                        onLaunchDisplay = {
                                            if (anlandSock != null) {
                                                if (!AnlandUtils.launchWindow(context, container.name, anlandSock))
                                                    scope.showError(snackbarHostState, context.getString(R.string.anland_not_installed))
                                            } else if (!TermuxX11Utils.launch(context))
                                                scope.showError(snackbarHostState, context.getString(R.string.termux_x11_not_installed))
                                        },
                                        osInfo = containerUsageMap[container.name],
                                    )
                                }
                            }
                        }
                        // Wayland display card — shown on arm64 when compositor is running
                        val hasWaylandContainer = runningContainers.any {
                            it.enableWayland && !it.enableTermuxX11 && !it.enableAnland
                        }
                        if (
                            Constants.isArm64 &&
                            isWaylandEnabled &&
                            hasWaylandContainer
                        ) {
                            WaylandDisplayCard(
                                selectedCompositor = selectedCompositor,
                                trierarchRunning = WaylandServiceConnection.isRunning,
                                onSelectCompositor = selectCompositor,

                                // [CONTEXT: DISPLAY LAUNCH GUARD]
                                // Periksa kembali preference sebelum menjalankan navigasi.
                                // Mencegah callback lama membuka compositor setelah toggle OFF.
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

        // Snackbar host (always present)
        DsSnackbarHost(
            hostState = snackbarHostState,
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = bottomBarInset + 16.dp)
        )
    }
}

@Composable
private fun WaylandDisplayCard(
    selectedCompositor: String,
    trierarchRunning: Boolean,
    onSelectCompositor: (String) -> Unit,
    onOpenTrierarch: () -> Unit,
) {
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
                        "Select the compositor used by the display",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
            }

            Text(
                "Compositor",
                style = MaterialTheme.typography.labelLarge
            )

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                FilterChip(
                    selected = selectedCompositor == "trierarch",
                    onClick = { onSelectCompositor("trierarch") },
                    label = { Text("Trierarch") },
                    modifier = Modifier.weight(1f)
                )

                FilterChip(
                    selected = selectedCompositor == "zygone",
                    onClick = { onSelectCompositor("zygone") },
                    label = { Text("Zygone") },
                    modifier = Modifier.weight(1f)
                )
            }

            when (selectedCompositor) {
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
    val zygoneBinary = "/bin/zygone"

    // null = belum diperiksa, true = running, false = not running.
    var zygoneRunning by remember { mutableStateOf<Boolean?>(null) }
    var checking by remember { mutableStateOf(false) }

    Column(
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        // Status indicator: same visual pattern as Trierarch.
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
                    true -> "Zygone compositor active"
                    false -> "Zygone compositor is not running"
                    null -> "Zygone status not checked"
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
                        val result = withContext(Dispatchers.IO) {
                            try {
                                // Check binary availability first.
                                val binaryCheck = ProcessBuilder(
                                    "su",
                                    "-c",
                                    "[ -f $zygoneBinary ] && [ -x $zygoneBinary ]"
                                ).redirectErrorStream(true).start()

                                binaryCheck.inputStream.bufferedReader().use {
                                    it.readText()
                                }

                                if (binaryCheck.waitFor() != 0) {
                                    return@withContext "binary_missing"
                                }

                                // Query actual compositor status.
                                val statusProcess = ProcessBuilder(
                                    "su",
                                    "-c",
                                    "$zygoneBinary status"
                                ).redirectErrorStream(true).start()

                                val output = statusProcess.inputStream
                                    .bufferedReader()
                                    .use { it.readText() }
                                    .trim()

                                val exitCode = statusProcess.waitFor()

                                Log.i(
                                    "ControlPanelWayland",
                                    "Zygone status: exit=$exitCode output=$output"
                                )

                                if (
                                    exitCode == 0 &&
                                    Regex(
                                        """\brunning,\s*pid\s+\d+""",
                                        RegexOption.IGNORE_CASE
                                    ).containsMatchIn(output)
                                ) {
                                    "running"
                                } else {
                                    "not_running"
                                }
                            } catch (e: Exception) {
                                Log.e(
                                    "ControlPanelWayland",
                                    "Zygone status check failed",
                                    e
                                )
                                "check_failed"
                            }
                        }

                        when (result) {
                            "binary_missing" -> {
                                zygoneRunning = false

                                Toast.makeText(
                                    context,
                                    "Zygone binary unavailable. Install it first. See https://github.com/ravindu644/zygone/releases",
                                    Toast.LENGTH_LONG
                                ).show()
                            }

                            "not_running" -> {
                                zygoneRunning = false

                                Toast.makeText(
                                    context,
                                    "Zygone compositor is not running.",
                                    Toast.LENGTH_LONG
                                ).show()
                            }

                            "check_failed" -> {
                                zygoneRunning = false

                                Toast.makeText(
                                    context,
                                    "Unable to check Zygone status.",
                                    Toast.LENGTH_LONG
                                ).show()
                            }

                            "running" -> {
                                zygoneRunning = true

                                // Only launch display after status confirms running.
                                withContext(Dispatchers.IO) {
                                    try {
                                        val process = ProcessBuilder(
                                            "su",
                                            "-c",
                                            "exec $zygoneBinary show"
                                        ).redirectErrorStream(true).start()

                                        process.inputStream.bufferedReader().useLines { lines ->
                                            lines.forEach { line ->
                                                Log.i(
                                                    "ControlPanelWayland",
                                                    "zygone: $line"
                                                )
                                            }
                                        }

                                        val exitCode = process.waitFor()

                                        Log.i(
                                            "ControlPanelWayland",
                                            "Zygone show exited: $exitCode"
                                        )

                                        if (exitCode != 0) {
                                            context.mainExecutor.execute {
                                                Toast.makeText(
                                                    context,
                                                    "Failed to open Zygone display (exit $exitCode)",
                                                    Toast.LENGTH_LONG
                                                ).show()
                                            }
                                        }
                                    } catch (e: Exception) {
                                        Log.e(
                                            "ControlPanelWayland",
                                            "Zygone display launch failed",
                                            e
                                        )

                                        context.mainExecutor.execute {
                                            Toast.makeText(
                                                context,
                                                "Failed to launch Zygone: ${e.message}",
                                                Toast.LENGTH_LONG
                                            ).show()
                                        }
                                    }
                                }
                            }
                        }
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
}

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

