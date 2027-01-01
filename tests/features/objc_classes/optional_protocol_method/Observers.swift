import Foundation

final class QuietObserver: NSObject, DownloadObserver {
    var started: [String] = []

    func downloadDidStart(_ name: String) {
        started.append(name)
    }
}

final class FullObserver: NSObject, DownloadObserver {
    var events: [String] = []
    let limit: Int

    init(limit: Int) {
        self.limit = limit
    }

    func downloadDidStart(_ name: String) {
        events.append("start " + name)
    }

    func download(_ name: String, didReceive bytes: Int) {
        events.append("got \(bytes)")
    }

    func shouldRetry(_ name: String, attempt: Int) -> Bool {
        events.append("retry \(attempt)")
        return attempt < 3
    }
}
