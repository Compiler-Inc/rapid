import Combine
import Foundation

@MainActor
final class TaskStore: ObservableObject {
    @Published private(set) var tasks: [TaskItem] = []
    @Published var showsDone = true

    var visible: [TaskItem] {
        return tasks.filter { showsDone || !$0.isDone }
    }

    var remainingPoints: Int {
        return tasks.filter { !$0.isDone }.reduce(0) { $0 + $1.effort.points }
    }

    func load(_ text: String) throws {
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .secondsSince1970
        tasks = try decoder.decode([TaskItem].self, from: Data(text.utf8))
    }

    func save() throws -> String {
        let encoder = JSONEncoder()
        encoder.dateEncodingStrategy = .secondsSince1970
        encoder.outputFormatting = [.sortedKeys]
        return String(decoding: try encoder.encode(tasks), as: UTF8.self)
    }

    func toggle(_ id: TaskItem.ID) {
        guard let index = tasks.firstIndex(where: { $0.id == id }) else { return }
        tasks[index].isDone.toggle()
    }

    func add(_ title: String, effort: Effort, due: Date? = nil) {
        let next = (tasks.map(\.id).max() ?? 0) + 1
        tasks.append(TaskItem(id: next, title: title, effort: effort, due: due))
    }
}
