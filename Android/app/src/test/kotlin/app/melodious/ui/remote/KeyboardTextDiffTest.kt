package app.melodious.ui.remote

import org.junit.Assert.assertEquals
import org.junit.Test

class KeyboardTextDiffTest {

    /** Feeds each field value through the diff the way live edits arrive. */
    private fun payloadsFor(edits: List<String>): List<String> {
        var sent = ""
        return edits.map { current ->
            val payload = btTextDiff(sent, current)
            sent = current
            payload
        }
    }

    @Test
    fun `typing abc deleting once then typing d delivers a b c backspace d in order`() {
        val payloads = payloadsFor(listOf("a", "ab", "abc", "ab", "abd"))
        assertEquals(listOf("a", "b", "c", "\b", "d"), payloads)
        assertEquals("abc\bd", payloads.joinToString(""))
    }

    @Test
    fun `mid word edit deletes back to the change and retypes the suffix`() {
        assertEquals("\b\bxd", btTextDiff("abcd", "abxd"))
    }

    @Test
    fun `pasted whole string is one payload`() {
        assertEquals("hello world", btTextDiff("", "hello world"))
    }

    @Test
    fun `clearing the field sends one backspace per sent character`() {
        assertEquals("\b\b\b", btTextDiff("abc", ""))
    }

    @Test
    fun `no change sends nothing`() {
        assertEquals("", btTextDiff("abc", "abc"))
        assertEquals("", btTextDiff("", ""))
    }
}
