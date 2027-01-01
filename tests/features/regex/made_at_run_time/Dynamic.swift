struct Rx { nonisolated(unsafe) static let id = /[A-Z]{2}\d+/; let r: Regex<Substring> = /q/; var c: Regex<(Substring, Substring)> { /(z)/ } }
func rxDynamic(_ p: String) throws {
    let r = try Regex(p), t = try Regex(p, as: (Substring, Substring).self)
    print("ab12".firstMatch(of: r)?.output.count as Any, "ab12".firstMatch(of: t)?.1 as Any, "XY9".contains(Rx.id), "q".contains(Rx().r), "z".firstMatch(of: Rx().c)!.1)
    do { _ = try Regex("(") } catch { print("bad pattern") }
}
