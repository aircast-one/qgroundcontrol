package one.aircast.android.ui

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class DeviceVideoTest {
    private val served =
        """
        {
          "radio": {"status": {"level": 0, "text": "on air"}, "channel": "165", "region": "BO", "txPower": "", "details": "UDP 5602"},
          "sharing": {"status": {"level": 3, "text": "off"}, "on": false, "needsCloud": true},
          "engineering": {"title": "Engineering", "href": "/settings/engineering", "icon": "server", "summary": "mediamtx"}
        }
        """

    @Test
    fun `reads the video page the device serves`() {
        val view = parseVideo(JSONObject(served))
        assertEquals(RadioSettings(DeviceBadge(0, "on air"), "165", "BO", "", "UDP 5602"), view?.radio)
        assertEquals(PublicSharing(DeviceBadge(3, "off"), on = false, needsCloud = true), view?.sharing)
        assertEquals(DevicePageLink("Engineering", "/settings/engineering", "mediamtx"), view?.engineering)
    }

    @Test
    fun `reads sharing that is on and treats missing flags as off`() {
        val on = JSONObject(served).put("sharing", JSONObject("""{"status": {"level": 0, "text": "on"}, "on": true}"""))
        assertEquals(PublicSharing(DeviceBadge(0, "on"), on = true, needsCloud = false), parseVideo(on)?.sharing)
        val bare = JSONObject(served).put("sharing", JSONObject())
        assertEquals(PublicSharing(DeviceBadge(0, ""), on = false, needsCloud = false), parseVideo(bare)?.sharing)
    }

    @Test
    fun `a device with no radio has no radio card`() {
        assertNull(parseVideo(JSONObject(served).apply { remove("radio") })?.radio)
        assertNull(parseVideo(JSONObject().put("radio", JSONObject(served).getJSONObject("radio"))))
    }
}
