let first = SuspendingClock().systemEpoch
let second = ContinuousClock().systemEpoch
print(first == SuspendingClock().systemEpoch)
print(second == ContinuousClock().systemEpoch)
