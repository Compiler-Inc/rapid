print(Label().text, Label().other ?? "", close(), maybe() ?? "")
show(.Words.count(3), .Words.count(4, "?"))
show(.Words.close)
let list: [String] = [.Words.close, .Words.count(1)]
print(list, close() == .Words.close, .Words.count(1) != close())

let paints: [Paint] = [.Dark.red, .Dark.Very.red(2), .Night.red, .Dark.red.darker(), .Mix(3).paint, .Mix(3).twice().paint,
                       .Mix.init(5).paint, .Mix.usual.paint, .Mix.make(4).paint, .Mix[6]]
print(paints.map(\.name))
var paint: Paint? = .Dark.red
paint = .Mix(9).paint
print(paint?.name ?? "none", paint == .Dark.red)
print(pick(.Dark.red), pick(.Night.blue))

let box: Box<Int> = .Kinds.one(3)
print(box.value, value(of: .Kinds.one("x") as Box<String>))
let first: () -> Step = { .Usual.first }
print(first(), steps(0), steps(1))
