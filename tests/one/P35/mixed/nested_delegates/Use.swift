import Foundation

final class Holder: NSObject {
    var delegate: NSCacheDelegate?
    var stream: StreamDelegate?
}

func run() {
    let c = Loader().makeCoordinator()
    let cache = NSCache<NSString, NSNumber>()
    cache.delegate = c
    cache.setObject(4, forKey: "k")
    cache.removeAllObjects()
    print(c.seen, c.responds(to: #selector(NSCacheDelegate.cache(_:willEvictObject:))),
          c.responds(to: #selector(URLSessionDelegate.urlSession(_:didBecomeInvalidWithError:))),
          c.responds(to: #selector(URLSessionDelegate.urlSessionDidFinishEvents(forBackgroundURLSession:))))

    let holder = Holder()
    holder.delegate = c
    holder.stream = c
    holder.stream?.stream?(InputStream(data: Data()), handle: .openCompleted)
    print(c.seen.count, holder.delegate === c, c.seen.last ?? "")

    let deep = Outer.Middle.Deep()
    let parser = XMLParser(data: Data("<a x='1'><b/></a>".utf8))
    parser.delegate = deep
    print(parser.parse(), deep.names)
}
