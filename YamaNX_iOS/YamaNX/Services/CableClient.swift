import Foundation

// YamaNX kablo protokolü (gönderen taraf). Mesajların Switch tarafı: source/cable_protocol.hpp
// Apple'a özgü bir şey içermez; YamaNX_iOS/Testler ile Mac'te sınanır.

enum CableError: LocalizedError {
    case link(String)              // Bağlantı sorunu: kablo yeniden takılınca denenebilir
    case refused(String, UInt32)   // Switch'in kesin cevabı: yeniden denemek sonucu değiştirmez
    case cancelled

    var errorDescription: String? {
        switch self {
        case .link(let text): return text
        case .refused(let text, _): return text
        case .cancelled: return "Kurulum iptal edildi."
        }
    }
}

protocol CableTransport: AnyObject {
    /// Tek bir komut gönderir ve Switch'in yanıtını bekler
    func command(_ op: UInt16, _ params: [UInt32], _ data: Data?) throws -> (code: UInt16, params: [UInt32])
}

enum CableOp {
    static let hello: UInt16 = 0x9E01
    static let begin: UInt16 = 0x9E02
    static let block: UInt16 = 0x9E03
    static let finish: UInt16 = 0x9E04
    static let cancel: UInt16 = 0x9E05
    static let status: UInt16 = 0x9E06
}

enum CableContainer {
    static func command(_ op: UInt16, id: UInt32, params: [UInt32]) -> Data {
        var out = Data()
        append(UInt32(12 + params.count * 4), to: &out)
        append(UInt16(1), to: &out)
        append(op, to: &out)
        append(id, to: &out)
        for p in params { append(p, to: &out) }
        return out
    }

    /// Yanıtı içeren parçayı bulur. Apple'ın verdiği sıraya güvenilmez
    static func response(in parts: [Data]) -> (code: UInt16, params: [UInt32])? {
        for part in parts {
            let bytes = [UInt8](part)
            guard bytes.count >= 12 else { continue }
            let length = Int(u32(bytes, 0))
            guard u16(bytes, 4) == 3, length >= 12, length <= bytes.count else { continue }
            let count = (length - 12) / 4
            return (u16(bytes, 6), (0..<count).map { u32(bytes, 12 + $0 * 4) })
        }
        return nil
    }

    private static func append<T: FixedWidthInteger>(_ value: T, to out: inout Data) {
        withUnsafeBytes(of: value.littleEndian) { out.append(contentsOf: $0) }
    }

    private static func u16(_ b: [UInt8], _ at: Int) -> UInt16 {
        UInt16(b[at]) | (UInt16(b[at + 1]) << 8)
    }

    private static func u32(_ b: [UInt8], _ at: Int) -> UInt32 {
        UInt32(u16(b, at)) | (UInt32(u16(b, at + 2)) << 16)
    }
}

enum CableChecksum {
    private static let table: [UInt32] = (0..<256).map { i -> UInt32 in
        var c = UInt32(i)
        for _ in 0..<8 { c = (c & 1) != 0 ? 0xEDB8_8320 ^ (c >> 1) : c >> 1 }
        return c
    }

    static func crc32(_ data: Data) -> UInt32 {
        var c: UInt32 = 0xFFFF_FFFF
        table.withUnsafeBufferPointer { t in
            data.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
                for byte in raw { c = t[Int((c ^ UInt32(byte)) & 0xFF)] ^ (c >> 8) }
            }
        }
        return ~c
    }
}

final class CableClient {
    static let okCode: UInt16 = 0x2001
    static let badCrc: UInt16 = 0xA101
    static let refusedCode: UInt16 = 0xA104
    static let reasonInstall: UInt32 = 6
    private static let magic: UInt32 = 0x3158_4E59
    private static let stateInstalling: UInt32 = 2
    private static let stateDone: UInt32 = 3

    private let transport: CableTransport
    private let largestBlock: Int

    // Veri Apple'ın hizmetine kopyalandığı için blok 1 MB'ta tutulur
    init(_ transport: CableTransport, largestBlock: Int = 1024 * 1024) {
        self.transport = transport
        self.largestBlock = largestBlock
    }

    static func reasonText(_ reason: UInt32) -> String {
        switch reason {
        case 1: return "Switch yama bilgisini kabul etmedi"
        case 2: return "Switch'in SD kartında yeterli boş alan yok"
        case 3: return "Switch'in SD kartına yazılamadı"
        case 4: return "Switch başka bir yamayla meşgul"
        case 5: return "Dosya Switch'e eksik ulaştı"
        case 6: return "Yama kurulamadı. Sebebi Switch ekranında yazıyor"
        case 7: return "Switch'te iptal edildi"
        default: return "Switch yamayı kabul etmedi"
        }
    }

    /// USB'de paket boyuna tam bölünen aktarımın bittiği belirsiz kalabilir; o boylardan kaçın
    static func safeLength(_ n: Int) -> Int {
        var n = n
        while n > 1 && (n % 512 == 0 || (n + 12) % 512 == 0) { n -= 1 }
        return n
    }

    private func check(_ answer: (code: UInt16, params: [UInt32]), _ what: String) throws {
        if answer.code == CableClient.refusedCode {
            let reason = answer.params.first ?? 0
            throw CableError.refused(CableClient.reasonText(reason), reason)
        }
        if answer.code != CableClient.okCode {
            throw CableError.link("\(what) (0x\(String(answer.code, radix: 16, uppercase: true)))")
        }
    }

    /// Yamayı gönderir ve Switch kurana kadar bekler
    func sendPatch(
        titleId: String,
        name: String,
        file: URL,
        cancelled: () -> Bool,
        onSent: (Int64, Int64) -> Void,
        onInstall: (Int) -> Void
    ) throws {
        let hello = try transport.command(CableOp.hello, [1], nil)
        guard hello.code == CableClient.okCode, hello.params.count >= 3, hello.params[0] == CableClient.magic else {
            throw CableError.link("Karşıdaki cihaz YamaNX değil")
        }
        let blockSize = CableClient.safeLength(min(Int(hello.params[2]), largestBlock))

        let handle = try FileHandle(forReadingFrom: file)
        defer { try? handle.close() }
        let total = Int64(try handle.seekToEnd())
        try handle.seek(toOffset: 0)

        let oneLine = name.split(whereSeparator: { $0.isWhitespace }).joined(separator: " ")
        var meta = Data("title_id=\(titleId)\nname=\(oneLine)\nsize=\(total)\n".utf8)
        while CableClient.safeLength(meta.count) != meta.count { meta.append(10) }
        try check(try transport.command(CableOp.begin, [], meta), "Switch aktarımı kabul etmedi")

        var index: UInt32 = 0
        var sent: Int64 = 0
        var rest = Data()
        while true {
            if cancelled() {
                _ = try? transport.command(CableOp.cancel, [], nil)
                throw CableError.cancelled
            }
            let finished: Bool = try autoreleasepool {
                var chunk = rest
                if let more = try handle.read(upToCount: blockSize - rest.count) { chunk.append(more) }
                if chunk.isEmpty { return true }
                let size = CableClient.safeLength(chunk.count)
                rest = Data(chunk.suffix(chunk.count - size))
                let block = Data(chunk.prefix(size))
                let crc = CableChecksum.crc32(block)
                var answer = try transport.command(CableOp.block, [index, crc], block)
                var tries = 1
                while answer.code == CableClient.badCrc && tries < 4 {
                    answer = try transport.command(CableOp.block, [index, crc], block)
                    tries += 1
                }
                try check(answer, "Blok gönderilemedi")
                index += 1
                sent += Int64(size)
                return false
            }
            if finished { break }
            onSent(sent, total)
        }
        try check(try transport.command(CableOp.finish, [index], nil), "Switch aktarımı tamamlayamadı")

        var asked = false
        while true {
            if !asked && cancelled() {
                asked = true   // Kurulum bitmek üzereyse yine de tamamlanabilir; sonucu Switch söyler
                _ = try? transport.command(CableOp.cancel, [], nil)
            }
            guard let answer = try? transport.command(CableOp.status, [], nil),
                  answer.code == CableClient.okCode, answer.params.count >= 3 else {
                throw CableError.refused("Yama gönderildi ama kablo bağlantısı koptu. Sonuç Switch ekranında yazıyor", 0)
            }
            if answer.params[0] == CableClient.stateDone { return }
            if answer.params[0] != CableClient.stateInstalling {
                if asked { throw CableError.cancelled }
                throw CableError.refused(CableClient.reasonText(answer.params[2]), answer.params[2])
            }
            onInstall(Int(answer.params[1]))
            Thread.sleep(forTimeInterval: 0.25)
        }
    }
}
