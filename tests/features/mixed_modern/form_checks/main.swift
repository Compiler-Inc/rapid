let forms = [
    Form(name: "al", age: 15, agreed: false),
    Form(name: "beatrix", age: 47, agreed: true, email: "b@example.org"),
]
for form in forms {
    for strict in [true, false] {
        let reviewed = signUp(strict: strict, ages: [12, 17, 60])(form)
        print(reviewed.name, reviewed.age, reviewed.agreed, reviewed.name.count, reviewed.problems)
    }
}
