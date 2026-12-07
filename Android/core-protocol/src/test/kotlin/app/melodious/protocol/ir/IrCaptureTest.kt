package app.melodious.protocol.ir

import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** Same cases as analyze_capture_storage and the web UI's ir-model.test.mjs. */
class IrCaptureTest {
    private fun capture(raw: String) = IrProtocolTools.analyzeCaptureJson(
        JsonObject(
            mapOf(
                "raw" to JsonPrimitive(raw),
                "keycode" to JsonPrimitive(""),
                "nec" to JsonPrimitive(""),
            )
        )
    )

    @Test
    fun `a timing-less ir_cap status envelope is empty, never raw`() {
        val parsed = capture("{\"cmd\":\"ir.cap\",\"code\":200,\"id\":\"codex-1796457197-763667-3157\"}")
        assertTrue(parsed.empty)
        assertEquals("", parsed.mode)
    }

    @Test
    fun `real timing text still reads as raw`() {
        val parsed = capture("F61A8P384S1C2P384S1C2")
        assertEquals("raw", parsed.mode)
        assertFalse(parsed.empty)
    }

    @Test
    fun `an empty data envelope reads empty`() {
        val parsed = capture("{\"data\":{}}")
        assertTrue(parsed.empty)
    }
}
