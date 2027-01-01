func rxNamed(_ s: String) throws {
    let d = /(?<year>\d{4})-(?<month>\d\d)(?:-(?<day>\d\d))?/
    guard let m = try d.wholeMatch(in: s) else { print("none"); return }
    print(m.year, m.month, m.day as Any, m.output.year, type(of: d))
    let (_, y, mo, _) = m.output; print(y, mo)
}
