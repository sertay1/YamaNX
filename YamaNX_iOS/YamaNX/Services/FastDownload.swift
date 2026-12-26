import Foundation

struct DownloadError: LocalizedError {
    let text: String
    var cancelled = false
    var errorDescription: String? { text }
}

/// Dosyayı aynı anda 4 bağlantıyla parça parça indirir. Bağlantı kopunca bekleyip sürer; uygulama kapansa bile
/// sonraki denemede kaldığı yerden devam eder. Sunucu parçalı indirmeyi desteklemiyorsa tek bağlantı kullanır.
/// Arka plandaki bir iş parçacığından çağrılmalı.
final class FastDownload {
    private struct State: Codable {
        var url: String
        var total: Int64
        var piece: Int64
        var tag: String
        var done: Set<Int>

        var count: Int { Int((total + piece - 1) / piece) }
        func size(_ i: Int) -> Int64 { min(piece, total - Int64(i) * piece) }
    }

    private enum Outcome { case ok, retry, changed, notFound(Int), disk }

    private static let pieceSize: Int64 = 4 * 1024 * 1024
    private let url: URL
    private let folder: URL
    private let connections: Int
    private let giveUp: TimeInterval
    private let cancelled: () -> Bool
    private let progress: (Int64, Int64, Double, Bool) -> Void   // inen, toplam (0: bilinmiyor), bayt/sn, bekliyor mu

    private let lock = NSLock()
    private var state: State!
    private var busy = Set<Int>()
    private var running: [Int: URLSessionTask] = [:]
    private var stop = false
    private var failure: Outcome?
    private var live: Int
    private var lastData = Date()
    private var lastBytes: Int64 = 0
    private var fastestPiece = TimeInterval.infinity
    private var marks: [(Date, Int64)] = []

    private var dataFile: URL { folder.appendingPathComponent("yama.zip") }
    private var stateFile: URL { folder.appendingPathComponent("durum.json") }

    init(url: URL, folder: URL, connections: Int = 4, giveUp: TimeInterval = 60,
         cancelled: @escaping () -> Bool, progress: @escaping (Int64, Int64, Double, Bool) -> Void) {
        self.url = url
        self.folder = folder
        self.connections = connections
        self.live = connections
        self.giveUp = giveUp
        self.cancelled = cancelled
        self.progress = progress
    }

    static func clear(_ folder: URL) { try? FileManager.default.removeItem(at: folder) }

    private static func newSession() -> URLSession {
        let c = URLSessionConfiguration.ephemeral
        c.timeoutIntervalForRequest = 15
        c.requestCachePolicy = .reloadIgnoringLocalCacheData
        c.urlCache = nil
        return URLSession(configuration: c)
    }

    private func locked<T>(_ work: () throws -> T) rethrows -> T {
        lock.lock()
        defer { lock.unlock() }
        return try work()
    }

    private func check() throws {
        if cancelled() { throw DownloadError(text: "Kurulum iptal edildi.", cancelled: true) }
    }

    func run() throws -> URL {
        for _ in 0..<3 {
            guard let info = try probe() else { return try single() }
            locked { stop = false; failure = nil; busy = []; running = [:]; live = connections }
            marks = []
            switch try ranged(info.total, info.tag) {
            case .ok: return dataFile
            case .changed: FastDownload.clear(folder)
            case .notFound(let code): throw DownloadError(text: "Yama sunucuda bulunamadı (HTTP \(code)).")
            case .disk, .retry: throw DownloadError(text: "Depolamaya yazılamadı. Yer dolmuş olabilir.")
            }
        }
        throw DownloadError(text: "Dosya sunucuda değişiyor. Biraz sonra tekrar dene.")
    }

    // MARK: - Sunucuya sorma

    /// Tek istek yapar, bitene ya da durdurulana kadar bekler
    private func fetch(_ session: URLSession, _ request: URLRequest, piece: Int? = nil, limit: () -> TimeInterval = { .infinity }) -> (Data, HTTPURLResponse)? {
        final class Box { var data: Data?; var response: HTTPURLResponse? }
        let box = Box()
        let done = DispatchSemaphore(value: 0)
        let task = session.dataTask(with: request) { data, response, error in
            if error == nil { box.data = data; box.response = response as? HTTPURLResponse }
            done.signal()
        }
        if let piece = piece { locked { running[piece] = task } }
        let started = Date()
        task.resume()
        while done.wait(timeout: .now() + 0.1) == .timedOut {
            let halt = piece == nil ? cancelled() : locked { stop }
            if halt || Date().timeIntervalSince(started) > limit() { task.cancel() }
        }
        if let piece = piece { locked { running[piece] = nil } }
        guard let data = box.data, let response = box.response else { return nil }
        return (data, response)
    }

    private func probe() throws -> (total: Int64, tag: String)? {
        let session = FastDownload.newSession()
        defer { session.invalidateAndCancel() }
        let started = Date()
        var wait = 1.0
        while true {
            try check()
            var request = URLRequest(url: url)
            request.setValue("bytes=0-0", forHTTPHeaderField: "Range")
            request.setValue("identity", forHTTPHeaderField: "Accept-Encoding")
            // Parçalı indirmeyi desteklemeyen sunucu bütün dosyayı yollamaya kalkar; o durumda beklemeden tek bağlantıya geç
            if let (_, response) = fetch(session, request, limit: { 20 }) {
                let code = response.statusCode
                if code == 206 {
                    let total = (response.value(forHTTPHeaderField: "Content-Range") ?? "").split(separator: "/").last.flatMap { Int64($0) } ?? 0
                    let etag = response.value(forHTTPHeaderField: "ETag") ?? ""
                    let tag = !etag.isEmpty && !etag.hasPrefix("W/") ? etag : (response.value(forHTTPHeaderField: "Last-Modified") ?? "")
                    return total > 0 && !tag.isEmpty ? (total, tag) : nil
                }
                if code == 200 { return nil }
                if code < 500 && code != 408 && code != 429 { throw DownloadError(text: "Yama sunucuda bulunamadı (HTTP \(code)).") }
            } else if Date().timeIntervalSince(started) > 19 && wait < 2 {
                return nil
            }
            try check()
            if Date().timeIntervalSince(started) > giveUp {
                throw DownloadError(text: "Sunucuya bağlanılamadı. İnternetini kontrol edip tekrar dene.")
            }
            progress(0, 0, 0, true)
            Thread.sleep(forTimeInterval: wait)
            wait = min(wait * 2, 8)
        }
    }

    // MARK: - Parçalı indirme

    private func loadState() -> State? {
        guard let raw = try? Data(contentsOf: stateFile),
              let s = try? JSONDecoder().decode(State.self, from: raw),
              s.url == url.absoluteString, s.total > 0, s.piece > 0, !s.tag.isEmpty,
              s.done.allSatisfy({ $0 >= 0 && $0 < s.count }),
              let size = (try? FileManager.default.attributesOfItem(atPath: dataFile.path))?[.size] as? NSNumber,
              size.int64Value == s.total else { return nil }
        return s
    }

    private func save(_ handle: FileHandle) -> Bool {
        do {
            try handle.synchronize()      // Önce veri, sonra durum
            try JSONEncoder().encode(locked { state! }).write(to: stateFile, options: .atomic)
            return true
        } catch {
            return false
        }
    }

    private func ranged(_ total: Int64, _ tag: String) throws -> Outcome {
        if let old = loadState(), old.total == total, old.tag == tag {
            state = old
        } else {
            FastDownload.clear(folder)
            let free = (try? URL(fileURLWithPath: NSHomeDirectory())
                .resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey]))?.volumeAvailableCapacityForImportantUsage ?? 0
            if free > 0 && free < total + 16 * 1024 * 1024 { throw DownloadError(text: "Depolamada yeterli boş alan yok.") }
            do {
                try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
                try Data().write(to: dataFile)
                let h = try FileHandle(forWritingTo: dataFile)
                try h.truncate(atOffset: UInt64(total))
                try h.close()
            } catch { return .disk }
            state = State(url: url.absoluteString, total: total, piece: FastDownload.pieceSize, tag: tag, done: [])
        }
        guard let handle = try? FileHandle(forWritingTo: dataFile) else { return .disk }
        defer { try? handle.close() }

        lastData = Date()
        lastBytes = 0
        let group = DispatchGroup()
        for number in 0..<connections {
            group.enter()
            let thread = Thread { [self] in
                worker(number, handle)
                group.leave()
            }
            thread.qualityOfService = .userInitiated
            thread.start()
        }

        var problem: Error?
        var saved = Date()
        while true {
            let now: (finished: Bool, stop: Bool, bytes: Int64) = locked {
                let done = state.done.reduce(Int64(0)) { $0 + state.size($1) }
                let partial = running.reduce(Int64(0)) { $0 + min($1.value.countOfBytesReceived, state.size($1.key)) }
                return (state.done.count == state.count, stop, done + partial)
            }
            if now.finished || now.stop { break }
            if now.bytes != lastBytes { lastBytes = now.bytes; lastData = Date() }
            report(now.bytes, total)
            if cancelled() { problem = DownloadError(text: "Kurulum iptal edildi.", cancelled: true); break }
            if Date().timeIntervalSince(lastData) > giveUp {
                problem = DownloadError(text: "Bağlantı koptu. Tekrar denersen kaldığı yerden sürer.")
                break
            }
            if Date().timeIntervalSince(saved) > 3 {
                if !save(handle) { locked { failure = .disk }; break }
                saved = Date()
            }
            Thread.sleep(forTimeInterval: 0.1)
        }
        let finished = locked { () -> Bool in
            stop = true
            running.values.forEach { $0.cancel() }
            return state.done.count == state.count
        }
        group.wait()
        let stored = save(handle)
        if let problem = problem { throw problem }
        if let failure = locked({ failure }) { return failure }
        return finished && stored ? .ok : .disk
    }

    private func report(_ done: Int64, _ total: Int64) {
        let now = Date()
        marks.append((now, done))
        while marks.count > 2, now.timeIntervalSince(marks[0].0) > 5 { marks.removeFirst() }
        let span = now.timeIntervalSince(marks[0].0)
        let speed = span > 0.5 ? max(0, Double(done - marks[0].1) / span) : 0
        progress(done, total, speed, now.timeIntervalSince(lastData) > 3)
    }

    private func worker(_ number: Int, _ handle: FileHandle) {
        let session = FastDownload.newSession()   // Her işçi kendi bağlantısını kullanır
        defer { session.invalidateAndCancel() }
        var wait = 1.0
        var slowTries: [Int: Int] = [:]
        while true {
            let next: (over: Bool, piece: Int?) = locked {
                if stop || state.done.count == state.count { return (true, nil) }
                if number >= live { return (false, nil) }
                let i = (0..<state.count).first { !state.done.contains($0) && !busy.contains($0) }
                if let i = i { busy.insert(i) }
                return (false, i)
            }
            if next.over { return }
            guard let i = next.piece else { Thread.sleep(forTimeInterval: 0.2); continue }

            let patient = (slowTries[i] ?? 0) >= 3    // Hep yavaşsa ağ yavaştır, bekle
            let began = Date()
            let outcome = autoreleasepool { download(i, session, handle, patient: patient) }
            locked { _ = busy.remove(i) }
            switch outcome {
            case .ok:
                wait = 1
                locked { fastestPiece = min(fastestPiece, Date().timeIntervalSince(began)) }
            case .retry:
                slowTries[i, default: 0] += 1
                let end = Date().addingTimeInterval(wait)
                while Date() < end && !locked({ stop }) { Thread.sleep(forTimeInterval: 0.05) }
                wait = min(wait * 2, 10)
            default:
                locked { if failure == nil { failure = outcome }; stop = true }
                return
            }
        }
    }

    private func download(_ i: Int, _ session: URLSession, _ handle: FileHandle, patient: Bool) -> Outcome {
        let plan: (start: Int64, size: Int64, tag: String, total: Int64) = locked { (Int64(i) * state.piece, state.size(i), state.tag, state.total) }
        let range = "\(plan.start)-\(plan.start + plan.size - 1)"
        var request = URLRequest(url: url)
        request.setValue("bytes=\(range)", forHTTPHeaderField: "Range")
        request.setValue(plan.tag, forHTTPHeaderField: "If-Range")
        request.setValue("identity", forHTTPHeaderField: "Accept-Encoding")
        // Diğerlerinden çok geride kalan bağlantıyı bırak, yenisiyle sürsün
        let limit: () -> TimeInterval = { [self] in patient ? .infinity : max(20, locked { fastestPiece } * 8) }
        guard let (data, response) = fetch(session, request, piece: i, limit: limit) else { return .retry }
        switch response.statusCode {
        case 206: break
        case 200, 412, 416: return .changed
        case 403, 404, 410: return .notFound(response.statusCode)
        case 429, 503:
            locked { live = max(1, live - 1) }
            return .retry
        default: return .retry
        }
        guard response.value(forHTTPHeaderField: "Content-Range") == "bytes \(range)/\(plan.total)" else { return .changed }
        guard Int64(data.count) == plan.size else { return .retry }
        do {
            try locked {
                try handle.seek(toOffset: UInt64(plan.start))
                try handle.write(contentsOf: data)
                state.done.insert(i)
            }
            return .ok
        } catch {
            return .disk
        }
    }

    // MARK: - Tek bağlantı

    private func single() throws -> URL {
        let session = FastDownload.newSession()
        defer { session.invalidateAndCancel() }
        FastDownload.clear(folder)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let target = dataFile
        for attempt in 1...3 {
            final class Box { var code = 0; var moved = false }
            let box = Box()
            let done = DispatchSemaphore(value: 0)
            let task = session.downloadTask(with: url) { file, response, error in
                box.code = (response as? HTTPURLResponse)?.statusCode ?? 0
                if error == nil, box.code == 200, let file = file {
                    try? FileManager.default.removeItem(at: target)
                    box.moved = (try? FileManager.default.moveItem(at: file, to: target)) != nil
                }
                done.signal()
            }
            marks = []
            lastData = Date()
            lastBytes = 0
            task.resume()
            while done.wait(timeout: .now() + 0.1) == .timedOut {
                if cancelled() { task.cancel() }
                if task.countOfBytesReceived != lastBytes { lastBytes = task.countOfBytesReceived; lastData = Date() }
                report(lastBytes, max(0, task.countOfBytesExpectedToReceive))
            }
            try check()
            if box.moved { return target }
            if box.code >= 400 && box.code < 500 { throw DownloadError(text: "Yama sunucuda bulunamadı (HTTP \(box.code)).") }
            if attempt < 3 { Thread.sleep(forTimeInterval: 2) }
        }
        throw DownloadError(text: "Bağlantı koptu. Lütfen tekrar dene.")
    }
}
