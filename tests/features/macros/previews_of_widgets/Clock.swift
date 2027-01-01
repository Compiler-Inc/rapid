import SwiftUI
import WidgetKit

struct ClockEntry: TimelineEntry {
    let date: Date
    var title = "now"
}

struct ClockProvider: TimelineProvider {
    func placeholder(in context: Context) -> ClockEntry { ClockEntry(date: .distantPast) }
    func getSnapshot(in context: Context, completion: @escaping (ClockEntry) -> Void) { completion(ClockEntry(date: .distantPast)) }
    func getTimeline(in context: Context, completion: @escaping (Timeline<ClockEntry>) -> Void) {
        completion(Timeline(entries: [ClockEntry(date: .distantPast)], policy: .never))
    }
}

struct ClockWidget: Widget {
    var body: some WidgetConfiguration {
        StaticConfiguration(kind: "clock", provider: ClockProvider()) { entry in
            Text(entry.title)
        }
        .supportedFamilies([.systemSmall, .systemMedium])
    }
}

#Preview(as: .systemSmall) {
    ClockWidget()
} timeline: {
    ClockEntry(date: .distantPast)
    ClockEntry(date: .distantFuture, title: "later")
}

#Preview("With a provider", as: WidgetFamily.systemMedium) {
    ClockWidget()
} timelineProvider: {
    ClockProvider()
}

#Preview("A view of the widget", traits: .sizeThatFitsLayout) {
    Text(ClockEntry(date: .distantPast).title)
}
