let three = await handedBack(3), text = await handedBack("three"), list = await handedBack([1.5, 2])
print(three, text, list)
let word = await checked("checked")
print(word)
let here = try await perhaps("here", else: 1)
print(here)
do {
    let late = try await perhaps(nil as Int?, else: 9)
    print(late)
} catch {
    print(error)
}
let both = await Keeper(kept: "kept").pass(12)
print(both)
