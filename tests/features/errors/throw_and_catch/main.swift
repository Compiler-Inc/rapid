var purse = Purse(coins: 20, locked: false)
print(attempt(&purse, 5))
print(attempt(&purse, -5))
print(attempt(&purse, 16))
print(attempt(&purse, 0))
do {
    print(try takeTwice(&purse, 4))
    print(try takeTwice(&purse, 4))
    print("not printed")
} catch {
    print("caught \(error)", purse.coins)
}
purse.locked = true
print(attempt(&purse, 1))
