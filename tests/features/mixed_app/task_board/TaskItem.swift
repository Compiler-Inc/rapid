import Foundation

enum Effort: String, Codable, CaseIterable {
    case small
    case medium
    case large = "very_large"

    var points: Int {
        switch self {
        case .small: return 1
        case .medium: return 5
        case .large: return 13
        }
    }
}

struct TaskItem: Codable, Identifiable, Equatable {
    let id: Int
    var title: String
    var effort: Effort
    var due: Date?
    var isDone = false

    enum CodingKeys: String, CodingKey {
        case id
        case title
        case effort
        case due = "due_at"
        case isDone = "done"
    }
}
