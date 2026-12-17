package one.aircast.android.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.key
import androidx.compose.ui.text.input.KeyboardType
import one.aircast.android.R
import org.json.JSONObject

@Composable
internal fun DeviceVideoScreen(props: DeviceScreenProps) {
    val view = deviceView("video", ::parseVideo) ?: return FootNote("Waiting for the device to answer…")
    view.radio?.let { RadioSection(it) }
    SharingSection(view.sharing)
    StatusLine("These apply to every camera on this device. Which camera goes where is set on the camera itself.")
    SetupRow(title = view.engineering.title, subtitle = view.engineering.summary, icon = R.drawable.ic_terminal, onClick = { props.onOpen(view.engineering.href) })
}

@Composable
private fun RadioSection(radio: RadioSettings) {
    DeviceSection("Packet radio", radio.status) {
        DeviceText("The channel has to match the ground station exactly — a mismatch looks the same as a dead radio. Saving restarts the radio, so the link drops for a few seconds.")
        key("${radio.channel}|${radio.region}|${radio.txPower}") {
            DeviceForm(
                fields = listOf(
                    DeviceField("channel", "Channel", radio.channel, hint = "1-14 on 2.4 GHz, 32-177 on 5 GHz. 165 is 5825 MHz.", keyboard = KeyboardType.Number),
                    DeviceField("region", "Region", radio.region, hint = "Two-letter country code for the regulatory domain. BO permits the highest transmit power."),
                    DeviceField(
                        "tx_power",
                        "Transmit power",
                        radio.txPower,
                        placeholder = "driver default",
                        hint = "0-30. Leave empty for the driver default — the legal ceiling and the heat the adapter can shed are both airframe-specific.",
                        keyboard = KeyboardType.Number,
                    ),
                ),
                method = DeviceMethod.PUT,
                path = "/api/v1/settings/radio",
                submit = "Save",
                success = "Radio settings applied.",
                confirm = ActionConfirm("Restart the radio?", "Change the radio and restart it? The link drops for a few seconds — do this on the ground.", "Restart"),
                note = "Restarts the radio.",
            )
        }
        DeviceDisclosure("Technical details") { DeviceText(radio.details) }
    }
}

@Composable
private fun SharingSection(sharing: PublicSharing) {
    DeviceSection("Public share links", sharing.status) {
        DeviceText(if (sharing.needsCloud && !sharing.on) "Connect this device to the Aircast cloud first, then turn this on." else "Each camera gets a link anyone can open in a browser, with no login and no VPN.")
        DeviceSwitchRow(
            title = "Give every camera a public share link",
            checked = sharing.on,
            on = DeviceRequest(DeviceMethod.PUT, "/api/v1/settings/sharing", JSONObject(mapOf("enabled" to "true"))),
            off = DeviceRequest(DeviceMethod.PUT, "/api/v1/settings/sharing", JSONObject(mapOf("enabled" to "false"))),
            success = "Public sharing is on.",
            offSuccess = "Public sharing is off. Links you sent stop working.",
            enabled = sharing.on || !sharing.needsCloud,
        )
    }
}
