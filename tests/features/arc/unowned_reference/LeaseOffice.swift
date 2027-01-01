func sign(_ tenant: Tenant, flat: Int, rent: Double) -> String {
    let lease = Lease(flat: flat, tenant: tenant, rent: rent)
    tenant.lease = lease
    return lease.text()
}

func raise(_ lease: Lease, by amount: Double) -> String {
    lease.rent += amount
    return lease.tenant.name + " pays \(lease.rent)"
}

struct Reminder {
    unowned var tenant: Tenant
    var days: Int8

    func text() -> String { "\(tenant.name) in \(days)" }
}
