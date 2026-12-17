import Foundation

struct RadioSettings: Equatable {
    let status: DeviceBadge
    let channel: String
    let region: String
    let txPower: String
    let details: String
}

struct PublicSharing: Equatable {
    let status: DeviceBadge
    let on: Bool
    let needsCloud: Bool
}

struct DevicePageLink: Equatable {
    let title: String
    let href: String
    let summary: String
}

struct VideoView: Equatable {
    let radio: RadioSettings?
    let sharing: PublicSharing
    let engineering: DevicePageLink
}

private func parseRadio(_ json: JSON?) -> RadioSettings? {
    json.map {
        RadioSettings(status: parseBadge($0["status"].objectOrNil), channel: $0["channel"].string, region: $0["region"].string, txPower: $0["txPower"].string, details: $0["details"].string)
    }
}

private func parseSharing(_ json: JSON) -> PublicSharing {
    PublicSharing(status: parseBadge(json["status"].objectOrNil), on: json["on"].bool, needsCloud: json["needsCloud"].bool)
}

private func parsePageLink(_ json: JSON?) -> DevicePageLink {
    DevicePageLink(title: json?["title"].string ?? "", href: json?["href"].string ?? "", summary: json?["summary"].string ?? "")
}

func parseVideo(_ json: JSON) -> VideoView? {
    guard let sharing = json["sharing"].objectOrNil else { return nil }
    return VideoView(radio: parseRadio(json["radio"].objectOrNil), sharing: parseSharing(sharing), engineering: parsePageLink(json["engineering"].objectOrNil))
}
