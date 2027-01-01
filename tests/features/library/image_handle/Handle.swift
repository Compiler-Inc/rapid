struct Page { var number: Int }

/* A struct whose `next` changes nothing itself: the loop holds it as a value. */
func total(_ all: AnySequence<Page>) -> Int {
    var sum = 0
    for page in all { sum += page.number }
    return sum
}

func same(_ p: UnsafeRawPointer = #dsohandle) -> Bool { p == #dsohandle }

func handles() {
    let here = #dsohandle
    print(type(of: here), same(), same(here), same(here + 8))
    print(here.load(as: UInt32.self) == 0xfeed_facf)
    print(total(AnySequence([Page(number: 3), Page(number: 4)])))
}
