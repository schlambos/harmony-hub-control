package app.melodious.protocol.model

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class HubNamesTest {
    @Test fun wordListIs25FriendlyAdjectivesAnd25FriendlyNouns() {
        assertEquals(25, HubNames.ADJECTIVES.size)
        assertEquals(25, HubNames.NOUNS.size)
        assertEquals(25, HubNames.ADJECTIVES.toSet().size)
        assertEquals(25, HubNames.NOUNS.toSet().size)
        for (word in HubNames.ADJECTIVES + HubNames.NOUNS) {
            assertTrue("word is lowercase: $word", word.matches(Regex("^[a-z]+$")))
        }
    }

    @Test fun randomNamesHaveTheAdjectiveNounShape() {
        val random = kotlin.random.Random(282)
        repeat(100) {
            val name = HubNames.randomName(random)
            assertTrue("shape of $name", HubNames.NAME_PATTERN.matches(name))
            val (adjective, noun) = name.split("_")
            assertTrue(adjective in HubNames.ADJECTIVES)
            assertTrue(noun in HubNames.NOUNS)
        }
    }

    @Test fun generatedNamesNeverRepeatOneInUse() {
        val random = kotlin.random.Random(282)
        val existing = listOf("fancy_gorilla", "Dancing_Apple")
        repeat(200) {
            val name = HubNames.generateUniqueName(existing, random)
            assertTrue(HubNames.NAME_PATTERN.matches(name))
            assertFalse(HubNames.isNameTaken(name, existing))
        }
    }

    @Test fun exhaustedCombinationsFallBackWithoutRepeating() {
        val all = HubNames.ADJECTIVES.flatMap { adjective ->
            HubNames.NOUNS.map { noun -> "${adjective}_$noun" }
        }
        assertEquals(625, all.size)
        assertEquals("hub_2", HubNames.generateUniqueName(all))
        assertEquals("hub_3", HubNames.generateUniqueName(all + "hub_2"))
    }

    @Test fun namesAreComparedCaseInsensitively() {
        assertTrue(HubNames.namesEqual("Living Room", "living room"))
        assertTrue(HubNames.isNameTaken("LIVING ROOM", listOf("Living Room")))
        assertFalse(HubNames.isNameTaken("Living Room", listOf("Living Room"), exceptName = "living room"))
        assertFalse(HubNames.isNameTaken("Kitchen", listOf("Living Room")))
    }

    @Test fun namesAreTrimmedBoundedAndPrintable() {
        assertEquals("Living Room", HubNames.normalize("  Living Room  "))
        assertEquals("", HubNames.normalize(""))
        assertEquals("", HubNames.normalize(null))
        try {
            HubNames.normalize("x".repeat(41))
            throw AssertionError("expected overlong name to fail")
        } catch (_: IllegalArgumentException) {
        }
        try {
            HubNames.normalize("bad\nname")
            throw AssertionError("expected control character to fail")
        } catch (_: IllegalArgumentException) {
        }
    }
}
