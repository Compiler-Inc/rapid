struct Address { var street = "Main"; var numbers = [1, 2] }
struct Person { var name = "Ann"; var address = Address(); var age: Int? = nil }

func shout(_ text: Reference<String>) { text.value += "!" }

struct Form {
    @Stored var person = Person()

    func edit() {
        shout($person.name)
        shout($person.address.street)
        $person.address.numbers.value.append(3)
        let age = $person.age
        age.value = 30
        print(person)
    }
}
