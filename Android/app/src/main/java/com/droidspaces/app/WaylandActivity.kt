package com.droidspaces.app

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.ui.Modifier
import androidx.compose.ui.viewinterop.AndroidView
import android.view.ViewGroup
import android.widget.FrameLayout
import com.droidspaces.app.wayland.FloatingActionMenuView
import com.droidspaces.app.wayland.FloatingMenuAction
import com.droidspaces.app.wayland.WaylandSurfaceView
import com.droidspaces.app.ui.theme.DroidspacesTheme
import com.droidspaces.app.ui.theme.rememberThemeState

/*
 * Dedicated launcher Activity for Wayland.
 *
 * Uses its own taskAffinity so Android treats it as
 * a separate application in Launcher and Recents,
 * while still sharing the same process and data.
 */
class WaylandActivity : ComponentActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        setContent {
            val themeState = rememberThemeState()

            DroidspacesTheme(
                darkTheme = themeState.darkTheme,
                dynamicColor = themeState.useDynamicColor,
                amoledMode = themeState.amoledMode,
                themePalette = themeState.themePalette
            ) {
                Surface(
                    modifier = Modifier.fillMaxSize(),
                    color = MaterialTheme.colorScheme.background
                ) {
                    AndroidView(
                        modifier = Modifier.fillMaxSize(),
                        factory = { context ->

                        // Host khusus untuk Wayland dan floating overlay.
                        FrameLayout(context).apply {

                        // Layer 1: Wayland renderer.
                        addView(
                            WaylandSurfaceView(context),
                            FrameLayout.LayoutParams(
                                 ViewGroup.LayoutParams.MATCH_PARENT,
                                 ViewGroup.LayoutParams.MATCH_PARENT
                            )
                        )

                        // Layer 2: Floating action menu.
                        val floatingMenu = FloatingActionMenuView(
                            context = context,
                            preferences = context.getSharedPreferences(
                                "wayland_floating_menu",
                                MODE_PRIVATE
                            )
                        )

                        floatingMenu.setActions(
                            listOf(
                                FloatingMenuAction(
                                     id = "exit",
                                     icon = android.R.drawable.ic_menu_close_clear_cancel,
                                     contentDescription = "Close Wayland",
                                     onClick = { finish() }
                                )
                             )
                          )

                           // Full-size container, not a full-size floating button.
                           addView(
                                floatingMenu,
                                   FrameLayout.LayoutParams(
                                       ViewGroup.LayoutParams.MATCH_PARENT,
                                       ViewGroup.LayoutParams.MATCH_PARENT
                                   )
                                )
                            }
                        }
                    )
                }
            }
        }
    }
}
