import Foundation

final class Entry: NSObject {
    @objc let item: NSString
    init(_ item: NSString) { self.item = item }
    @objc func item(forTag tag: String) -> Any? {
        return tag == "k" ? item : nil
    }
    @objc func item(forCode code: Int) -> Any? {
        return code == 1 ? item : nil
    }
}

func readBridged(_ entry: Entry?) -> String? {
    return entry?.item as String?
}

func readDirect(_ entry: Entry) -> String {
    return entry.item as String
}

func readAsAny(_ entry: Entry) -> Any {
    return entry.item
}

func readMethod(_ entry: Entry) -> (String) -> Any? {
    return entry.item
}
