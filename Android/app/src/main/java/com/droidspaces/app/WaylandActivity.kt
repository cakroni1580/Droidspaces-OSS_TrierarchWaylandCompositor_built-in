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
import android.view.WindowManager
import android.widget.FrameLayout
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import com.droidspaces.app.wayland.FloatingActionMenuView
import com.droidspaces.app.wayland.FloatingMenuAction
import com.droidspaces.app.wayland.WaylandSurfaceView
import com.droidspaces.app.input.PointerMode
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

        // Konten mengisi seluruh window. Insets akan ditangani secara manual.
        WindowCompat.setDecorFitsSystemWindows(window, false)

        // Memastikan perubahan area window saat IME muncul diteruskan.
        window.setSoftInputMode(
            WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE
        )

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

                        // Layer 1: Wayland renderer sekaligus pemilik InputConnection Android IME.
                        val waylandSurface = WaylandSurfaceView(context)

                        // Margin akan diperbarui berdasarkan system bars dan IME.
                        val surfaceParams = FrameLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT,
                            ViewGroup.LayoutParams.MATCH_PARENT
                        )

                        addView(waylandSurface, surfaceParams)

                        // Layer 2: Floating action menu.
                        val floatingMenu = FloatingActionMenuView(
                            context = context,
                            preferences = context.getSharedPreferences(
                                "wayland_floating_menu",
                                MODE_PRIVATE
                            )
                        )

                        // Mode awal mengikuti default PointerInputRouter: TOUCHPAD.
                        var currentPointerMode = PointerMode.TOUCHPAD
                        waylandSurface.setPointerMode(currentPointerMode)

                        floatingMenu.setActions(
                            listOf(
                                // Membuka Android IME melalui InputConnection WaylandSurfaceView.
                                FloatingMenuAction(
                                    id = "keyboard",
                                    icon = android.R.drawable.ic_dialog_dialer,
                                    contentDescription = "Show keyboard",
                                    onClick = {
                                        waylandSurface.requestFocus()
                                        waylandSurface.showAndroidKeyboard()
                                    }
                                 ),

                                 // Simulated touchpad: finger menggerakkan cursor.
                                 FloatingMenuAction(
                                      id = "touchpad",
                                      icon = android.R.drawable.ic_menu_compass,
                                      contentDescription = "Switch to Touchpad",
                                      onClick = {
                                          currentPointerMode = PointerMode.TOUCHPAD
                                          waylandSurface.setPointerMode(currentPointerMode)
                                     }
                                ),

                                // Direct touchscreen.
                                FloatingMenuAction(
                                    id = "touchscreen",
                                    icon = android.R.drawable.ic_menu_view,
                                    contentDescription = "Switch to Touchscreen",
                                    onClick = {
                                        currentPointerMode = PointerMode.TOUCHSCREEN
                                        waylandSurface.setPointerMode(currentPointerMode)
                                    }
                                 ),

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

                          ViewCompat.setOnApplyWindowInsetsListener(this) { _, insets ->

                              // Status bar, navigation bar, dan display cutout.
                              val systemBars = insets.getInsets(
                                  WindowInsetsCompat.Type.systemBars() or
                                  WindowInsetsCompat.Type.displayCutout()
                              )

                              // Android on-screen keyboard.
                              val ime = insets.getInsets(
                                  WindowInsetsCompat.Type.ime()
                              )

                              // Keyboard mengambil prioritas terhadap navigation bar.
                              val bottomInset = maxOf(
                                  systemBars.bottom,
                                  ime.bottom
                              )

                              // WaylandSurfaceView tidak menggambar di bawah system bars maupun IME.
                              surfaceParams.setMargins(
                                  systemBars.left,
                                  systemBars.top,
                                  systemBars.right,
                                  bottomInset
                              )

                              waylandSurface.layoutParams = surfaceParams

                              // Floating menu tetap menerima inset IME untuk penyesuaian posisi orb.
                              floatingMenu.setImeBottomInset(ime.bottom)

                              insets
                           }

                           ViewCompat.requestApplyInsets(this)
                           }
                        }
                    )
                }
            }
        }
    }
}
