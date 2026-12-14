package com.izzy2lost.super3

import java.io.File

/**
 * The second emulator core: Sega Model 1, Model 2 and System 32 games
 * (libsupermodel_multi.so, built from Cores/Supermodel). Model 3 games keep
 * using the original core (libsuper3.so) and its own files; nothing here is
 * shared with it.
 *
 * Its data (Config/Games.xml, Config/Supermodel.ini, NVRAM, Saves) lives in its
 * own folder, [DIR], inside the internal user root and the user's data folder.
 */
object MultiCore {
    /** Folder of this core's data, in the internal user root and the user's data folder. */
    const val DIR = "MultiCore"

    /** The APK assets folder holding this core's Config and Assets (from Cores/Supermodel). */
    const val ASSETS_DIR = "MultiCore"

    fun isMultiCoreGame(game: GameDef): Boolean = GameSystem.of(game).isMultiCore

    fun dataRoot(internalUserRoot: File): File = File(internalUserRoot, DIR)

    fun gamesXml(internalUserRoot: File): File = File(File(dataRoot(internalUserRoot), "Config"), "Games.xml")

    /** Shown in the game list: "Model 2", "System 32", ... (none for Model 3, the default). */
    fun shortPlatformName(platform: String?): String? =
        GameSystem.entries.firstOrNull { it.platform == platform && it.isMultiCore }?.label
}
