let sacks = [2.5, 4, -1, 10.25, 0.5].map { Sack(label: "sack of \($0)", weight: $0) }
print(pageWeights(sacks, size: 2), sacks.totalWeight())
print(pageWeights(sacks.dropFirst(3), size: 9), pageWeights([Sack](), size: 3))
let coins = [5, 10, 5, 10, 10, 5, 5, 10].map { Coin(weight: $0) }
print(pageWeights(coins, size: 3), distinctPages(coins, size: 2))
for page in "paged text".paged(by: 4) {
    print(page.number, String(page.elements), page.contains("e"))
}
let pages = Array(coins.paged(by: 2))
print(pages[0] == pages[1], pages[0].elements == pages[1].elements, pages.count)
