struct Series<Point> {
    var title: String
    var points: [Point]

    func kind() -> String {
        return "any series of \(points.count)"
    }
}

extension Series where Point == Int {
    func kind() -> String {
        return "integer series, last \(points.last ?? -1)"
    }

    func scaled(by factor: Int) -> Series<Double> {
        return Series<Double>(title: title + " scaled", points: points.map { Double($0 * factor) / 4 })
    }
}

extension Series<Double> {
    var peak: Double {
        var best = -1000.0
        for point in points where point > best {
            best = point
        }
        return best
    }
}

extension Series where Point: Hashable {
    var distinct: Int {
        return Set(points).count
    }
}
