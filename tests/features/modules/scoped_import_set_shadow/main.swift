import class JobKit.Process

let set = RunnerSet()
set.add(Process(1))
set.add(Process(2))
print(set.count)
