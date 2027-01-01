let catalog = Catalog(shelves: [
    "maps": [
        Volume(id: 11, title: "coast", price: 80.5, traits: [.rare, .damaged]),
        Volume(id: 12, title: "alps", price: 7.25),
        Volume(id: 13, title: "delta", price: 19, traits: .rare),
    ],
    "bare": [],
])
let model = LibraryModel(catalog: catalog)
print(headline(model))
await model.load("maps")
print(headline(model), model.rareTitles, model.total(\.price))
print(model.volumes.map(\.id), model.volumes.map(\.traits.rawValue))
await model.load("attic")
print(headline(model), model.volumes.count)
await model.load("bare")
print(headline(model), model.rareTitles, await catalog.requests)
