func choose(_ flag: Bool, _ p: Int!, _ fallback: Int) -> Int {
    return flag ? p : fallback
}

print(choose(true, 9, 3))
print(choose(false, 9, 3))
