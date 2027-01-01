for line in await deliver() {
    print(line)
}
let basket = await Basket.filled(tag: -12, with: [4, 0.125])
print(basket.tag, await basket.total)
print(try await basket.heaviest)
do {
    print(try await Basket(tag: 55).heaviest)
} catch {
    print("error \(error)")
}
