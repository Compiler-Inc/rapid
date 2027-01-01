var staff = [
    Employee(name: "Ari", active: true, salary: 1000, address: Address(street: "Mill Road", number: 7), tags: ["new"]),
    Employee(name: "Bea", active: false, salary: 2000, address: Address(street: "Lake Lane", number: -3), tags: []),
    Employee(name: "Cy", active: true, salary: 512.5, address: Address(street: "Hill", number: 7), tags: ["x", "y"]),
]
let changed = reorganize(staff)
for employee in changed { print(line(employee)) }
for employee in staff { print(line(employee)) }
print(move(&staff, from: 7, to: 300), move(&staff, from: 8, to: 9))
rename(&staff[2], to: "Cyrus")
for employee in staff { print(line(employee)) }
