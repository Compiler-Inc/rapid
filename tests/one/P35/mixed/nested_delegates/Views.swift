import Foundation

struct Loader {
    var log: [String] = []

    func makeCoordinator() -> Coordinator { Coordinator(name: "nested") }

    func session(_ c: Coordinator) -> URLSession {
        let s = URLSession(configuration: .ephemeral, delegate: c, delegateQueue: nil)
        return s
    }

    /// Its methods satisfy optional requirements of protocols of a header.
    final class Coordinator: NSObject, URLSessionTaskDelegate, NSCacheDelegate, StreamDelegate {
        let name: String
        var seen: [String] = []
        init(name: String) { self.name = name }

        func cache(_ cache: NSCache<AnyObject, AnyObject>, willEvictObject obj: Any) { seen.append("evict \(obj)") }
        func urlSession(_ session: URLSession, didBecomeInvalidWithError error: (any Error)?) { seen.append("invalid") }
        func stream(_ aStream: Stream, handle eventCode: Stream.Event) { seen.append("event \(eventCode.rawValue)") }
    }
}

enum Outer {
    struct Middle {
        class Deep: NSObject, XMLParserDelegate {
            var names: [String] = []
            func parser(_ parser: XMLParser, didStartElement elementName: String, namespaceURI: String?,
                        qualifiedName qName: String?, attributes attributeDict: [String: String] = [:]) {
                names.append(elementName + attributeDict.keys.sorted().joined(separator: ","))
            }
            func parserDidEndDocument(_ parser: XMLParser) { names.append("end") }
        }
    }
}
