package com.izzy2lost.super3

import android.content.Context
import android.net.Uri
import androidx.documentfile.provider.DocumentFile
import org.json.JSONArray

/** The arcade systems SUPER3 runs. Model 3 uses the original core, the others the second (see [MultiCore]). */
enum class GameSystem(
    val id: String,
    /** Games.xml <hardware><platform> */
    val platform: String,
    val label: String,
) {
    MODEL3("model3", "Sega Model 3", "Model 3"),
    MODEL2("model2", "Sega Model 2", "Model 2"),
    MODEL1("model1", "Sega Model 1", "Model 1"),
    SYSTEM32("system32", "Sega System 32", "System 32"),
    ;

    val isMultiCore: Boolean get() = this != MODEL3

    companion object {
        /** A game's system; Model 3's Games.xml entries count as Model 3 whatever they say. */
        fun of(game: GameDef): GameSystem =
            entries.firstOrNull { it.platform == game.platform } ?: MODEL3
    }
}

/**
 * The game folders of each system: any number per system, and one folder can
 * serve several systems. Kept in super3_prefs as a JSON list of tree URIs per
 * system ("gameFolders.model2", ...).
 */
object GameFolders {
    private const val PREFS = "super3_prefs"
    private fun key(system: GameSystem) = "gameFolders.${system.id}"

    // Older single-folder settings, moved into the lists once
    private const val LEGACY_MODEL3 = "gamesTreeUri"
    private const val LEGACY_MULTICORE = "multiGamesTreeUri"

    fun get(context: Context, system: GameSystem): List<Uri> {
        val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        migrate(context)
        val json = prefs.getString(key(system), null) ?: return emptyList()
        return runCatching {
            val arr = JSONArray(json)
            (0 until arr.length()).map { Uri.parse(arr.getString(it)) }
        }.getOrDefault(emptyList())
    }

    fun all(context: Context): Map<GameSystem, List<Uri>> = GameSystem.entries.associateWith { get(context, it) }

    fun hasAny(context: Context): Boolean = GameSystem.entries.any { get(context, it).isNotEmpty() }

    fun add(context: Context, system: GameSystem, uri: Uri) {
        val list = get(context, system)
        if (uri in list) return
        save(context, system, list + uri)
    }

    fun remove(context: Context, system: GameSystem, uri: Uri) {
        save(context, system, get(context, system) - uri)
    }

    private fun save(context: Context, system: GameSystem, list: List<Uri>) {
        val arr = JSONArray()
        list.forEach { arr.put(it.toString()) }
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString(key(system), arr.toString()).apply()
    }

    private fun migrate(context: Context) {
        val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        if (prefs.getBoolean("gameFolders.migrated", false)) return
        val edit = prefs.edit()
        fun put(system: GameSystem, uri: String) {
            val arr = JSONArray(prefs.getString(key(system), null) ?: "[]")
            if ((0 until arr.length()).none { arr.getString(it) == uri }) arr.put(uri)
            edit.putString(key(system), arr.toString())
        }
        prefs.getString(LEGACY_MODEL3, null)?.let { put(GameSystem.MODEL3, it) }
        prefs.getString(LEGACY_MULTICORE, null)?.let { uri ->
            listOf(GameSystem.MODEL1, GameSystem.MODEL2, GameSystem.SYSTEM32).forEach { put(it, uri) }
        }
        edit.putBoolean("gameFolders.migrated", true).commit()
    }

    /** A short name for a folder: its own name if it can be read, else the end of its path. */
    fun displayName(context: Context, uri: Uri): String {
        val name = runCatching { DocumentFile.fromTreeUri(context, uri)?.name }.getOrNull()
        if (!name.isNullOrBlank()) return name
        val path = Uri.decode(uri.lastPathSegment ?: uri.toString())
        return path.substringAfterLast(':').substringAfterLast('/').ifBlank { path }
    }
}
