package app.melodious.protocol.model

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonArray
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * The icon picker's list against @HGBaum's icon set (#310): the same ids, his descriptions, and
 * a picture in the app's assets for each. The set is `tools/webui-sim/public/icons/screen/`.
 */
class ScreenIconSetTest {
    private fun above(path: String): File {
        var dir: File? = File(System.getProperty("user.dir")).absoluteFile
        repeat(8) {
            val candidate = File(dir, path)
            if (candidate.exists()) return candidate
            dir = dir?.parentFile
        }
        error("$path not found above ${System.getProperty("user.dir")}")
    }

    private val listed: List<JsonObject> =
        Json.parseToJsonElement(above("tools/webui-sim/public/icons/screen/icons.json").readText())
            .jsonArray.map { it as JsonObject }

    private fun JsonObject.text(key: String) = (this[key] as? JsonPrimitive)?.contentOrNull

    /** As the web shows a description: first letter raised, unless it is a letter's own name. */
    private fun shown(description: String) =
        if (Regex("^[a-z][a-z]").containsMatchIn(description)) description.replaceFirstChar { it.uppercase() } else description

    @Test
    fun `the picker offers the set's ids with its descriptions and command names`() {
        assertEquals(98, listed.size)
        assertEquals(listed.map { (it["functionId"] as JsonPrimitive).intOrNull }.sortedBy { it }, ScreenIcons.ALL.map { it.id })
        for (entry in listed) {
            val id = (entry["functionId"] as JsonPrimitive).intOrNull!!
            val icon = ScreenIcons.byId(id)!!
            assertEquals("$id", shown(entry.text("description")!!), icon.name)
            assertEquals("$id", entry.text("commandName").orEmpty(), icon.command)
        }
        assertEquals("i in a circle", ScreenIcons.byId(85)?.name)
    }

    @Test
    fun `search finds an icon by its description and by the command that carries it`() {
        assertEquals(listOf(195), ScreenIcons.search("house").map { it.id })
        assertTrue(ScreenIcons.search("PowerOff").any { it.id == 114 })
        assertEquals(listOf(195), ScreenIcons.search("195").map { it.id })
    }

    @Test
    fun `the app carries one 96 by 96 PNG for each icon, and nothing else`() {
        val assets = above("Android/app/src/main/assets/screen-icons")
        val files = assets.listFiles().orEmpty().map { it.name }.sorted()
        assertEquals(ScreenIcons.ALL.map { "${it.id}.png" }.sorted(), files)
        for (icon in ScreenIcons.ALL) {
            val bytes = File(assets, "${icon.id}.png").readBytes()
            val signature = bytes.take(8).map { it.toInt() and 0xff }
            assertEquals("${icon.id}", listOf(0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a), signature)
            fun int(at: Int) = (0 until 4).fold(0) { acc, i -> (acc shl 8) or (bytes[at + i].toInt() and 0xff) }
            assertEquals("${icon.id} width", 96, int(16))
            assertEquals("${icon.id} height", 96, int(20))
        }
    }
}
