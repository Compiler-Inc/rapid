@inline(never)
func within(_ part: Substring.UTF8View, _ index: String.Index) -> Bool {
    !(index < part.startIndex) && index < part.endIndex
}

@inline(never)
func matches<V: Collection>(_ view: V, _ first: String.Index, _ last: String.Index) -> Bool
where V.Index == String.Index {
    view.startIndex == first && view.endIndex == last
}

@inline(never)
func replace<V: Collection>(_ view: inout V, with other: V) -> (V.Index, V.Index, V.Index) {
    let start = view.startIndex
    let end = view.endIndex
    view = other
    return (start, end, view.endIndex)
}

let text = "a🐚e\u{301}z"
let bytes = text.utf8
let shell = bytes.index(after: bytes.startIndex)
let second = bytes.index(after: shell)
let after = bytes.index(shell, offsetBy: 4)
let part = bytes[shell..<after]
precondition(!within(part, bytes.startIndex))
precondition(within(part, shell))
precondition(within(part, second))
precondition(!within(part, after))
precondition(matches(part, text.index(after: text.startIndex), after))
precondition(matches(bytes[second..<second], second, second))
precondition(!matches(part, second, after))
var window = part
let bounds = replace(&window, with: bytes[second...])
precondition(bounds.0 == shell && bounds.1 == after && bounds.2 == bytes.endIndex)
precondition(window.startIndex == second)
let pair = text.utf16
let trail = pair.index(pair.startIndex, offsetBy: 2)
precondition(shell < trail && trail < after)
precondition(!(shell == trail))

struct Cursor {
    var state: (Substring.UTF8View, Int)
    var origin: String.Index
}

@inline(never)
func advance(_ cursor: inout Cursor) -> (Int, String.Index) {
    let saved = cursor.state.1
    let end = cursor.state.0.endIndex
    cursor.state.1 += 1
    cursor.origin = end
    return (saved, end)
}

var cursor = Cursor(state: (part, 7), origin: second)
let prior = advance(&cursor)
precondition(prior.0 == 7 && prior.1 == after)
precondition(cursor.state.1 == 8 && cursor.origin == after)
