func work(_ names: [String]) async -> [String] {
    var replaced: [String] = []
    for name in names {
        await Task.yield()
        replaced.append(await setStatus(name))
    }
    let size = replaced.count * 15
    let banner = await MainActor.run {
        statusLine += "?"
        return Banner(width: size).draw()
    }
    replaced.append(banner)
    return replaced
}

func readBack() async -> Int {
    let line = await statusLine
    return line.count + (await updates) * 100
}
