protocol Holder {
    associatedtype Data
    var data: Data { get }
}

protocol SeqHolder: Holder {
    associatedtype Data: Sequence
}

protocol ColHolder: Holder {
    associatedtype Data: Collection
}

func describe<X>(_ value: X) -> String {
    return "\(value)"
}

func pickDirect<T: ColHolder>(_ holder: T, _ item: T.Data.Element.Element) -> String
    where T.Data.Element: Collection
{
    return describe(item)
}

func pickFirst<T: ColHolder>(_ holder: T) -> String
    where T.Data.Element: Collection
{
    if let row = holder.data.first, let cell = row.first {
        return describe(cell)
    }
    return "empty"
}

func collectAll<T: SeqHolder>(_ holder: T) -> [String]
    where T.Data.Element: Sequence
{
    var out: [String] = []
    for row in holder.data {
        for cell in row {
            out.append(describe(cell))
        }
    }
    return out
}

func firstIter<T: SeqHolder>(_ holder: T) -> String
    where T.Data.Element: Sequence
{
    for row in holder.data {
        var it = row.makeIterator()
        if let cell = it.next() {
            return describe(cell)
        }
    }
    return "none"
}

extension SeqHolder where Data.Element: Sequence {
    func formatItem(_ item: Data.Element.Element) -> String {
        return describe(item)
    }
}

struct ColGrid: ColHolder {
    typealias Data = [[Int]]
    var data: [[Int]]
}

struct SeqGrid: SeqHolder {
    typealias Data = [[Int]]
    var data: [[Int]]
}
