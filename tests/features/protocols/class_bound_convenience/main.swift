let first = Entry(4)
let second = Entry(9, access: Access(label: "custom"))
print(first.value, first.access.label)
print(second.value, second.access.label)
