for text in ["8", "-250", "0", "x8", ""] {
    print(text, number(from: text) ?? 9999, reciprocal(text) ?? -1, size(text)?.width ?? 9999)
}
print(doubledText("ab") ?? "nil", doubledText(nil) ?? "nil", doubledText("")?.count ?? -1)
print(scaled(6, by: 0.25) ?? -1, scaled(nil, by: 3) == nil)
print(total(["4", "five", "-60", "700"]))
print(size("12")?.height ?? 0)
