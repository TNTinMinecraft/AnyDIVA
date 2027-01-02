package io.github.anydiva

import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.view.KeyEvent
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.window.OnBackInvokedDispatcher
import org.libsdl.app.SDLActivity
import java.io.IOException

// SDLActivity owns the surface, input, native main thread and pause/resume.
class MainActivity : SDLActivity() {
    private val prefs by lazy { getSharedPreferences("catalog", MODE_PRIVATE) }
    private val saved: Uri? get() = prefs.getString("tree", null)?.let(Uri::parse)
    @Volatile private var current: Uri? = null
    @Volatile private var picked: Uri? = null

    // SDL3 is statically linked here. JNI_OnLoad registers its Java methods.
    override fun getLibraries() = arrayOf("anydiva_catalog")

    // 语言和 DLC 仅供旧版首次迁移，新设置统一由 C++ preferences.json 持有。
    override fun getArguments() = arrayOf(
        prefs.getString("language", null) ?: "cn",
        if (prefs.getBoolean("dlc", true)) "1" else "0",
        if (saved != null || picked != null) "1" else "0",
        resources.displayMetrics.density.toString()
    )

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        if (mBrokenLibraries) return
        // SDLActivity posts setWindowStyle(false) during startup.
        mLayout.post { hideSystemBars() }
        if (Build.VERSION.SDK_INT >= 30) {
            @Suppress("DEPRECATION")
            if (Build.VERSION.SDK_INT < 35) window.setDecorFitsSystemWindows(false)
            mLayout.setOnApplyWindowInsetsListener { view, insets ->
                val margins = insets.getInsets(
                    WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout() or WindowInsets.Type.ime()
                )
                view.setPadding(margins.left, margins.top, margins.right, margins.bottom)
                insets
            }
            mLayout.requestApplyInsets()
        }
        if (Build.VERSION.SDK_INT >= 33) {
            onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT) {
                onNativeKeyDown(KeyEvent.KEYCODE_BACK)
                onNativeKeyUp(KeyEvent.KEYCODE_BACK)
            }
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus && !mBrokenLibraries) hideSystemBars()
    }

    @Suppress("DEPRECATION")
    private fun hideSystemBars() {
        window.clearFlags(WindowManager.LayoutParams.FLAG_FORCE_NOT_FULLSCREEN)
        if (Build.VERSION.SDK_INT >= 30) {
            window.insetsController?.apply {
                systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                hide(WindowInsets.Type.systemBars())
            }
        } else {
            window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_FULLSCREEN or
                View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
        }
    }

    // Called from SDL_main. No C++ pointers or open descriptors cross the picker.
    fun pickDirectory() = runOnUiThread {
        try {
            startActivityForResult(pickCpkDirectory(current ?: saved), PICK_DIRECTORY)
        } catch (_: ActivityNotFoundException) {
            directoryResult(false)
        }
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != PICK_DIRECTORY || resultCode != RESULT_OK) return
        picked = data?.data?.takeIf { data.flags and READ != 0 }
        directoryResult(picked != null)
    }

    private external fun directoryResult(granted: Boolean)

    // Synchronous on the native worker. The job is borrowed only for this call.
    private external fun mount(job: Long, names: Array<String>, fds: IntArray): ByteArray?

    fun openCatalog(job: Long, dlc: Boolean): ByteArray {
        val selection = picked
        picked = null
        val tree = selection ?: current ?: saved ?: return "请重新选择游戏目录。".toByteArray()
        return try {
            val files = contentResolver.packages(tree)
            contentResolver.withPackages(files, dlc) { names, fds ->
                mount(job, names, fds)?.let { throw IOException(it.decodeToString()) }
            }
            current = tree
            remember(tree, selection != null)
        } catch (_: SecurityException) {
            "目录授权已失效，请重新选择游戏目录。"
        } catch (error: Exception) {
            error.message ?: "无法加载曲库，请检查游戏目录。"
        }.toByteArray()
    }

    // A failed mount or a session-only grant must not replace a working saved directory.
    private fun remember(tree: Uri, selected: Boolean): String {
        val previous = saved
        if (selected) {
            try {
                contentResolver.takePersistableUriPermission(tree, READ)
            } catch (_: SecurityException) {
                return "系统只允许本次访问，下次使用该目录时请重新选择。"
            }
        } else if (tree != previous) {
            return "此目录仅在本次会话中有效。"
        }
        val stored = prefs.edit().putString("tree", tree.toString()).commit()
        if (!stored) return "目录设置保存失败，请下次重新选择。"
        if (previous != null && previous != tree)
            runCatching { contentResolver.releasePersistableUriPermission(previous, READ) }
        return ""
    }

    private companion object {
        const val PICK_DIRECTORY = 100
        const val READ = Intent.FLAG_GRANT_READ_URI_PERMISSION
    }
}
