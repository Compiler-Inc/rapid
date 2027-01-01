let eva = Employee(name: "eva", salary: 1200.5)
let sam = Manager(name: "sam", salary: 3000)
let zoe = Director(name: "zoe", salary: -1)
let guest = Visitor(name: "guest")
zoe.reports = [sam, eva]
let everyone: [Person] = [eva, sam, zoe, guest, Person(name: "pat")]
for person in everyone { print(rank(person)) }
sam.reports.append(guest)
print(rank(sam))
print(employees(in: everyone) == nil, employees(in: zoe.reports)?.count ?? -1)
print(payroll(everyone))
print(promoted(zoe)?.reports.count ?? -1, promoted(eva) == nil, promoted(nil) == nil)
