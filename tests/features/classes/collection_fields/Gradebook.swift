final class Gradebook {
    var course: String
    var order: [String] = []
    var scores: [String: [Int]] = [:]
    var bonus: [Double] = [0.5, 1.25]
    private(set) var changes = 0

    init(course: String) {
        self.course = course
    }

    func add(_ score: Int, for student: String) {
        if scores[student] == nil {
            order.append(student)
            scores[student] = []
        }
        scores[student]?.append(score)
        changes += 1
    }

    func total(for student: String) -> Int? {
        guard let list = scores[student] else { return nil }
        var sum = 0
        for score in list {
            sum += score
        }
        return sum
    }

    func remove(_ student: String) -> [Int]? {
        order.removeAll { $0 == student }
        changes += 1
        return scores.removeValue(forKey: student)
    }
}
