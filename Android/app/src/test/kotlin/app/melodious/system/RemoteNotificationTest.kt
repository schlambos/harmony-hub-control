package app.melodious.system

import android.Manifest
import android.app.NotificationManager
import android.content.Context
import android.graphics.Color
import android.graphics.drawable.VectorDrawable
import app.melodious.R
import app.melodious.protocol.model.HubActivity
import app.melodious.protocol.model.ResolvedButtonAction
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * #476: the notification shade icons were unreadable in dark mode.
 *
 * Two different mechanisms are pinned here, because the shade shows both:
 *  - the small icon, which the system tints itself, must be a monochrome
 *    (single-fill) alpha shape;
 *  - the custom-view buttons, whose vectors take their colour from
 *    @color/notification_button_icon, must resolve dark in light mode and
 *    light in night mode. (They used to take a ?android:attr/textColorPrimary
 *    tint from the host, which resolves dark inside a dark shade on some OEMs.)
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class RemoteNotificationTest {
    private val context: Context get() = RuntimeEnvironment.getApplication()

    @Test fun `the posted notification uses a monochrome small icon`() {
        shadowOf(context.applicationContext as android.app.Application)
            .grantPermissions(Manifest.permission.POST_NOTIFICATIONS)
        RemoteNotification.post(
            context,
            HubActivity(id = "1", name = "Watch TV", displayName = "Watch TV"),
            subtitle = "Living room",
            keys = mapOf(
                "Play" to ResolvedButtonAction(
                    buttonKey = "Play", buttonLabel = "Play",
                    pressDeviceId = "1", pressDeviceName = "TV", pressCommand = "Play",
                ),
            ),
        )

        val manager = context.getSystemService(NotificationManager::class.java)
        val posted = shadowOf(manager).allNotifications.single()
        assertEquals(R.drawable.ic_stat_melodious, posted.smallIcon?.resId)
        assertTrue(context.getDrawable(R.drawable.ic_stat_melodious) is VectorDrawable)
        // Every path in the small icon shares one opaque fill: a true alpha
        // shape for the system tint, with no baked-in second colour.
        assertEquals(setOf("#ffffffff"), fillColors(R.drawable.ic_stat_melodious))
    }

    @Test fun `notification button icons are dark in light mode`() {
        assertEquals(Color.parseColor("#FF202124"), context.getColor(R.color.notification_button_icon))
    }
}

/** The night half of values-night/: same vectors, resolved light. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "night")
class RemoteNotificationNightTest {
    private val context: Context get() = RuntimeEnvironment.getApplication()

    @Test fun `notification button icons are light in night mode`() {
        assertEquals(Color.WHITE, context.getColor(R.color.notification_button_icon))
    }
}

/** The android:fillColor of every <path> in a vector drawable, normalised to lower case. */
private fun fillColors(drawableRes: Int): Set<String> {
    val context: Context = RuntimeEnvironment.getApplication()
    val parser = context.resources.getXml(drawableRes)
    val fills = mutableSetOf<String>()
    while (parser.next() != org.xmlpull.v1.XmlPullParser.END_DOCUMENT) {
        if (parser.eventType == org.xmlpull.v1.XmlPullParser.START_TAG && parser.name == "path") {
            for (i in 0 until parser.attributeCount) {
                if (parser.getAttributeName(i) == "fillColor") {
                    fills += parser.getAttributeValue(i).lowercase()
                }
            }
        }
    }
    parser.close()
    return fills
}
