import Foundation

@objc protocol DownloadObserver {
    func downloadDidStart(_ name: String)
    @objc optional func download(_ name: String, didReceive bytes: Int)
    @objc optional func shouldRetry(_ name: String, attempt: Int) -> Bool
    @objc optional var limit: Int { get }
}

final class Download {
    let name: String
    let chunks: [Int]

    init(name: String, chunks: [Int]) {
        self.name = name
        self.chunks = chunks
    }

    func run(observer: any DownloadObserver) -> String {
        observer.downloadDidStart(name)
        let limit = observer.limit ?? 1000
        var total = 0
        for chunk in chunks where total + chunk <= limit {
            total += chunk
            observer.download?(name, didReceive: chunk)
        }
        var attempt = 1
        while attempt < 5, observer.shouldRetry?(name, attempt: attempt) ?? false {
            attempt += 1
        }
        let reports = observer.download != nil
        return "\(name) \(total) \(attempt) \(reports)"
    }
}
