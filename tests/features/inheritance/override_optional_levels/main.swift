use(A()); use(B()); use(C()); useB(B()); useB(C())
let all: [A] = [A(), B(), C()]; for x in all { print(x.f(7)) }
