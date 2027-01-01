print(listing("total_2 = (price + 12.50) * 3"))
print(listing("greeting = 'hello there' + averylongname"))
print(listing("a ? b"))
print(listing("x = 'open"))
print("[" + listing("  \n ") + "]")
do {
    let found = try tokens("-7 b")
    print(found.count, found[0] == .symbol("-"), found[1] == .number(7), found[2] == .name("c"))
} catch {
    print(error)
}
