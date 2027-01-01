measure(Value<Int, String>(number: 4), Source<Int>(number: 9))
let keyed = [nextSlot(): 8, Slot<String>(index: 2): 12]
print(keyed[Slot<String>(index: 1)]!)
let values = [numbered(15), Value<Int, String>(number: 18)]
print(values[0].number, values[1].number)
