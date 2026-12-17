import SwiftUI

struct DeviceVideoScreen: View {
    let props: DeviceScreenProps
    @DeviceView("video") private var reading

    var body: some View {
        NativeForm {
            if let view = deviceView(reading, parseVideo) {
                if let radio = view.radio { RadioSection(radio: radio) }
                SharingSection(sharing: view.sharing)
                FootNote(text: "These apply to every camera on this device. Which camera goes where is set on the camera itself.")
                Section {
                    SetupRow(title: view.engineering.title, onClick: { props.onOpen(view.engineering.href) }, icon: .terminal, subtitle: view.engineering.summary)
                }
            } else {
                FootNote(text: DEVICE_WAITING)
            }
        }
    }
}

private struct RadioSection: View {
    let radio: RadioSettings

    var body: some View {
        DeviceSection(title: "Packet radio", badge: radio.status) {
            DeviceText(text: "The channel has to match the ground station exactly — a mismatch looks the same as a dead radio. Saving restarts the radio, so the link drops for a few seconds.")
            DeviceForm(
                fields: [
                    DeviceField(name: "channel", label: "Channel", value: radio.channel, hint: "1-14 on 2.4 GHz, 32-177 on 5 GHz. 165 is 5825 MHz.", keyboard: .number),
                    DeviceField(name: "region", label: "Region", value: radio.region, hint: "Two-letter country code for the regulatory domain. BO permits the highest transmit power."),
                    DeviceField(
                        name: "tx_power",
                        label: "Transmit power",
                        value: radio.txPower,
                        placeholder: "driver default",
                        hint: "0-30. Leave empty for the driver default — the legal ceiling and the heat the adapter can shed are both airframe-specific.",
                        keyboard: .number
                    ),
                ],
                method: .PUT,
                path: "/api/v1/settings/radio",
                submit: "Save",
                success: "Radio settings applied.",
                confirm: ActionConfirm(title: "Restart the radio?", text: "Change the radio and restart it? The link drops for a few seconds — do this on the ground.", confirm: "Restart"),
                note: "Restarts the radio."
            )
            .id("\(radio.channel)|\(radio.region)|\(radio.txPower)")
            DeviceGroup("Technical details") { DeviceText(text: radio.details) }
        }
    }
}

private struct SharingSection: View {
    let sharing: PublicSharing

    var body: some View {
        DeviceSection(title: "Public share links", badge: sharing.status) {
            DeviceText(text: sharing.needsCloud && !sharing.on ? "Connect this device to the Aircast cloud first, then turn this on." : "Each camera gets a link anyone can open in a browser, with no login and no VPN.")
            DeviceSwitchRow(
                title: "Give every camera a public share link",
                checked: sharing.on,
                on: DeviceRequest(method: .PUT, path: "/api/v1/settings/sharing", body: deviceBody(["enabled": "true"])),
                off: DeviceRequest(method: .PUT, path: "/api/v1/settings/sharing", body: deviceBody(["enabled": "false"])),
                success: "Public sharing is on.",
                offSuccess: "Public sharing is off. Links you sent stop working.",
                enabled: sharing.on || !sharing.needsCloud
            )
        }
    }
}
