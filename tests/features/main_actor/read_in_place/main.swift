let model = Model(name: "m")
print(label(model), text(Card()))
print(text(changed(Card())))
print(await waits(model, changed(Card())))
