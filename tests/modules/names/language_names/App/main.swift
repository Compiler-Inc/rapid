import Lib
import Observation

struct Fixed: Clock, Observable {
    func now() -> Int { 5 }
    func see() -> Int { 6 }
}

func read(_ c: any Clock) -> Int { c.now() }
func look<T: Observable>(_ t: T) -> Int { t.see() }

print(Stamp(clock: Fixed()).text(), read(Fixed()), look(Fixed()))
print(Regex().say(), Task(3).say(), ObservationRegistrar().say())
