package com.izzy2lost.super3

import android.content.Context
import org.xmlpull.v1.XmlPullParser

data class GameDef(
    val name: String,
    val parent: String?,
    val title: String,
    val version: String?,
    // Games.xml <hardware><platform>, e.g. "Sega Model 3", "Sega Model 2"
    val platform: String? = null,
) {
    val displayName: String = buildString {
        append(title)
        if (!version.isNullOrBlank()) {
            append(" (")
            append(version)
            append(")")
        }
        // Model 1, Model 2 and System 32 games are marked (Model 3 is the default)
        MultiCore.shortPlatformName(platform)?.let {
            append(" · ")
            append(it)
        }
    }
}

object GameXml {
    fun parseGamesXmlFromAssets(context: Context, assetPath: String): List<GameDef> {
        context.assets.open(assetPath).use { input -> return parse(input) }
    }

    /** The Model 3 games, from the Games.xml of the Model 3 core this APK was built with. */
    fun parseModel3GamesFromAssets(context: Context): List<GameDef> =
        runCatching { parseGamesXmlFromAssets(context, AssetInstaller.MODEL3_GAMES_XML_ASSET) }
            .getOrElse { parseGamesXmlFromAssets(context, "Config/Games.xml") }

    /** The Model 1, Model 2 and System 32 games of the second core's Games.xml (see [MultiCore]). */
    fun parseMultiCoreGamesFromAssets(context: Context): List<GameDef> {
        val all = runCatching { parseGamesXmlFromAssets(context, "${MultiCore.ASSETS_DIR}/Config/Games.xml") }
            .getOrDefault(emptyList())
        return all.filter { MultiCore.isMultiCoreGame(it) }
    }

    private fun parse(input: java.io.InputStream): List<GameDef> {
        run {
            val parser = android.util.Xml.newPullParser()
            parser.setInput(input, null)

            val games = ArrayList<GameDef>(256)
            var event = parser.eventType

            var currentGameName: String? = null
            var currentParent: String? = null
            var inIdentity = false
            var inHardware = false
            var title: String? = null
            var version: String? = null
            var platform: String? = null

            fun finishGame() {
                val name = currentGameName ?: return
                val t = title ?: name
                games.add(GameDef(name = name, parent = currentParent, title = t, version = version, platform = platform))
            }

            while (event != XmlPullParser.END_DOCUMENT) {
                when (event) {
                    XmlPullParser.START_TAG -> {
                        when (parser.name) {
                            "game" -> {
                                currentGameName = parser.getAttributeValue(null, "name")
                                currentParent = parser.getAttributeValue(null, "parent")
                                inIdentity = false
                                inHardware = false
                                title = null
                                version = null
                                platform = null
                            }
                            "identity" -> inIdentity = true
                            "hardware" -> inHardware = true
                            "title" -> if (inIdentity) title = parser.nextText()
                            "version" -> if (inIdentity) version = parser.nextText()
                            "platform" -> if (inHardware) platform = parser.nextText().trim()
                        }
                    }

                    XmlPullParser.END_TAG -> {
                        when (parser.name) {
                            "identity" -> inIdentity = false
                            "hardware" -> inHardware = false
                            "game" -> {
                                finishGame()
                                currentGameName = null
                                currentParent = null
                                inIdentity = false
                                inHardware = false
                                title = null
                                version = null
                                platform = null
                            }
                        }
                    }
                }
                event = parser.next()
            }

            return games
        }
    }
}
