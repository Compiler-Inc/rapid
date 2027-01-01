func report(_ v: Vault) async -> [String] {
    var lines = ["\(await v.shown()) \(await v.shownLater())"]
    lines.append("\(await v.visible) \(await v[1])")
    lines.append("\(await Vault.all()) \(await v.aside())")
    lines.append("\(await v.listed())")
    lines.append("\(await v.inside()) \(await Vault.free()) \(await v.front())")
    return lines
}
