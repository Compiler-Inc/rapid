func rxSimple(_ s: String) {
    let r = /(\d+)-(\w+)/
    if let m = s.firstMatch(of: r) { print(m.0, m.1, m.2, m.output, s.distance(from: s.startIndex, to: m.range.lowerBound)) }
    print(s.contains(/b+/), s.wholeMatch(of: /.*/) != nil, type(of: r))
}
