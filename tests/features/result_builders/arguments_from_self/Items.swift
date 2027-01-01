// The builder of a library requirement has the conforming type as its argument; the body takes its types from there.
import CoreTransferable
import UniformTypeIdentifiers

struct Note: Codable, Transferable {
    var title: String
    static var transferRepresentation: some TransferRepresentation {
        ProxyRepresentation(exporting: \.title)
    }
}

struct Card: Codable {
    var name: String
}

extension Card: Transferable {
    static var transferRepresentation: some TransferRepresentation {
        CodableRepresentation(contentType: .json)
        ProxyRepresentation(exporting: \.name)
    }
}

struct Label: Transferable {
    var text: String
    static var transferRepresentation: some TransferRepresentation {
        ProxyRepresentation { $0.text }
    }
}

struct Box<Value: Sendable>: Transferable {
    var value: Value
    static var transferRepresentation: some TransferRepresentation {
        ProxyRepresentation { (box: Box) in "\(box.value)" }
    }
}
