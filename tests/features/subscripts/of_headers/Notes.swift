import Foundation

// A subscript of a header has no accessors in its interface: it can be set unless it says `{ get }`.
struct Notes {
    let rows = NSMutableArray(array: ["a", "b", "c"])
    let names = NSMutableDictionary()
    let order = NSMutableOrderedSet(array: [1, 2, 3])

    func change() {
        rows[1] = "B"
        rows[3] = NSMutableArray(array: [0, 0])
        (rows[3] as! NSMutableArray)[1] = 7
        names["one"] = 1
        names["two"] = rows[1]
        names["one"] = nil
        order[0] = 9
    }
}

extension NSMutableDictionary {
    func count(_ word: String) {
        self[word] = (self[word] as? Int ?? 0) + 1
    }
}
