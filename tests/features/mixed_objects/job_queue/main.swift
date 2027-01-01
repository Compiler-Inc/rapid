func runQueue() {
    let queue = JobQueue()
    let copy = CopyJob(files: "a", "b", "c", priority: 7)
    copy?.completion = { job, success in
        print(job.name, success, (job as? CopyJob)?.files ?? [])
        queue.add(Job(name: "follow up", priority: 1))
    }
    queue.add(Job(name: "sweep"))
    queue.add(copy)
    queue.add(CopyJob(priority: 9))
    queue.add(Job(name: "", priority: 2))
    queue.add(RetryJob(name: "upload", priority: 6))
    let result = queue.drain(retries: 2)
    print(result.done, result.failed, queue.cost)
    queue.add(RetryJob(name: "sync"))
    queue.add(RetryJob(name: "urgent", priority: 10))
    print(queue.drain(retries: 1))
    for line in queue.log { print(line) }
    print(queue.cost)
}

runQueue()
