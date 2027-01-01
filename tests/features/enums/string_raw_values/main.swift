let found = parse(["active", "onHold", "on-hold", "", "Archived", "archived", "waiting for a second review"])
print(found.count)
for status in found {
    print(label(status), status.rawValue.count)
}
print(Status(rawValue: "nope") == nil, Status.active.rawValue)
print(isYes("y") == true, isYes("n") == false, isYes("x") == nil)
