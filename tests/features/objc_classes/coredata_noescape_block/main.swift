import CoreData

func runSync(_ ctx: NSManagedObjectContext) {
    var count = 0
    ctx.performAndWait {
        count += 1
    }
    print(count)
}

func runMaybe(_ ctx: NSManagedObjectContext, wait: Bool) {
    let work = { ctx.reset() }
    wait ? ctx.performAndWait(work) : ctx.perform(work)
    print("ok")
}

let ctx = NSManagedObjectContext(concurrencyType: .mainQueueConcurrencyType)
runSync(ctx)
runMaybe(ctx, wait: true)
