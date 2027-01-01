func numbers(_ profile: Profile) -> String {
    var parts: [String] = []
    if let age = profile.age { parts.append("age \(age)") }
    if let ratio = profile.ratio { parts.append("ratio \(ratio)") }
    if let active = profile.active { parts.append("active \(active)") }
    if let small = profile.small { parts.append("small \(small)") }
    parts.append("last \(profile.last)")
    return parts.joined(separator: ", ")
}

func words(_ profile: Profile) -> String {
    var parts: [String] = []
    if let nickname = profile.nickname { parts.append("[\(nickname)]") }
    if let address = profile.address { parts.append("\(address.number) \(address.street)") }
    if let badge = profile.badge { parts.append(badge.text) }
    return parts.isEmpty ? "no words" : parts.joined(separator: ", ")
}

func cleared(_ profile: Profile) -> Profile {
    var result = profile
    result.age = nil
    result.active = nil
    result.address = nil
    result.badge = nil
    return result
}
