// iPhone uygulamasının kablo ve indirme kodunu Mac'te sınar. GitHub derlemesinde çalışır, uygulamaya girmez.
import Foundation

var failed = 0
func check(_ name: String, _ ok: Bool, _ detail: Any = "") {
    print(ok ? "OK  " : "HATA", name, ok ? "" : "\(detail)")
    if !ok {
        failed += 1
        print("::error::\(name): \(detail)")      // GitHub'da derleme sayfasında görünür
    }
    fflush(stdout)
}

// MARK: - Kablo

/// Switch'in protokol davranışını taklit eder
final class FakeSwitch: CableTransport {
    var received = Data(), meta = "", size = 0, next: UInt32 = 0, state: UInt32 = 0, polls = 0, cancelled = false, largest = 0
    var badCrc = 0, refuse: UInt32 = 0, installFails = false, dropAt: UInt32?
    func command(_ op: UInt16, _ params: [UInt32], _ data: Data?) throws -> (code: UInt16, params: [UInt32]) {
        switch op {
        case CableOp.hello: return (0x2001, [0x3158_4E59, 1, 4 << 20, 0, 0])
        case CableOp.begin:
            if refuse != 0 { return (0xA104, [refuse]) }
            meta = String(decoding: data!, as: UTF8.self)
            size = Int(meta.components(separatedBy: "size=")[1].components(separatedBy: "\n")[0])!
            return (0x2001, [])
        case CableOp.block:
            let d = data!
            if let dropAt = dropAt, params[0] == dropAt { throw CableError.link("koptu") }
            if badCrc > 0 { badCrc -= 1; return (0xA101, []) }
            guard params[0] == next, CableChecksum.crc32(d) == params[1], d.count % 512 != 0, (d.count + 12) % 512 != 0 else { return (0xA102, []) }
            largest = max(largest, d.count); received.append(d); next += 1
            return (0x2001, [])
        case CableOp.finish:
            guard params[0] == next, received.count == size else { return (0xA104, [5]) }
            state = 2
            return (0x2001, [])
        case CableOp.cancel: cancelled = true; return (0x2001, [])
        default:
            polls += 1
            if polls == 3 { state = installFails ? 4 : 3 }
            return (0x2001, [state, UInt32(polls * 30), installFails ? 6 : 0])
        }
    }
}

let tmp = FileManager.default.temporaryDirectory.appendingPathComponent("yamanx-test-\(ProcessInfo.processInfo.processIdentifier)")
try FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)

func send(_ s: FakeSwitch, _ data: Data, cancel: () -> Bool = { false }) -> String {
    let file = tmp.appendingPathComponent("a.zip")
    try! data.write(to: file)
    do {
        try CableClient(s).sendPatch(titleId: "0100AAAAAAAA0000", name: "Örnek\n Oyun", file: file, cancelled: cancel, onSent: { _, _ in }, onInstall: { _ in })
        return "tamam"
    } catch CableError.refused(let text, _) { return text } catch CableError.cancelled { return "iptal" } catch { return "baglanti" }
}
func random(_ n: Int) -> Data { var r = SystemRandomNumberGenerator(); return Data((0..<n).map { _ in UInt8.random(in: 0...255, using: &r) }) }

check("saglama toplami", CableChecksum.crc32(Data("123456789".utf8)) == 0xCBF4_3926)
check("komut kabi", [UInt8](CableContainer.command(0x9E03, id: 7, params: [1, 0xAABBCCDD])) == [20, 0, 0, 0, 1, 0, 3, 0x9E, 7, 0, 0, 0, 1, 0, 0, 0, 0xDD, 0xCC, 0xBB, 0xAA])
let reply = Data([16, 0, 0, 0, 3, 0, 1, 0x20, 9, 0, 0, 0, 5, 0, 0, 0])
for (i, parts) in [[reply, Data()], [Data(), reply], [Data([1, 2]), (Data([0]) + reply).dropFirst()]].enumerated() {
    let r = CableContainer.response(in: parts)
    check("yanit okuma \(i + 1)", r?.code == 0x2001 && r?.params == [5], r as Any)
}
check("bozuk yanit", CableContainer.response(in: [Data([99, 0, 0, 0, 3, 0, 1, 0x20, 9, 0, 0, 0])]) == nil)
let big = random(3_300_123)
for n in [1, 500, 512, 1012, 1 << 20, (1 << 20) - 12, 3_300_123] {
    let s = FakeSwitch(), d = Data(big.prefix(n)), r = send(s, d)
    check("gonderme \(n) bayt", r == "tamam" && s.received == d && s.largest <= 1 << 20, (r, s.received.count))
}
do { let s = FakeSwitch(); s.badCrc = 3; check("bozulan blok yeniden", send(s, big) == "tamam" && s.received == big) }
do { let s = FakeSwitch(); s.badCrc = 4; check("surekli bozuk", send(s, big) == "baglanti") }
do { let s = FakeSwitch(); s.refuse = 2; check("yer yok", send(s, big) == CableClient.reasonText(2)) }
do { let s = FakeSwitch(); s.installFails = true; check("kurulum hatasi", send(s, big) == CableClient.reasonText(6)) }
do { let s = FakeSwitch(); s.dropAt = 1; check("kopma", send(s, big) == "baglanti") }
do { let s = FakeSwitch(); check("iptal", send(s, big, cancel: { s.next == 2 }) == "iptal" && s.cancelled) }
do { let s = FakeSwitch(); _ = send(s, Data("x".utf8)); check("yama bilgisi tek satir ad", s.meta.contains("name=Örnek Oyun\n"), s.meta) }

// MARK: - İndirme (sunucu.py ile)

if CommandLine.arguments.count > 1 {
    let base = CommandLine.arguments[1]
    let expected = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[2]))
    final class Amount { var bytes: Int64 = 0 }
    let amount = Amount()
    func get(_ path: String, _ folder: String, cancel: @escaping () -> Bool = { false }) -> String {
        amount.bytes = 0
        do {
            let f = try FastDownload(url: URL(string: base + path)!, folder: tmp.appendingPathComponent(folder), giveUp: 30, cancelled: cancel) { done, _, _, _ in amount.bytes = done }.run()
            return try Data(contentsOf: f) == expected ? "tamam" : "ICERIK FARKLI"
        } catch { return error.localizedDescription }
    }
    func served() -> Int { Int(String(decoding: try! Data(contentsOf: URL(string: base + "/sayac")!), as: UTF8.self))! }
    for (path, name) in [("/duz", "4 baglanti"), ("/kopuk", "sik kopan baglanti"), ("/mesgul", "mesgul sunucu"), ("/tek", "parcali desteklemeyen sunucu"), ("/etiketsiz", "etiketsiz sunucu")] {
        let r = get(path, name); check("indirme: \(name)", r == "tamam", r)
    }
    let missing = get("/yok", "yok"); check("indirme: yok", missing.contains("bulunamadı"), missing)
    // 4 bağlantının yarım parçaları en çok 16 MB eder; 20 MB'ta en az bir parça bitmiştir
    let r = get("/yavas", "yarim", cancel: { amount.bytes > 20 << 20 })
    Thread.sleep(forTimeInterval: 1)
    let before = served(), again = get("/yavas", "yarim"), extra = served() - before
    check("indirme: kaldigi yerden", r.contains("iptal") && again == "tamam" && extra < expected.count, (r, again, extra))
    let r2 = get("/degisen", "yarim2"); check("indirme: dosya degisirse bastan", r2 == "tamam", r2)
    let off = Date(); let r3 = (try? FastDownload(url: URL(string: "http://127.0.0.1:9/x")!, folder: tmp.appendingPathComponent("k"), giveUp: 3, cancelled: { false }) { _, _, _, _ in }.run()) == nil
    check("indirme: sunucu kapali", r3 && Date().timeIntervalSince(off) < 15, (r3, Date().timeIntervalSince(off)))
}
try? FileManager.default.removeItem(at: tmp)
print("hata sayisi", failed)
exit(failed == 0 ? 0 : 1)
