let variables = ["x": 7, "total": -120]
let sources = [
    "1 + 2 * 3 - 4", "(1 + 2) * (3 - 14)", "-x * -(x + 1)", "total / x / 2", "8 / (x - 7)",
    "y + 1", "3 +", "(4 * 5", "4 5 ) 6", "2 $ 2", "",
]
for source in sources {
    print(answer(source, variables))
}
