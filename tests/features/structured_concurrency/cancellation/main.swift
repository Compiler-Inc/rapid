for outcome in await race() {
    print(outcome.id, outcome.finished, outcome.reason)
}
print(await cancelHandle())
