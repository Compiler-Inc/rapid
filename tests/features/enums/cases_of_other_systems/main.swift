for number in 0...8 {
    guard let drawing = Drawing(rawValue: number) else {
        print(number, "none")
        continue
    }
    print(number, drawing.rawValue)
}
print(Drawing.desktop.rawValue, Drawing.window.rawValue)
for text in ["first", "hidden", "end", "last"] {
    print(text, Name(rawValue: text)?.rawValue ?? "none")
}
print(side(.left), side(.right), Set([Load.empty, .full(1), .full(1)]).count)
