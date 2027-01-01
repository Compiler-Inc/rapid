struct Ticket: ~Copyable { let a = 1, b = 2 }
print(one(Ticket.self), same(Ticket.self), both(Int.self), mixed(Ticket.self), nested(String.self))
