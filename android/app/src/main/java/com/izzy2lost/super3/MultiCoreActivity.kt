package com.izzy2lost.super3

import android.os.Process
import kotlin.concurrent.thread

/**
 * Runs a Model 1, Model 2 or System 32 game on the second core,
 * libsupermodel_multi.so. Everything on screen (touch controls, quick menu,
 * save states) is [Super3Activity]'s; only the native library and the data
 * folder differ.
 *
 * It runs in its own process (":multicore" in the manifest), so the two cores'
 * libraries, which hold the same C++ and JNI names, are never loaded together.
 * The process ends with the game, so each launch starts clean and reads the
 * settings the main screen wrote.
 */
class MultiCoreActivity : Super3Activity() {
    override fun getLibraries(): Array<String> = arrayOf(
        "SDL2",
        "SDL2_net",
        "supermodel_multi",
    )

    override val isMultiCore: Boolean = true

    // Only this core's own folder goes back to the user's data folder
    override val userSyncDirs: List<String> = listOf(MultiCore.DIR)

    override fun onDestroy() {
        super.onDestroy()
        if (isFinishing) {
            // after onStop()'s copy to the user's data folder is done
            val sync = userSyncThread
            thread(name = "MultiCoreExit") {
                sync?.join(30_000)
                Process.killProcess(Process.myPid())
            }
        }
    }
}
