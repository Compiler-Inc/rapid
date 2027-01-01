import SwiftUI

struct TaskRow: View {
    let task: TaskItem
    let onToggle: (Int) -> Void

    var body: some View {
        HStack(spacing: 2) {
            if task.isDone {
                Color.gray.frame(width: 6, height: 12)
            }
            Color.blue.frame(width: CGFloat(task.effort.points * 10), height: 12)
        }
        .onTapGesture { onToggle(task.id) }
    }
}

struct BoardView: View {
    @ObservedObject var store: TaskStore

    var header: String {
        let done = store.tasks.filter { $0.isDone }.count
        return "\(done) of \(store.tasks.count) done, \(store.remainingPoints) points left"
    }

    var rows: [TaskRow] {
        store.visible.map { task in
            TaskRow(task: task, onToggle: { store.toggle($0) })
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 3) {
            ForEach(store.visible) { task in
                TaskRow(task: task) { store.toggle($0) }
            }
        }
    }
}
