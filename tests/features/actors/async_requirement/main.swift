let memory = MemoryStore(name: "memory")
let fixed = FixedStore(name: "fixed", answer: 40)
print(await copy(["a", "", "ccc"], from: fixed, to: memory))
print(await copy(["zz", "ccc", "a"], from: memory, to: fixed))
print(await copy(["zz"], from: memory, to: fixed))
print(await memory.value(for: "ccc") ?? -7, await memory.value(for: "zz") ?? -7)
let stores: [any Store] = [memory, fixed]
for store in stores {
    print(store.name, await store.count, await store.value(for: "a") ?? -7)
}
