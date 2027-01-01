#include "../compiler/system_io_emit.h"
#include <assert.h>
#include <unistd.h>

/* File tests. */
static const char file_tests[] =
    "@_silgen_name(\"sio_file_default\") func fmDefault() -> FileManager\n"
    "@_silgen_name(\"sio_file_read\") func fmRead(_ url: URL) throws -> Data\n"
    "@_silgen_name(\"sio_file_write\") func fmWrite(_ data: Data, _ url: URL) throws\n"
    "@_silgen_name(\"sio_file_atomic\") func fmAtomic(_ data: Data, _ url: URL) throws\n"
    "@_silgen_name(\"sio_file_exists\") func fmExists(_ fm: FileManager, _ path: String) -> Bool\n"
    "@_silgen_name(\"sio_file_is_directory\") func fmIsDir(_ fm: FileManager, _ path: String) -> Bool\n"
    "@_silgen_name(\"sio_file_remove\") func fmRemove(_ fm: FileManager, _ url: URL) throws\n"
    "@_silgen_name(\"sio_file_create_directory\") func fmCreate(_ fm: FileManager, _ url: URL, _ parents: Bool) throws\n"
    "@_silgen_name(\"sio_file_contents\") func fmContents(_ fm: FileManager, _ url: URL) throws -> [URL]\n"
    "@_silgen_name(\"sio_file_copy\") func fmCopy(_ fm: FileManager, _ src: URL, _ dst: URL) throws\n"
    "@_silgen_name(\"sio_file_move\") func fmMove(_ fm: FileManager, _ src: URL, _ dst: URL) throws\n"
    "@_silgen_name(\"sio_file_temporary_directory\") func fmTemporary(_ fm: FileManager) -> URL\n"
    "\n"
    "func testFile() throws {\n"
    "    let fm = fmDefault()\n"
    "    precondition(fm === FileManager.default)\n"
    "    precondition(fmTemporary(fm) == fm.temporaryDirectory)\n"
    "    let cwd = URL(fileURLWithPath: fm.currentDirectoryPath, isDirectory: true)\n"
    "    let root = cwd.appendingPathComponent(UUID().uuidString, isDirectory: true)\n"
    "    try fm.createDirectory(at: root, withIntermediateDirectories: false)\n"
    "    defer { try! fm.removeItem(at: root) }\n"
    "    let folder = root.appendingPathComponent(\"nested/space λ\", isDirectory: true)\n"
    "    let file = folder.appendingPathComponent(\"🌍.bin\")\n"
    "    let copy = folder.appendingPathComponent(\"copy\")\n"
    "    let moved = folder.appendingPathComponent(\"renamed\")\n"
    "    func failure(_ action: () throws -> Void, _ reference: () throws -> Void) {\n"
    "        func errorOf(_ f: () throws -> Void) -> NSError {\n"
    "            do { try f(); preconditionFailure(\"expected a file error\") }\n"
    "            catch { return error as NSError }\n"
    "        }\n"
    "        let a = errorOf(action), b = errorOf(reference)\n"
    "        precondition(a.domain == b.domain && a.code == b.code)\n"
    "    }\n"
    "    precondition(!fmExists(fm,file.path) && !fmIsDir(fm,file.path))\n"
    "    failure({ _ = try fmRead(file) }, { _ = try Data(contentsOf: file) })\n"
    "    failure({ try fmWrite(Data(),file) }, { try Data().write(to: file) })\n"
    "    failure({ try fmAtomic(Data(),file) }, { try Data().write(to: file, options: .atomic) })\n"
    "    failure({ try fmRemove(fm,file) }, { try fm.removeItem(at: file) })\n"
    "    failure({ try fmCopy(fm,file,copy) }, { try fm.copyItem(at: file, to: copy) })\n"
    "    failure({ try fmMove(fm,file,moved) }, { try fm.moveItem(at: file, to: moved) })\n"
    "    failure({ _ = try fmContents(fm,folder) },\n"
    "            { _ = try fm.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil) })\n"
    "    failure({ try fmCreate(fm,folder,false) },\n"
    "            { try fm.createDirectory(at: folder, withIntermediateDirectories: false) })\n"
    "    try fmCreate(fm,folder,true)\n"
    "    precondition(fmExists(fm,folder.path) && fmIsDir(fm,folder.path))\n"
    "    let big = Data(repeating: 0xa9, count: 8192)\n"
    "    for bytes in [Data(), Data([0,1,255]), big, big[7..<134]] {\n"
    "        try fmWrite(bytes,file)\n"
    "        let direct = try Data(contentsOf: file)\n"
    "        precondition(direct == bytes)\n"
    "        try fmAtomic(bytes + Data([0]),file)\n"
    "        let atomic = try fmRead(file)\n"
    "        precondition(atomic == bytes + Data([0]))\n"
    "    }\n"
    "    precondition(fmExists(fm,file.path) && !fmIsDir(fm,file.path))\n"
    "    try fmCopy(fm,file,copy)\n"
    "    try fmMove(fm,copy,moved)\n"
    "    let names = try fmContents(fm,folder).map(\\.lastPathComponent)\n"
    "    precondition(Set(names) == [file.lastPathComponent, \"renamed\"])\n"
    "    let a = try fmRead(file), b = try fmRead(moved)\n"
    "    precondition(a == b && !fmExists(fm,copy.path))\n"
    "    try fmRemove(fm,moved)\n"
    "    try fmRemove(fm,file)\n"
    "    let empty = try fmContents(fm,folder)\n"
    "    precondition(empty.isEmpty)\n"
    "    try fmRemove(fm,folder)\n"
    "    precondition(!fmExists(fm,folder.path))\n"
    "}\n";

/* Defaults tests. */

static const char defaults_tests[] =
    "@_silgen_name(\"sio_defaults_standard\") func sioDefaultsStandard() -> UserDefaults\n"
    "@_silgen_name(\"sio_defaults_suite\") func sioDefaultsSuite(_ name: String) -> UserDefaults?\n"
    "@_silgen_name(\"sio_defaults_get_bool\") func sioDefaultsGetBool(_ d: UserDefaults, _ k: String) -> Bool\n"
    "@_silgen_name(\"sio_defaults_set_bool\") func sioDefaultsSetBool(_ d: UserDefaults, _ k: String, _ v: Bool)\n"
    "@_silgen_name(\"sio_defaults_get_int\") func sioDefaultsGetInt(_ d: UserDefaults, _ k: String) -> Int\n"
    "@_silgen_name(\"sio_defaults_set_int\") func sioDefaultsSetInt(_ d: UserDefaults, _ k: String, _ v: Int)\n"
    "@_silgen_name(\"sio_defaults_get_double\") func sioDefaultsGetDouble(_ d: UserDefaults, _ k: String) -> Double\n"
    "@_silgen_name(\"sio_defaults_set_double\") func sioDefaultsSetDouble(_ d: UserDefaults, _ k: String, _ v: Double)\n"
    "@_silgen_name(\"sio_defaults_get_string\") func sioDefaultsGetString(_ d: UserDefaults, _ k: String) -> String?\n"
    "@_silgen_name(\"sio_defaults_set_string\") func sioDefaultsSetString(_ d: UserDefaults, _ k: String, _ v: String)\n"
    "@_silgen_name(\"sio_defaults_get_data\") func sioDefaultsGetData(_ d: UserDefaults, _ k: String) -> Data?\n"
    "@_silgen_name(\"sio_defaults_set_data\") func sioDefaultsSetData(_ d: UserDefaults, _ k: String, _ v: Data)\n"
    "@_silgen_name(\"sio_defaults_remove\") func sioDefaultsRemove(_ d: UserDefaults, _ k: String)\n"
    "@_silgen_name(\"sio_defaults_contains\") func sioDefaultsContains(_ d: UserDefaults, _ k: String) -> Bool\n"
    "@_silgen_name(\"sio_defaults_clear_suite\") func sioDefaultsClearSuite(_ d: UserDefaults, _ name: String)\n"
    "\n"
    "func testDefaults() {\n"
    "    precondition(sioDefaultsStandard() === UserDefaults.standard)\n"
    "    let suite = \"test.defaults.\" + UUID().uuidString\n"
    "    guard let d = sioDefaultsSuite(suite) else { preconditionFailure() }\n"
    "    defer { d.removePersistentDomain(forName: suite) }\n"
    "    let key = suite + \".🔑\"\n"
    "    precondition(!sioDefaultsContains(d, key))\n"
    "    precondition(!sioDefaultsGetBool(d, key) && sioDefaultsGetInt(d, key) == 0)\n"
    "    precondition(sioDefaultsGetDouble(d, key) == 0 && sioDefaultsGetString(d, key) == nil)\n"
    "    precondition(sioDefaultsGetData(d, key) == nil)\n"
    "    for x in [false, true] {\n"
    "        sioDefaultsSetBool(d, key, x)\n"
    "        precondition(sioDefaultsContains(d, key) && d.bool(forKey: key) == x)\n"
    "        precondition(sioDefaultsGetBool(d, key) == x)\n"
    "    }\n"
    "    for x in [Int.min, -1, 0, 42, Int.max] {\n"
    "        sioDefaultsSetInt(d, key, x)\n"
    "        precondition(sioDefaultsGetInt(d, key) == x && d.integer(forKey: key) == x)\n"
    "    }\n"
    "    for x in [-13.875, 0.0, 3.14, 1e200] {\n"
    "        sioDefaultsSetDouble(d, key, x)\n"
    "        precondition(sioDefaultsGetDouble(d, key) == x && d.double(forKey: key) == x)\n"
    "    }\n"
    "    for x in [\"\", \"short\", String(repeating: \"élan 🚀\\n\", count: 128)] {\n"
    "        sioDefaultsSetString(d, key, x)\n"
    "        precondition(sioDefaultsGetString(d, key) == x && d.string(forKey: key) == x)\n"
    "    }\n"
    "    sioDefaultsRemove(d, key)\n"
    "    precondition(!sioDefaultsContains(d, key) && d.object(forKey: key) == nil)\n"
    "    for x in [Data(), Data([0, 255]), Data(repeating: 111, count: 8192)] {\n"
    "        sioDefaultsSetData(d, key, x)\n"
    "        precondition(sioDefaultsGetData(d, key) == x && d.data(forKey: key) == x)\n"
    "    }\n"
    "    d.set(\"test\", forKey: suite)\n"
    "    sioDefaultsClearSuite(d, suite)\n"
    "    precondition(!sioDefaultsContains(d, key) && !sioDefaultsContains(d, suite))\n"
    "}\n";

/* Notification tests. */

static const char notification_tests[] =
    "@_silgen_name(\"sio_center_default\") func sioCenterDefault() -> NotificationCenter\n"
    "@_silgen_name(\"sio_center_create\") func sioCenterCreate() -> NotificationCenter\n"
    "@_silgen_name(\"sio_notification_post\") func sioNotificationPost(_ c: NotificationCenter, _ name: Notification.Name, _ sender: AnyObject?)\n"
    "@_silgen_name(\"sio_notification_post_info\") func sioNotificationPostInfo(_ c: NotificationCenter, _ name: Notification.Name, _ sender: AnyObject?, _ info: [AnyHashable: Any])\n"
    "@_silgen_name(\"sio_notification_add\") func sioNotificationAdd(_ c: NotificationCenter, _ name: Notification.Name, _ sender: AnyObject?, _ observer: @escaping @Sendable (Notification) -> Void) -> NSObjectProtocol\n"
    "@_silgen_name(\"sio_notification_remove\") func sioNotificationRemove(_ c: NotificationCenter, _ token: NSObjectProtocol)\n"
    "\n"
    "private final class NoticeLog: @unchecked Sendable {\n"
    "    var events = [Notification]()\n"
    "}\n"
    "private final class NoticeLife: Sendable {}\n"
    "\n"
    "func testNotification() {\n"
    "    precondition(sioCenterDefault() === NotificationCenter.default)\n"
    "    let center = sioCenterCreate()\n"
    "    precondition(center !== NotificationCenter.default)\n"
    "    let name = Notification.Name(\"test.\" + UUID().uuidString)\n"
    "    let sender = NSObject()\n"
    "    let log = NoticeLog()\n"
    "    weak var weakLife: NoticeLife?\n"
    "    autoreleasepool {\n"
    "        let life = NoticeLife()\n"
    "        weakLife = life\n"
    "        let token = sioNotificationAdd(center, name, sender) { [life] n in\n"
    "            withExtendedLifetime(life) { log.events.append(n) }\n"
    "        }\n"
    "        sioNotificationPost(center, name, NSObject())\n"
    "        sioNotificationPost(center, Notification.Name(\"unrelated\"), sender)\n"
    "        precondition(log.events.isEmpty)\n"
    "        sioNotificationPost(center, name, sender)\n"
    "        precondition(log.events.count == 1 && log.events[0].userInfo == nil)\n"
    "        let text = String(repeating: \"🐚\", count: 90)\n"
    "        sioNotificationPostInfo(center, name, sender, [\"text\": text, 42: [1, 2, 3]])\n"
    "        precondition(log.events.count == 2 && log.events[1].name == name)\n"
    "        precondition(log.events[1].object as? NSObject === sender)\n"
    "        precondition(log.events[1].userInfo?[\"text\"] as? String == text)\n"
    "        precondition(log.events[1].userInfo?[42] as? [Int] == [1, 2, 3])\n"
    "        center.post(name: name, object: sender)\n"
    "        precondition(log.events.count == 3)\n"
    "        sioNotificationRemove(center, token)\n"
    "        sioNotificationPost(center, name, sender)\n"
    "        precondition(log.events.count == 3)\n"
    "    }\n"
    "    precondition(weakLife == nil)\n"
    "    let observer = sioNotificationAdd(center, name, nil) { n in log.events.append(n) }\n"
    "    sioNotificationPost(center, name, nil)\n"
    "    precondition(log.events.count == 4 && log.events.last?.object == nil)\n"
    "    center.removeObserver(observer)\n"
    "}\n";

/* Dispatch tests. */

static const char dispatch_declarations[] =
    "typealias SioWork = @convention(block) @Sendable () -> Void\n"
    "typealias SioRawLock = UnsafeMutablePointer<os_unfair_lock>\n"
    "typealias SioLock = OSAllocatedUnfairLock<Void>\n"
    "typealias SioBuffer = ManagedBuffer<Void, os_unfair_lock>\n"
    "@_silgen_name(\"sio_queue_main\") func queueMain() -> DispatchQueue\n"
    "@_silgen_name(\"sio_queue_global\") func queueGlobal() -> DispatchQueue\n"
    "@_silgen_name(\"sio_queue_serial\") func queueSerial(_ label: String) -> DispatchQueue\n"
    "@_silgen_name(\"sio_queue_async\") func queueAsync(_ q: DispatchQueue, _ work: @escaping SioWork)\n"
    "@_silgen_name(\"sio_queue_sync\") func queueSync(_ q: DispatchQueue, _ work: SioWork)\n"
    "@_silgen_name(\"sio_queue_after\") func queueAfter(_ q: DispatchQueue, _ deadline: DispatchTime, _ work: @escaping SioWork)\n"
    "@_silgen_name(\"sio_group_create\") func groupCreate() -> DispatchGroup\n"
    "@_silgen_name(\"sio_group_enter\") func groupEnter(_ g: DispatchGroup)\n"
    "@_silgen_name(\"sio_group_leave\") func groupLeave(_ g: DispatchGroup)\n"
    "@_silgen_name(\"sio_group_async\") func groupAsync(_ g: DispatchGroup, _ q: DispatchQueue, _ work: @escaping SioWork)\n"
    "@_silgen_name(\"sio_group_notify\") func groupNotify(_ g: DispatchGroup, _ q: DispatchQueue, _ work: @escaping SioWork)\n"
    "@_silgen_name(\"sio_group_wait\") func groupWait(_ g: DispatchGroup, _ deadline: DispatchTime) -> Bool\n"
    "@_silgen_name(\"sio_lock_init\") func rawInit() -> os_unfair_lock\n"
    "@_silgen_name(\"sio_lock_acquire\") func rawAcquire(_ p: SioRawLock)\n"
    "@_silgen_name(\"sio_lock_try\") func rawTry(_ p: SioRawLock) -> Bool\n"
    "@_silgen_name(\"sio_lock_release\") func rawRelease(_ p: SioRawLock)\n"
    "@_silgen_name(\"sio_allocated_init\") func allocInit(_ type: SioBuffer.Type = SioBuffer.self) -> SioLock\n"
    "@_silgen_name(\"sio_allocated_acquire\") func allocAcquire(_ p: SioLock)\n"
    "@_silgen_name(\"sio_allocated_try\") func allocTry(_ p: SioLock) -> Bool\n"
    "@_silgen_name(\"sio_allocated_release\") func allocRelease(_ p: SioLock)\n";

static const char dispatch_tests[] =
    "private final class DispatchCounts: @unchecked Sendable {\n"
    "    let p = SioRawLock.allocate(capacity: 1)\n"
    "    let lock = allocInit()\n"
    "    var order = [Int]()\n"
    "    var raw = 0\n"
    "    var allocated = 0\n"
    "    init() { p.initialize(to: rawInit()) }\n"
    "    deinit { p.deinitialize(count: 1); p.deallocate() }\n"
    "}\n"
    "func testDispatch() {\n"
    "    precondition(queueMain() === DispatchQueue.main)\n"
    "    let global = queueGlobal()\n"
    "    precondition(global === DispatchQueue.global())\n"
    "    let label = \"serial.test.α.0123456789\"\n"
    "    let q = queueSerial(label)\n"
    "    precondition(q.label == label)\n"
    "    let c = DispatchCounts()\n"
    "    for n in 0..<32 {\n"
    "        queueAsync(q) {\n"
    "            dispatchPrecondition(condition: .onQueue(q))\n"
    "            c.order.append(n)\n"
    "        }\n"
    "    }\n"
    "    queueSync(q) {\n"
    "        dispatchPrecondition(condition: .onQueue(q))\n"
    "        precondition(c.order == Array(0..<32))\n"
    "    }\n"
    "    let g = groupCreate()\n"
    "    groupEnter(g)\n"
    "    let notified = DispatchSemaphore(value: 0)\n"
    "    groupNotify(g, q) {\n"
    "        dispatchPrecondition(condition: .onQueue(q))\n"
    "        notified.signal()\n"
    "    }\n"
    "    precondition(!groupWait(g, .now()) && notified.wait(timeout: .now()) == .timedOut)\n"
    "    let when = DispatchTime.now() + .milliseconds(2)\n"
    "    queueAfter(q, when) {\n"
    "        dispatchPrecondition(condition: .onQueue(q))\n"
    "        precondition(DispatchTime.now() >= when)\n"
    "        groupLeave(g)\n"
    "    }\n"
    "    precondition(groupWait(g, .now() + 1))\n"
    "    precondition(notified.wait(timeout: .now() + 1) == .success)\n"
    "\n"
    "    os_unfair_lock_lock(c.p)\n"
    "    c.lock.lock()\n"
    "    groupAsync(g, global) {\n"
    "        precondition(!rawTry(c.p))\n"
    "        precondition(!allocTry(c.lock))\n"
    "    }\n"
    "    precondition(groupWait(g, .now() + 1))\n"
    "    allocRelease(c.lock)\n"
    "    rawRelease(c.p)\n"
    "    precondition(rawTry(c.p))\n"
    "    os_unfair_lock_unlock(c.p)\n"
    "    precondition(allocTry(c.lock))\n"
    "    c.lock.unlock()\n"
    "    let native = SioLock()\n"
    "    allocAcquire(native)\n"
    "    native.unlock()\n"
    "    for _ in 0..<64 {\n"
    "        groupAsync(g, global) {\n"
    "            for _ in 0..<64 {\n"
    "                rawAcquire(c.p)\n"
    "                c.raw += 1\n"
    "                rawRelease(c.p)\n"
    "                allocAcquire(c.lock)\n"
    "                c.allocated += 1\n"
    "                allocRelease(c.lock)\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    precondition(groupWait(g, .now() + 1))\n"
    "    precondition(c.raw == 4096 && c.allocated == 4096)\n"
    "}\n";

/* Log tests. */
static const char log_declarations[] =
    "@_silgen_name(\"sio_logger_create\") func loggerCreate(_ s:String, _ c:String) -> Logger\n"
    "@_silgen_name(\"sio_logger_log\") func loggerLog(_ l:Logger, _ t:OSLogType, _ m:String)\n"
    "@_silgen_name(\"sio_logger_private\") func loggerPrivate(_ l:Logger, _ t:OSLogType, _ m:String)\n"
    "@_silgen_name(\"sio_log_default\") func logDefault() -> OSLog\n"
    "@_silgen_name(\"sio_log_disabled\") func logDisabled() -> OSLog\n"
    "@_silgen_name(\"sio_log_create\") func logCreate(_ s:String,_ c:String) -> OSLog\n"
    "@_silgen_name(\"sio_log_enabled\") func logEnabled(_ l:OSLog,_ t:OSLogType) -> Bool\n"
    "@_silgen_name(\"sio_log_message\") func logMessage(_ l:OSLog, _ t:OSLogType, _ m:String)\n"
    "@_silgen_name(\"sio_log_private\") func logPrivate(_ l:OSLog, _ t:OSLogType, _ m:String)\n"
    "@_silgen_name(\"sio_process_info\") func getProcess() -> ProcessInfo\n"
    "@_silgen_name(\"sio_process_name\") func getName(_ p:ProcessInfo) -> String\n"
    "@_silgen_name(\"sio_process_id\") func getPID(_ p:ProcessInfo) -> Int32\n"
    "@_silgen_name(\"sio_process_uptime\") func getUptime(_ p:ProcessInfo) -> Double\n"
    "@_silgen_name(\"sio_process_cpu_count\") func getCPU(_ p:ProcessInfo) -> Int\n"
    "@_silgen_name(\"sio_process_memory\") func getMemory(_ p:ProcessInfo) -> UInt64\n"
    "@_silgen_name(\"sio_process_environment\") func getEnvironment(_ p:ProcessInfo) -> [String:String]\n"
    "@_silgen_name(\"sio_environment_value\") func getValue(_ p:ProcessInfo,_ key:String) -> String?\n"
    "@_silgen_name(\"sio_process_arguments\") func getArguments(_ p:ProcessInfo) -> [String]\n"
    "@_silgen_name(\"sio_process_os_version\") func getOS(_ p:ProcessInfo) -> String\n";

static const char log_tests[] =
    "func testLog() {\n"
    "    let p = getProcess()\n"
    "    precondition(p === ProcessInfo.processInfo)\n"
    "    precondition(getName(p) == p.processName && getPID(p) == p.processIdentifier)\n"
    "    let before = p.systemUptime\n"
    "    let time = getUptime(p)\n"
    "    precondition(time >= before && time <= p.systemUptime)\n"
    "    precondition(getCPU(p) == p.processorCount && getMemory(p) == p.physicalMemory)\n"
    "    precondition(getArguments(p) == p.arguments && getOS(p) == p.operatingSystemVersionString)\n"
    "    let key = \"TEST_VALUE_\" + UUID().uuidString\n"
    "    precondition(getValue(p,key) == nil)\n"
    "    let text = \"synthetic-π-𝄞\"\n"
    "    precondition(setenv(key,text,1) == 0)\n"
    "    let saved = autoreleasepool { getEnvironment(p) }\n"
    "    let value = autoreleasepool { getValue(p,key) }\n"
    "    precondition(unsetenv(key) == 0)\n"
    "    precondition(saved[key] == text && value == text && getValue(p,key) == nil)\n"
    "    let subsystem = \"test.runtime\"\n"
    "    let category = String(repeating: \"unit-\",count:4)\n"
    "    let handle = logCreate(subsystem,category)\n"
    "    let logger = loggerCreate(subsystem,category)\n"
    "    testCapture(logger,handle)\n"
    "    withExtendedLifetime((handle,logger)) {\n"
    "        precondition(logDefault() === OSLog.default)\n"
    "        let off = logDisabled()\n"
    "        precondition(off === OSLog.disabled)\n"
    "        let quiet = Logger(off)\n"
    "        for level: OSLogType in [.debug, .info, .default, .error, .fault] {\n"
    "            precondition(logEnabled(handle,level) == handle.isEnabled(type:level))\n"
    "            precondition(!logEnabled(off,level))\n"
    "            logMessage(off,level,text)\n"
    "            logPrivate(off,level,text)\n"
    "            loggerLog(quiet,level,text)\n"
    "            loggerPrivate(quiet,level,text)\n"
    "        }\n"
    "    }\n"
    "}\n";

static const char capture_tests[] =
    "@_silgen_name(\"capture_logger_log\") func captureLog(_ l:Logger, _ t:OSLogType, _ m:String)\n"
    "@_silgen_name(\"capture_logger_private\") func capturePrivate(_ l:Logger, _ t:OSLogType, _ m:String)\n"
    "@_silgen_name(\"capture_log_message\") func captureMessage(_ l:OSLog, _ t:OSLogType, _ m:String)\n"
    "@_silgen_name(\"capture_log_private\") func captureSecret(_ l:OSLog, _ t:OSLogType, _ m:String)\n"
    "private let sample = \"synthetic-π-𝄞 %s %{private}@\"\n"
    "nonisolated(unsafe) private var captures = 0\n"
    "@_cdecl(\"capture_enabled\")\n"
    "func captureEnabled(_ log: UnsafeRawPointer, _ level: UInt8) -> Bool {\n"
    "    level == OSLogType.info.rawValue\n"
    "}\n"
    "@_cdecl(\"capture_write\")\n"
    "func captureWrite(_ image: UnsafeRawPointer, _ log: UnsafeRawPointer, _ level: UInt8,\n"
    "                  _ format: UnsafePointer<CChar>, _ bytes: UnsafeRawPointer, _ size: UInt32) {\n"
    "    let hidden = captures & 1 != 0\n"
    "    let logger = captures & 2 == 0\n"
    "    let expected = (hidden ? \"%{private}\" : \"%{public}\") + (logger ? \"s\" : \"@\")\n"
    "    precondition(String(cString: format) == expected && size == 12)\n"
    "    precondition(level == OSLogType.info.rawValue)\n"
    "    let packet = bytes.assumingMemoryBound(to: UInt8.self)\n"
    "    precondition(packet[0] == (hidden ? 3 : 2) && packet[1] == 1)\n"
    "    precondition(packet[2] == (logger ? 32 : 64) + (hidden ? 1 : 2) && packet[3] == 8)\n"
    "    let arg = bytes.loadUnaligned(fromByteOffset: 4, as: UnsafeRawPointer.self)\n"
    "    if logger {\n"
    "        precondition(String(cString: arg.assumingMemoryBound(to: CChar.self)) == sample)\n"
    "    } else {\n"
    "        precondition(Unmanaged<NSString>.fromOpaque(arg).takeUnretainedValue() as String == sample)\n"
    "    }\n"
    "    captures += 1\n"
    "}\n"
    "func testCapture(_ l: Logger, _ h: OSLog) {\n"
    "    for _ in 0..<128 {\n"
    "        for level: OSLogType in [.debug, .info] {\n"
    "            captureLog(l,level,sample)\n"
    "            capturePrivate(l,level,sample)\n"
    "            captureMessage(h,level,sample)\n"
    "            captureSecret(h,level,sample)\n"
    "        }\n"
    "    }\n"
    "    precondition(captures == 512)\n"
    "}\n";

/* Driver. */
/* Only this second test object sends log packets to a synchronous receiver.
 * The ordinary helper object keeps every system binding intact. */
static void emit_capture(void) {
    MeBuilder obj;
    me_init(&obj);
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(sio_emit(&obj, text, "_capture_logger_log", SIO_LOGGER_LOG));
    assert(sio_emit(&obj, text, "_capture_logger_private", SIO_LOGGER_PRIVATE));
    assert(sio_emit(&obj, text, "_capture_log_message", SIO_LOG_MESSAGE));
    assert(sio_emit(&obj, text, "_capture_log_private", SIO_LOG_PRIVATE));
    int enabled = me_find_sym(&obj, "_os_log_type_enabled");
    int write = me_find_sym(&obj, "__os_log_impl");
    int gate = me_undef(&obj, "_capture_enabled");
    int sink = me_undef(&obj, "_capture_write");
    assert(enabled >= 0 && write >= 0 && gate >= 0 && sink >= 0);
    unsigned gates = 0, sinks = 0;
    for (size_t i = 0; i < obj.secs[text].nrels; ++i) {
        struct relocation_info *r = &obj.secs[text].rels[i];
        if (r->r_type != ARM64_RELOC_BRANCH26 || !r->r_extern) continue;
        if (r->r_symbolnum == (unsigned)enabled) {
            r->r_symbolnum = (unsigned)gate;
            ++gates;
        } else if (r->r_symbolnum == (unsigned)write) {
            r->r_symbolnum = (unsigned)sink;
            ++sinks;
        }
    }
    assert(gates == 4 && sinks == 4);
    assert(me_write_obj(&obj, "Capture.o", 0x000e0000, 0x001b0000));
    me_free(&obj);
}

static void test_preflight(void) {
    MeBuilder obj;
    me_init(&obj);
    int text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    me_def_here(&obj, "_sio_process_os_version", text, true, false, false);
    assert(!sio_emit_all(&obj, text, "_sio_"));
    assert(!obj.secs[text].len && obj.nsyms == 1);
    int empty = me_sec(&obj, "__DATA", "__bss", 3, S_ZEROFILL);
    assert(!sio_emit_all(&obj, empty, "_sio_"));
    assert(!sio_emit(&obj, empty, "_sio_file_default", SIO_FILE_DEFAULT));
    assert(!obj.secs[empty].len && obj.nsyms == 1);
    me_free(&obj);

    me_init(&obj);
    text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    for (unsigned i = 1; i < ME_MAX_SECS - 1; ++i) {
        char label[16];
        snprintf(label, sizeof(label), "__data%u", i);
        assert(me_sec(&obj, "__DATA", label, 3, S_REGULAR) == (int)i);
    }
    assert(!sio_emit_all(&obj, text, "_sio_"));
    assert(!obj.secs[text].len && !obj.nsyms && me_ok(&obj));
    assert(sio_emit(&obj, text, "_first_observer", SIO_NOTIFICATION_ADD));
    assert(sio_emit(&obj, text, "_next_observer", SIO_NOTIFICATION_ADD));
    assert(!sio_emit(&obj, text, "_missing_format", SIO_LOG_MESSAGE));
    assert(me_ok(&obj) && me_find_sym(&obj, "_missing_format") < 0);
    me_free(&obj);

    me_init(&obj);
    text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR);
    me_sec(&obj, "__DATA", "__const", 3, S_ZEROFILL);
    me_sec(&obj, "__TEXT", "__oslogstring", 0, S_REGULAR);
    assert(!sio_emit(&obj, text, "_bad_block", SIO_NOTIFICATION_ADD));
    assert(!sio_emit(&obj, text, "_bad_format", SIO_LOGGER_PRIVATE));
    assert(!sio_emit_all(&obj, text, "_sio_"));
    assert(!obj.secs[text].len && !obj.nsyms && me_ok(&obj));
    me_free(&obj);
}

/* Compile this file with compiler/system_io_emit.c, then run on arm64.
 * --emit-only leaves the object and Swift client in the build directory. */
int main(int argc, char **argv) {
    test_preflight();
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "system_io.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder obj;
    me_init(&obj);
    obj.subsections_via_symbols = true;
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(!sio_emit(NULL, text, "_bad", SIO_FILE_DEFAULT));
    assert(!sio_emit(&obj, -1, "_bad", SIO_FILE_DEFAULT));
    assert(!sio_emit(&obj, text, "_bad", SIO_COUNT));
    assert(!sio_emit(&obj, text, "", SIO_FILE_DEFAULT));
    assert(!sio_name((SioOp)-1) && !sio_name(SIO_COUNT));
    assert(!obj.secs[text].len && !obj.nsyms);
    me_undef(&obj, "_sio_file_default");
    assert(sio_emit_all(&obj, text, "_sio_"));
    size_t size = obj.secs[text].len;
    assert(size && !sio_emit_all(&obj, text, "_sio_"));
    assert(!sio_emit(&obj, text, "_sio_file_default", SIO_FILE_DEFAULT));
    assert(obj.secs[text].len == size);
    for (int op = 0; op < SIO_COUNT; ++op) {
        char name[128];
        int n = snprintf(name, sizeof(name), "_sio_%s", sio_name((SioOp)op));
        assert(n > 0 && (size_t)n < sizeof(name));
        int idx = me_find_sym(&obj, name);
        assert(idx >= 0 && obj.syms[idx].is_ext && obj.syms[idx].sec_idx == text);
        assert(obj.syms[idx].sec_off < size && !(obj.syms[idx].sec_off & 3));
    }
    assert(me_write_obj(&obj, "Helpers.o", 0x000e0000, 0x001b0000));
    me_free(&obj);
    emit_capture();
    FILE *f = fopen("Client.swift", "w");
    assert(f && fputs("import Foundation\nimport Dispatch\nimport os\n", f) >= 0);
    const char *parts[] = {
        file_tests, defaults_tests, notification_tests, dispatch_declarations,
        dispatch_tests, log_declarations, log_tests, capture_tests
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        assert(fputs(parts[i], f) >= 0 && fputc('\n', f) != EOF);
    }
    assert(fputs("@main struct Client {\n"
                 "    static func main() throws {\n"
                 "        try autoreleasepool {\n"
                 "            testLog()\n"
                 "            try testFile()\n"
                 "            testDefaults()\n"
                 "            testNotification()\n"
                 "            testDispatch()\n"
                 "        }\n"
                 "        print(\"system_io differential tests passed\")\n"
                 "    }\n"
                 "}\n", f) >= 0 && fclose(f) == 0);
    printf("emitted %d native helpers (%zu bytes)\n", SIO_COUNT, size);
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                  "Client.swift Helpers.o Capture.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Helpers.o") && !remove("Capture.o") &&
           !remove("Client.swift") && !remove("client"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
