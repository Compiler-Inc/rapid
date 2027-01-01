final class Tenant {
    let name: String
    var lease: Lease?

    init(name: String) {
        self.name = name
    }

    deinit {
        print("tenant \(name) left")
    }
}

final class Lease {
    let flat: Int
    unowned let tenant: Tenant
    var rent: Double

    init(flat: Int, tenant: Tenant, rent: Double) {
        self.flat = flat
        self.tenant = tenant
        self.rent = rent
    }

    func text() -> String {
        return "\(tenant.name) rents \(flat) for \(rent)"
    }

    deinit {
        print("lease \(flat) ended")
    }
}
